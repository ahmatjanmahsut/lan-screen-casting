/**
 * 视频链路优化（参考 crossdesk/minirtc 架构）
 * 现场证据：
 *   lsc.cap: capture=36ms process=0ms（GDI BitBlt 36ms，~28fps 已达采集上限）
 *   服务端 ~4fps，CPU 3.8 核，GPU VideoEncode 0.1%
 *   keyframe 占 46%（已加帧间隔护栏后降到 9-32%）
 * 结论：编码实际在 CPU 上（FFmpeg h264_amf 未真正落到 GPU），
 *       crossdesk 的做法是"采集直出 NV12 + 硬件编码器零/一次拷贝"。
 */

interface StageOutcome {
  files: string[];
  summary: string;
  buildOk: boolean;
  selftestTail: string;
  evidence: string;
}

interface FinalReport {
  conclusion: string;
  verified: string[];
  notCovered: string[];
}

const WIN_BUILD = "D:\\build-staging\\win-build";
const WINDOWS = "lan-screen-casting/windows-client";
const VCVARS = "D:\\本机项目\\dev-tools\\vs-build-tools\\VC\\Auxiliary\\Build\\vcvars64.bat";
const CMAKE = "D:\\本机项目\\dev-tools\\cmake\\bin\\cmake.exe";

// ============ 阶段 1：采集直出 CPU NV12 ============

phase("采集直出 NV12：跳过 WARP 着色器转换");

const captureDev = agent("NV12 采集工程师", {
  model: "new-provider/cn:deepseek-v4.1-flash",
  system: `你是资深 Windows 视频工程师。参考 crossdesk 的 CapturedNv12Frame 设计，
让 GDI 采集**直接输出 CPU NV12**，跳过一次 GPU(WARP) 颜色转换与下载上传。

**现状**
- \`CaptureTypes.h\` 的 \`CapturedFrame\` 只有 \`ID3D11Texture2D\`（NV12），GDI 路径要先 BitBlt BGRA
  到 DIB，再经 \`FramePipeline\`（D3D11 着色器）转 NV12；
- 实测 \`lsc.cap: capture=36ms process=0ms\`，且 D3D 设备可能落在 WARP；
- 编码器最终拿到的是 CPU 帧（FFmpeg），中间多出"上传→着色器→下载"三段。

**实现**
1. \`src/capture/CaptureTypes.h\`：\`CapturedFrame\` 增加
   - \`QByteArray nv12;\`（CPU 侧 NV12，stride = width）
   - \`bool cpuNv12 = false;\`
   保持 texture 路径不变（DXGI 仍走 GPU）。
2. \`src/capture/GdiDisplaySource.cpp\`：BitBlt 后不再调用 \`FramePipeline::process\`，
   改为在采集线程内 CPU 转换 BGRA→NV12：
   - 简单标量实现即可（Y = 0.257R+0.504G+0.098B+16；UV 2x2 平均下采样），
     注意 stride 与 \`width\` 对齐；
   - 输出尺寸仍为 \`m_pendingWidth/Height\`（缩小用最近邻采样）；
   - 填充 \`frame.nv12\`、\`frame.width/height\`，\`frame.texture\` 留空，\`cpuNv12=true\`；
   - 保留 \`device()\` 接口（编码器仍需 D3D device 用于硬件路径）。
3. \`src/capture/FramePipeline\` 保持原样（DXGI 路径继续用）。

**验收**：编译通过；GDI 采集时 \`lsc.cap\` 的 process 段不再包含 GPU 转换（可打印 convertMs）。

返回 StageOutcome。`,
});

const cap = await captureDev.ask<StageOutcome>(
  `请实现 GDI 采集直出 CPU NV12 并编译通过。项目：${WINDOWS}，构建目录：${WIN_BUILD}。`,
);

log(`采集 NV12：buildOk=${cap.buildOk}`);

// ============ 阶段 2：编码器支持 CPU NV12 ============

phase("编码器：MF 接受内存 NV12，优先硬件 MFT");

const encDev = agent("硬件编码工程师", {
  model: "new-provider/cn:glm-5.3-flash",
  system: `你是资深 MF/FFmpeg 编码工程师。让编码器直接消费 CPU NV12，并**优先用硬件 MFT**。

**现状**
- \`MfEncoder::submit\` 要求 \`frame.texture\`，否则直接 return false；
- AMD 厂商 MFT 在 \`SET_D3D_MANAGER\` 抛访问冲突后被整组拉黑，
  连同可用的 "H264 Encoder MFT"（微软硬件 MFT）一起被跳过；
- 最终落到 \`FFmpeg/h264_amf\`，实测 GPU 编码占用 0.1%、CPU 3.8 核 → 实际是软件编码。

**实现**
1. \`src/encode/MfEncoder.cpp\` 支持内存输入：
   - \`ensureInputSample\` 增加内存分支：\`MFCreateMemoryBuffer(nv12.size())\` +
     \`MFCreateSample\`，拷贝 NV12 数据，\`SetCurrentLength\`，时间戳用 \`frame.ptsUs\`；
   - 输入媒体类型（\`configureTransform\` 里）对内存路径设置
     \`MF_MT_SUBTYPE=MFVideoFormat_NV12\`、\`MF_MT_FRAME_SIZE\`、\`MF_MT_DEFAULT_STRIDE=width\`、
     \`MF_MT_INTERLACE_MODE=Progressive\`，不要求 D3D manager；
   - 当 \`SET_D3D_MANAGER\` 访问冲突时**不再拉黑厂商**：对同一候选改用
     \`cpuFallback=true\` 重试一次（"H264 Encoder MFT" 能接受内存输入并硬件加速）。
2. \`src/encode/EncoderManager.cpp\` 选择顺序：硬件 MF → 软件 MF → FFmpeg 硬编 → openh264，
   并在日志打印**最终生效的编码器名与 hardware 标志**（不能只打印尝试名）。
3. \`src/encode/FfmpegEncoder.cpp\`：若拿到 \`frame.cpuNv12\`，直接构造 AVFrame
   （\`AV_PIX_FMT_NV12\`，linesize=width）走 \`avcodec_send_frame\`，不要 sws_scale。

**验收**：编译通过；\`lsc_selftest.exe\` 0 失败；编码器日志能明确显示最终 backend。

返回 StageOutcome。`,
});

const enc = await encDev.ask<StageOutcome>(
  `请让编码器支持 CPU NV12 内存输入并优先硬件 MFT，编译 + 自测通过。`,
);

log(`编码器：buildOk=${enc.buildOk}`);

// ============ 阶段 3：发送侧对齐 minirtc ============

phase("发送侧：步进发送 + NACK 重传缓存");

const txDev = agent("传输优化工程师", {
  model: "new-provider/cn:deepseek-v4.1-flash",
  system: `你是资深实时传输工程师。参考 minirtc（WebRTC 风格）的发送侧做法，优化我们的 UDP 发送。

**现状（已存在）**
- \`StreamSender\` 有令牌桶（pacing）与 NACK 队列，但实测电视端大量帧组装超时
  （\`帧缺片超时 missing=12~26\`、\`KEYFRAME_REQ reason=2\` 风暴）。

**实现**
1. **重传缓存**：\`StreamSender\` 保留最近 ~1 秒的已发分片
   （map: packetSeq → 已封装的字节，环形上限约 4MB/会话）；收到 NACK 位图时
   直接重发对应分片并置 RETRANSMIT 标志（若尚未实现，先补上）。
2. **步进发送**：令牌桶速率 = 当前码率 × 1.05，桶容量 = 20ms 的字节数
   （burst 不超过 20ms），保证一帧的分片摊开到帧间隔内发完，避免突发打爆 WiFi 缓冲。
3. **首帧/IDR 加速**：关键帧分片可插队（优先队列），P 帧按序；关键帧发送时
   令牌桶临时允许 2 倍速率（只对 IDR 生效，且不超过 4MB/s）。
4. **日志**：每 2 秒一行
   \`lsc.tx: ... retrans=<n> nackReq=<n> dropOld=<n> queueMs=<n>\`。

**验收**：编译通过；自测 0 失败；日志字段齐全。

返回 StageOutcome。`,
});

const tx = await txDev.ask<StageOutcome>(
  `请补齐 NACK 重传缓存 + 步进发送 + IDR 插队 + 传输统计，编译自测通过。`,
);

log(`传输：buildOk=${tx.buildOk}`);

// ============ 阶段 4：构建 ============

phase("重建并自测");

const builder = agent("构建工程师", {
  model: "new-provider/cn:glm-5.3-flash",
  system: `构建 Windows Release 并跑自测。
1. taskkill /IM lanscreen.exe /F（忽略失败）
2. call "${VCVARS}"
3. "${CMAKE}" --build ${WIN_BUILD} --config Release
4. ${WIN_BUILD}\\lsc_selftest.exe，记录"结果：N 通过 / M 失败 / K 跳过"
返回 StageOutcome。`,
});

const build = await builder.ask<StageOutcome>(
  `请重建 Windows 并跑通自测（0 失败）。`,
);

log(`构建：buildOk=${build.buildOk} ${build.selftestTail}`);

const verified: string[] = [];
if (cap.buildOk) verified.push("GDI 采集直出 CPU NV12");
if (enc.buildOk) verified.push("编码器支持内存 NV12 且优先硬件 MFT");
if (tx.buildOk) verified.push("发送侧 NACK 重传缓存 + 步进发送");
if (build.buildOk) verified.push(`Windows 构建 + 自测（${build.selftestTail}）`);

const notCovered: string[] = [
  "真机帧率/GPU 占用对比需重新连电视实测（上一轮基线：1080p30 4-11fps、GPU 0.1%、CPU 3.8 核）",
  "电视端解码帧率仍可能低于服务端（组帧丢片），NACK 生效情况需实测",
  "FEC（Reed-Solomon）未实现，仅 NACK",
];

return {
  conclusion: build.buildOk
    ? "视频链路按 crossdesk/minirtc 思路完成三项改造：采集直出 NV12、编码器内存输入优先硬件 MFT、发送侧重传+步进，等待真机对比。"
    : "部分阶段构建失败，需检查日志。",
  verified,
  notCovered,
};
