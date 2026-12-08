# lsc_selftest.exe v0.9.1 在本机（AMD Vega 8 / console 会话）的崩溃摘录

- 结果：62 PASS / 0 FAIL 后进程访问冲突退出（ExitCode=-1073741819 = 0xC0000005）
- 崩溃点：`lsc.encode.mf: 编码器候选 6 个: "AMDh264Encoder×4, H264 Encoder MFT×2"` 之后的
  MF 编码会话建立阶段（与 MfEncoder.h 注释提到的 AMF SET_D3D_MANAGER 访问冲突路径一致，
  但运行期已有"跳过已崩溃厂商候选"护栏，自测路径未捕获）
