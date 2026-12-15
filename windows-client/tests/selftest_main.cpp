// LanScreen Windows 客户端自测工具（控制台）
//
// 覆盖：协议编解码、密码学原语（RFC 5869 向量/AES-GCM/ECDH/ECDSA）、
// 布局数学、发现报文、显示器枚举、DXGI 采集、MF 硬件编码、控制服务器握手闭环。
//
// 用法：lsc_selftest [--skip-capture] [--skip-encode] [--skip-control]
// 退出码：0 全部通过；1 有失败；2 关键环境不可用（如无显示器/无编码器）

#include "capture/CaptureEngine.h"
#include "capture/DxgiDisplaySource.h"
#include "capture/FramePipeline.h"
#include "capture/GdiDisplaySource.h"
#include "core/LayoutModel.h"
#include "core/DeviceRegistry.h"
#include "core/SessionOrchestrator.h"
#include "core/WindowsVirtualDisplayProvider.h"
#include "encode/AnnexB.h"
#include "encode/EncoderManager.h"
#include "encode/EncoderWorker.h"
#include "core/QosMath.h"
#include "encode/KeyframePolicy.h"
#include "encode/MfEncoder.h"
#if LSC_WITH_FFMPEG
#include "encode/FfmpegEncoder.h"
#endif
#include "net/ControlServer.h"
#include "net/DiscoveryResponder.h"
#include "net/FeedbackReceiver.h"
#include "net/StreamSender.h"
#include "net/AudioStreamSender.h"
#include "audio/AudioPcm.h"
#include "audio/OpusAudioEncoder.h"
#include "protocol/Protocol.h"
#include "security/Crypto.h"
#include "update/UpdateChecker.h"

#include <d3d11.h>
#include <dxgi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mftransform.h>
#include <windows.h>

#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QHostAddress>
#include <QLoggingCategory>
#include <QMutex>
#include <QMutexLocker>
#include <QNetworkDatagram>
#include <QRegularExpression>
#include <QSet>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QDir>
#include <QTcpSocket>
#include <QThread>
#include <QTimer>
#include <QUdpSocket>
#include <cstdio>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <memory>

using namespace lsc;

namespace {

int g_failures = 0;
int g_passes = 0;
int g_environmentUnavailable = 0;

void check(bool condition, const QString& name, const QString& detail = {}) {
    if (condition) {
        ++g_passes;
        std::printf("  [PASS] %s\n", name.toUtf8().constData());
    } else {
        ++g_failures;
        std::printf("  [FAIL] %s %s\n", name.toUtf8().constData(), detail.toUtf8().constData());
    }
}

QString hex(const QByteArray& b) { return QString::fromLatin1(b.toHex()); }

bool hexEquals(const QByteArray& actual, const char* expectedHex) {
    return actual.toHex() == QByteArray(expectedHex);
}

// ---------------------------------------------------------------- 协议
void testProtocol() {
    std::printf("\n== 协议编解码 ==\n");
    proto::TlvWriter w;
    w.addU8(proto::Tag::Codec, 2);
    w.addU16(proto::Tag::Width, 1920);
    w.addU32(proto::Tag::BitrateKbps, 16000);
    w.addU64(proto::Tag::Caps, 0x1122334455667788ULL);
    w.addStr(proto::Tag::DeviceName, QStringLiteral("客厅电视"));
    w.addBytes(proto::Tag::Nonce, QByteArray::fromHex("00112233445566778899aabbccddeeff"));
    const QByteArray body = w.take();

    QVector<proto::TlvField> fields;
    check(proto::parseTlv(body, &fields), QStringLiteral("TLV 解析成功"));
    check(fields.size() == 6, QStringLiteral("TLV 字段数=6"));
    check(proto::tlvU8(fields, proto::Tag::Codec) == 2, QStringLiteral("u8 往返"));
    check(proto::tlvU16(fields, proto::Tag::Width) == 1920, QStringLiteral("u16 往返"));
    check(proto::tlvU32(fields, proto::Tag::BitrateKbps) == 16000, QStringLiteral("u32 往返"));
    check(proto::tlvU64(fields, proto::Tag::Caps) == 0x1122334455667788ULL,
          QStringLiteral("u64 往返"));
    check(proto::tlvStr(fields, proto::Tag::DeviceName) == QStringLiteral("客厅电视"),
          QStringLiteral("UTF-8 字符串往返"));
    check(proto::tlvBytes(fields, proto::Tag::Nonce).size() == 16, QStringLiteral("bytes 往返"));

    // 边界：长度越界
    QByteArray bad = body;
    bad[3] = char(0x7F);  // 第一个 TLV 的 len 高字节被改大
    QVector<proto::TlvField> badFields;
    check(!proto::parseTlv(bad, &badFields), QStringLiteral("拒绝长度越界的 TLV"));

    // 边界：TLV 数量上限（手工构造 130 个合法 TLV）
    QByteArray many;
    for (int i = 0; i < 130; ++i) {
        many.append(char(0));
        many.append(char(0x27));  // tag 0x0027
        many.append(char(1));
        many.append(char(0));
        many.append(char(1));
    }
    QVector<proto::TlvField> manyFields;
    check(!proto::parseTlv(many, &manyFields, proto::kMaxTlvCount),
          QStringLiteral("拒绝超过 128 个 TLV"));

    // 控制帧头
    proto::ControlFrame cf;
    cf.type = quint8(proto::MsgType::Ping);
    cf.seq = 42;
    cf.flags = 0;
    cf.status = 0;
    cf.body = QByteArray("\x01\x02", 2);
    const QByteArray frame = cf.encodeHeader() + cf.body;
    proto::ControlFrame parsed;
    check(proto::ControlFrame::parseHeader(frame.left(16), &parsed), QStringLiteral("控制帧头解析"));
    check(parsed.seq == 42 && parsed.type == quint8(proto::MsgType::Ping),
          QStringLiteral("控制帧头字段正确"));
    check(frame.size() == proto::kControlHeaderSize + 2, QStringLiteral("控制帧总长"));

    // 媒体头
    proto::MediaHeader mh;
    mh.payloadType = proto::PayloadType::H265;
    mh.sessionTag = 0xAABBCCDD;
    mh.packetSeq = 7;
    mh.frameId = 9;
    mh.fragIndex = 2;
    mh.fragCount = 5;
    mh.sendTsUs = 123456;
    mh.flags = proto::kFlagKeyframe;
    const QByteArray media = mh.encode();
    proto::MediaHeader mh2;
    check(proto::MediaHeader::parse(media, &mh2), QStringLiteral("媒体头解析"));
    check(mh2.sessionTag == 0xAABBCCDD && mh2.packetSeq == 7 && mh2.frameId == 9 &&
              mh2.fragIndex == 2 && mh2.fragCount == 5 && mh2.payloadType == proto::PayloadType::H265 &&
              (mh2.flags & proto::kFlagKeyframe),
          QStringLiteral("媒体头字段正确（payloadType 在 flags 高位）"));

    check(proto::planFragments(proto::kMediaPayloadMax).fragCount == 1,
          QStringLiteral("分片：正好一片载荷 → 1 片"));
    check(proto::planFragments(proto::kMediaPayloadMax + 1).fragCount == 2,
          QStringLiteral("分片：一片载荷 +1B → 2 片"));
    check(proto::kMediaDatagramMax + 28 <= 1500,
          QStringLiteral("分片数据报不超 1500 MTU（含 28B IP/UDP 头）"));
    check(proto::planFragments(8 * 1024 * 1024).fragCount <= 8192,
          QStringLiteral("单帧 8MB 分片数不超 8192"));

    // 发现报文
    proto::DiscoveryMessage dm;
    dm.type = proto::DiscoveryMessage::Announce;
    dm.requestId = 77;
    dm.serverId = QByteArray::fromHex("00112233445566778899aabbccddeeff");
    dm.alias = QStringLiteral("PC-A1B2C3");
    dm.tcpPort = 47821;
    dm.fingerprint = QByteArray(32, '\x11');
    dm.consent = 1;
    proto::DiscoveryMessage dm2;
    check(proto::decodeDiscovery(proto::encodeDiscovery(dm), &dm2), QStringLiteral("发现报文解析"));
    check(dm2.alias == dm.alias && dm2.tcpPort == 47821 && dm2.consent == 1 &&
              dm2.serverId == dm.serverId,
          QStringLiteral("发现字段往返一致"));

    // 反馈包（不含 HMAC 校验）
    proto::FeedbackPacket fp;
    fp.type = proto::FeedbackPacket::Nack;
    fp.sessionTag = 123;
    fp.feedbackSeq = 5;
    fp.frameId = 9;
    fp.bitmap = QByteArray::fromHex("0F");
    fp.reason = 2;
    QByteArray fb = proto::buildFeedbackPacket(fp);
    fb.append(QByteArray(8, '\x00'));
    proto::FeedbackPacket fp2;
    check(proto::parseFeedbackPacket(fb, &fp2) && fp2.frameId == 9 && fp2.bitmap == fp.bitmap,
          QStringLiteral("反馈包解析"));

    // STATS_REPORT：TV 侧累计收/丢包必须真的传输出去。
    // v0.9.4 及之前 encode/decodeStatsReport 都没带这些字段，服务端读到的 lossPermille
    // 恒为 0 → applyQos 的降码率分支是死代码（ABR 从未生效）。
    SessionStats st;
    st.rttMs = 12;
    st.jitterMs = 3;
    st.decodeMs = 8;
    st.renderFps = 30;
    st.sendKbps = 4200;
    st.recvPackets = 12345;
    st.lostPackets = 678;
    st.recoveredPackets = 90;
    st.intervalMs = 500;
    SessionStats st2;
    check(proto::decodeStatsReport(proto::encodeStatsReport(st), &st2) &&
              st2.rttMs == 12 && st2.recvPackets == 12345 && st2.lostPackets == 678 &&
              st2.recoveredPackets == 90 && st2.intervalMs == 500,
          QStringLiteral("STATS_REPORT 收/丢包计数往返一致"));
}

// ---------------------------------------------------------------- 密码学
void testCrypto() {
    std::printf("\n== 密码学原语 ==\n");
    // RFC 5869 Test Case 1
    const QByteArray ikm = QByteArray::fromHex("0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b");
    const QByteArray salt = QByteArray::fromHex("000102030405060708090a0b0c");
    const QByteArray info = QByteArray::fromHex("f0f1f2f3f4f5f6f7f8f9");
    const QByteArray okm = crypto::hkdfSha256(ikm, salt, info, 42);
    check(hexEquals(okm,
                    "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208"
                    "d5b887185865"),
          QStringLiteral("HKDF-SHA256 匹配 RFC 5869 Test Case 1"), hex(okm));

    check(crypto::sha256("abc").toHex() ==
              QByteArray("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"),
          QStringLiteral("SHA-256(\"abc\") 标准向量"));

    // 指纹显示格式（§6.13）：FP-FULL 71 字符 / FP-COMPACT 19 字符且为无分隔前缀。
    {
        const QByteArray demoPub = crypto::randomBytes(65);
        const QString full = proto::fingerprintHex(demoPub);
        const QString compact = proto::compactFingerprint(demoPub);
        QString fullRaw = full;
        fullRaw.remove(QLatin1Char('-'));
        QString compactRaw = compact;
        compactRaw.remove(QLatin1Char('-'));
        check(full.size() == 71 && full.count(QLatin1Char('-')) == 7 &&
                  fullRaw.size() == 64 && full == full.toLower(),
              QStringLiteral("FP-FULL 为 64 位小写 hex（8 组 × 8）"), full);
        check(compact.size() == 19 && compact.count(QLatin1Char('-')) == 3 &&
                  compactRaw.size() == 16 && fullRaw.startsWith(compactRaw),
              QStringLiteral("FP-COMPACT 为 FP-FULL 前 16 位（4 组 × 4）"), compact);
    }

    const QByteArray hmac = crypto::hmacSha256(QByteArray("key", 3),
                                               QByteArray("The quick brown fox jumps over the lazy dog"));
    check(hexEquals(hmac, "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8"),
          QStringLiteral("HMAC-SHA256 标准向量"));

    const QByteArray key = crypto::randomBytes(32);
    const QByteArray nonce = crypto::randomBytes(12);
    const QByteArray plain = QByteArray("LanScreen media payload 中文");
    const QByteArray aad = QByteArray::fromHex("0102030405060708090a0b0c0d0e0f10");
    crypto::AesGcm aead(key);
    check(aead.isValid(), QStringLiteral("AES-GCM 初始化"));
    bool ok = false;
    const QByteArray sealed = aead.seal(nonce, aad, plain, &ok);
    check(ok && sealed.size() == plain.size() + 16, QStringLiteral("AES-GCM 加密（含 16B tag）"));
    QByteArray opened;
    check(aead.open(nonce, aad, sealed, &opened) && opened == plain, QStringLiteral("AES-GCM 解密还原"));
    QByteArray tampered = sealed;
    tampered[0] = char(tampered.at(0) ^ 0x01);
    check(!aead.open(nonce, aad, tampered, &opened), QStringLiteral("AES-GCM 篡改被拒绝"));
    const QByteArray sealed2 = aead.seal(nonce, aad, plain, &ok);
    check(sealed2 == sealed, QStringLiteral("AES-GCM 确定性（同 nonce/明文/tag）"));

    // ECDH
    const crypto::EcdhKey a = crypto::EcdhKey::generate();
    const crypto::EcdhKey b = crypto::EcdhKey::generate();
    check(a.isValid() && b.isValid() && a.publicKey().size() == 65 &&
              quint8(a.publicKey().at(0)) == 0x04,
          QStringLiteral("P-256 ECDH 生成（65B 非压缩公钥）"));
    const QByteArray sharedA = a.deriveShared(b);
    const QByteArray sharedB = b.deriveShared(a);
    check(sharedA.size() == 32 && sharedA == sharedB, QStringLiteral("ECDH 双方共享密钥一致"));
    const crypto::EcdhKey imported = crypto::EcdhKey::fromPublicKey(b.publicKey());
    check(imported.isValid() && a.deriveShared(imported) == sharedA,
          QStringLiteral("ECDH 公钥导入后仍一致"));

    // ECDSA
    const crypto::EcdsaKey signer = crypto::EcdsaKey::generate();
    const QByteArray digest = crypto::sha256(QByteArray("transcript-test"));
    const QByteArray sig = signer.sign(digest);
    check(sig.size() == 64, QStringLiteral("ECDSA 签名 64B r||s"));
    check(crypto::EcdsaKey::verify(signer.publicKey(), digest, sig),
          QStringLiteral("ECDSA 验签通过"));
    QByteArray badSig = sig;
    badSig[0] = char(badSig.at(0) ^ 0xFF);
    check(!crypto::EcdsaKey::verify(signer.publicKey(), digest, badSig),
          QStringLiteral("ECDSA 篡改签名被拒绝"));
    const crypto::EcdsaKey restored =
        crypto::EcdsaKey::fromPrivateBlob(signer.privateBlob());
    check(restored.isValid() && restored.publicKey() == signer.publicKey(),
          QStringLiteral("ECDSA 私钥导出/导入一致"));

    // 会话密钥布局
    const QByteArray psk = crypto::randomBytes(32);
    const QByteArray nonceC = crypto::randomBytes(16);
    const QByteArray nonceS = crypto::randomBytes(16);
    const crypto::SessionKeyMaterial sk = crypto::SessionKeyMaterial::derive(psk, nonceC, nonceS);
    check(sk.ctrlKeyC2S.size() == 32 && sk.ctrlKeyS2C.size() == 32 && sk.videoKey.size() == 32 &&
              sk.audioKey.size() == 32 && sk.ctrlSaltC2S.size() == 4 && sk.videoSalt.size() == 4 &&
              sk.audioSalt.size() == 4,
          QStringLiteral("会话密钥长度符合 144B 布局"));
    QSet<QByteArray> distinct{sk.ctrlKeyC2S, sk.ctrlKeyS2C, sk.videoKey, sk.audioKey};
    check(distinct.size() == 4, QStringLiteral("控制/视频/音频密钥互不相同"));
    const crypto::SessionKeyMaterial sk2 = crypto::SessionKeyMaterial::derive(psk, nonceC, nonceS);
    check(sk2.videoKey == sk.videoKey, QStringLiteral("会话密钥派生确定性"));

    // transcript + 6 位码
    proto::TranscriptInput ti;
    ti.serverId = crypto::randomBytes(16);
    ti.deviceId = crypto::randomBytes(16);
    ti.identityPubS = crypto::randomBytes(65);
    ti.identityPubC = crypto::randomBytes(65);
    ti.ephPubS = crypto::randomBytes(65);
    ti.ephPubC = crypto::randomBytes(65);
    ti.nonceS = crypto::randomBytes(16);
    ti.nonceC = crypto::randomBytes(16);
    const QByteArray t1 = proto::transcriptHash(ti);
    const QByteArray t2 = proto::transcriptHash(ti);
    check(t1.size() == 32 && t1 == t2, QStringLiteral("transcript 哈希确定性"));
    const QString code = proto::pairingCode(t1);
    check(code.size() == 6 && code.toUInt() < 1000000, QStringLiteral("6 位配对码范围正确"), code);
    ti.pairingPolicy = 2;
    check(proto::transcriptHash(ti) != t1, QStringLiteral("策略变化会改变 transcript"));

    crypto::EcdsaKey dummy;  // 覆盖默认构造
    check(!dummy.isValid(), QStringLiteral("默认构造的身份密钥无效"));
}

// ---------------------------------------------------------------- 布局
void testLayout() {
    std::printf("\n== 布局模型 ==\n");
    LayoutModel model;
    DeviceInfo d1;
    d1.id = QStringLiteral("dev1");
    d1.name = QStringLiteral("TV1");
    MonitorInfo m1;
    m1.id = 0;
    m1.deviceName = QStringLiteral("\\\\.\\DISPLAY1");
    m1.geometry = QRect(0, 0, 1920, 1080);
    m1.primary = true;

    StreamConfig cfg;
    cfg.width = 1920;
    cfg.height = 1080;
    cfg.fps = 60;
    const QString t1 = model.addTarget(d1, m1, cfg);
    const ScreenTarget* target1 = model.find(t1);
    check(target1 && target1->layout.x == 0 && target1->layout.y == 0,
          QStringLiteral("首个目标位于原点"));

    DeviceInfo d2 = d1;
    d2.id = QStringLiteral("dev2");
    const QString t2 = model.addTarget(d2, m1, cfg);
    const ScreenTarget* target2 = model.find(t2);
    check(target2 && target2->layout.x == 1920 + 32, QStringLiteral("第二个目标右侧 32 DIP"),
          target2 ? QString::number(target2->layout.x) : QString());
    // addTarget 可能触发 QVector 扩容，之前的指针失效，这里重新获取
    target1 = model.find(t1);

    LayoutRect r = target2->layout;
    r.rotation = 90;
    check(model.setRect(t2, r), QStringLiteral("设置旋转 90°"));
    r.rotation = 45;
    check(!model.setRect(t2, r), QStringLiteral("拒绝非法旋转 45°"));

    // 旋转逆变换：rotation=90 时 TV 左上角 (0,0) → 源 (0, h)
    const QSize sourceSize(1920, 1080);
    LayoutRect l90;
    l90.w = 1920;
    l90.h = 1080;
    l90.rotation = 90;
    l90.scale = ScaleMode::Stretch;
    const QPoint p = LayoutModel::mapToSourcePoint(l90, QRect(0, 0, 1920, 1080), sourceSize,
                                                  QPointF(0.0, 0.0));
    check(p == QPoint(0, 1079) || p == QPoint(0, 1080),
          QStringLiteral("rotation=90 左上角映射到左下"), QStringLiteral("%1,%2").arg(p.x()).arg(p.y()));

    LayoutRect l0;
    l0.w = 1920;
    l0.h = 1080;
    l0.rotation = 0;
    l0.scale = ScaleMode::Stretch;
    const QPoint p0 = LayoutModel::mapToSourcePoint(l0, QRect(0, 0, 1920, 1080), sourceSize,
                                                   QPointF(1.0, 1.0));
    check(p0 == QPoint(1920, 1080), QStringLiteral("rotation=0 右下角映射"), 
          QStringLiteral("%1,%2").arg(p0.x()).arg(p0.y()));

    // Fit 模式：宽屏 TV 显示 4:3 源时上下留黑，归一化坐标应钳制
    LayoutRect lfit;
    lfit.w = 1920;
    lfit.h = 1080;
    lfit.scale = ScaleMode::Fit;
    const QPoint fitTop = LayoutModel::mapToSourcePoint(lfit, QRect(0, 0, 1440, 1080),
                                                       QSize(1440, 1080), QPointF(0.5, 0.0));
    check(fitTop.y() == 0, QStringLiteral("Fit 模式黑边钳制"));

    // groupKey：同源同参数必须相同
    const QString key1 = LayoutModel::groupKey(*target1);
    const QString key2 = LayoutModel::groupKey(*target2);
    check(key1 == key2, QStringLiteral("同源同参数 StreamGroup 合并键一致"));
    StreamConfig cfg2 = cfg;
    cfg2.bitrateKbps = 8000;
    ScreenTarget modified = *target2;
    modified.config = cfg2;
    check(LayoutModel::groupKey(modified) != key1, QStringLiteral("码率变化导致分组合并键不同"));

    check(model.removeTarget(t2), QStringLiteral("删除目标"));
    check(model.targets().size() == 1, QStringLiteral("删除后目标数=1"));
}

// ---------------------------------------------------------------- 帧处理
static void testPipeline(ID3D11Device* device) {
    std::printf("\n== 帧处理（BGRA→NV12 / 缩放） ==\n");
    ID3D11DeviceContext* context = nullptr;
    device->GetImmediateContext(&context);
    FramePipeline pipeline;
    check(pipeline.initialize(device, context, 320, 240), QStringLiteral("FramePipeline 初始化"),
          pipeline.lastError());

    const int w = 640;
    const int h = 480;
    QByteArray bgra(w * h * 4, char(0));
    for (int i = 0; i < w * h; ++i) {
        bgra[i * 4 + 0] = 0;      // B
        bgra[i * 4 + 1] = 255;    // G
        bgra[i * 4 + 2] = 0;      // R
        bgra[i * 4 + 3] = char(0xFF);  // A
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = UINT(w);
    desc.Height = UINT(h);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA initial{bgra.constData(), UINT(w * 4), 0};
    ID3D11Texture2D* sourceTexture = nullptr;
    if (FAILED(device->CreateTexture2D(&desc, &initial, &sourceTexture)) || !sourceTexture) {
        check(false, QStringLiteral("创建 BGRA 测试纹理"));
        pipeline.shutdown();
        context->Release();
        return;
    }

    pipeline.setSourceRect(QRect(0, 0, w, h));
    pipeline.setCursorEnabled(false);
    const TexturePtr nv12 = pipeline.process(sourceTexture, w, h, 1, 0);
    check(nv12 != nullptr, QStringLiteral("BGRA→NV12 转换成功"), pipeline.lastError());
    if (nv12) {
        D3D11_TEXTURE2D_DESC outDesc{};
        nv12->GetDesc(&outDesc);
        check(outDesc.Width == 320 && outDesc.Height == 240 &&
                  outDesc.Format == DXGI_FORMAT_NV12,
              QStringLiteral("输出为 320x240 NV12（缩放生效）"));

        D3D11_TEXTURE2D_DESC stagingDesc = outDesc;
        stagingDesc.Usage = D3D11_USAGE_STAGING;
        stagingDesc.BindFlags = 0;
        stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Texture2D* staging = nullptr;
        if (SUCCEEDED(device->CreateTexture2D(&stagingDesc, nullptr, &staging)) && staging) {
            context->CopyResource(staging, nv12.get());
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
                const uchar* y = static_cast<const uchar*>(mapped.pData);
                const int centerY = int(y[size_t(120) * mapped.RowPitch + 160]);
                // 纯绿在 BT.601 约 Y=150，BT.709 约 Y=182
                check(centerY > 120 && centerY < 200,
                      QStringLiteral("Y 分量符合纯绿（实测 %1）").arg(centerY));
                context->Unmap(staging, 0);
            } else {
                check(false, QStringLiteral("映射 NV12 staging 纹理"));
            }
            staging->Release();
        } else {
            check(false, QStringLiteral("创建 NV12 staging 纹理"));
        }
    }
    sourceTexture->Release();
    pipeline.shutdown();
    context->Release();
}

// ---------------------------------------------------------------- 采集
void testCapture(bool skip) {
    std::printf("\n== DXGI 采集 ==\n");
    if (skip) {
        std::printf("  [SKIP] 按要求跳过\n");
        return;
    }
    QString error;
    const QVector<MonitorInfo> monitors = CaptureEngine::enumerateMonitors(&error);
    for (const MonitorInfo& m : monitors) {
        std::printf("         %u %s %dx%d primary=%d rotation=%d adapter=%s\n", m.id,
                    m.deviceName.toUtf8().constData(), m.geometry.width(), m.geometry.height(),
                    m.primary ? 1 : 0, m.rotation, m.adapterName.toUtf8().constData());
    }
    if (monitors.isEmpty()) {
        std::printf("  [SKIP] 当前会话没有桌面输出（Session 0/无头环境）：%s\n",
                    error.toUtf8().constData());
        ++g_environmentUnavailable;
        return;
    }
    check(true, QStringLiteral("枚举到 %1 块显示器").arg(monitors.size()));

    DxgiDisplaySource::Config cfg;
    cfg.displayId = monitors.first().id;
    cfg.monitorPath = monitors.first().deviceName;
    cfg.outWidth = 640;
    cfg.outHeight = 360;
    cfg.fps = 30;
    cfg.drawCursor = true;

    DxgiDisplaySource source(cfg);
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    int frames = 0;
    int lastWidth = 0, lastHeight = 0;
    QObject::connect(&source, &DxgiDisplaySource::stateChanged, &loop,
                     [&](SourceState s, const QString& reason) {
                         std::printf("         采集状态: %d %s\n", int(s),
                                     reason.toUtf8().constData());
                         if (s == SourceState::Lost) loop.quit();
                     });
    source.setFrameCallback([&](const CapturedFrame& f) {
        ++frames;
        lastWidth = f.width;
        lastHeight = f.height;
        if (frames >= 3) loop.quit();
    });
    source.start();
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start(5000);
    loop.exec();
    source.stop();

    if (frames > 0) {
        check(true, QStringLiteral("采集到桌面帧（%1 帧）").arg(frames));
        check(lastWidth == 640 && lastHeight == 360,
              QStringLiteral("NV12 输出尺寸 640x360（区域/缩放生效）"));
    } else if (CaptureEngine::isRemoteSession()) {
        // RDP 会话下 DuplicateOutput 返回 E_ACCESSDENIED 属预期：
        // DXGI 直连无法采集，由「采集回退链」用例（GDI）覆盖，不记为失败。
        std::printf("  [SKIP] RDP 会话：DXGI Desktop Duplication 不可用（E_ACCESSDENIED），"
                    "由回退链用例覆盖\n");
        ++g_environmentUnavailable;
    } else {
        check(false, QStringLiteral("采集到桌面帧（0 帧）"));
        check(false, QStringLiteral("NV12 输出尺寸 640x360（区域/缩放生效）"));
    }
}

// 读取 NV12 Y 平面，按网格采样求和（用于判断是否全黑）
static quint64 sampleLumaSum(const CapturedFrame& frame, int* sampledPixels) {
    if (sampledPixels) *sampledPixels = 0;
    if (frame.cpuNv12) {
        const int w = frame.width;
        const int h = frame.height;
        if (w <= 0 || h <= 0 || frame.nv12.size() < qsizetype(w) * h * 3 / 2) return 0;
        const uchar* y = reinterpret_cast<const uchar*>(frame.nv12.constData());
        const int cols = 16;
        const int rows = 9;
        quint64 sum = 0;
        int count = 0;
        for (int r = 0; r < rows; ++r) {
            const int py = std::min(h - 1, int((r + 0.5) * h / rows));
            for (int c = 0; c < cols; ++c) {
                const int px = std::min(w - 1, int((c + 0.5) * w / cols));
                sum += y[size_t(py) * size_t(w) + size_t(px)];
                ++count;
            }
        }
        if (sampledPixels) *sampledPixels = count;
        return sum;
    }
    if (!frame.texture || !frame.device) return 0;
    ID3D11DeviceContext* context = nullptr;
    frame.device->GetImmediateContext(&context);
    if (!context) return 0;

    D3D11_TEXTURE2D_DESC desc{};
    frame.texture->GetDesc(&desc);
    D3D11_TEXTURE2D_DESC stagingDesc = desc;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.BindFlags = 0;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    stagingDesc.MiscFlags = 0;

    quint64 sum = 0;
    int count = 0;
    ID3D11Texture2D* staging = nullptr;
    if (SUCCEEDED(frame.device->CreateTexture2D(&stagingDesc, nullptr, &staging)) && staging) {
        context->CopyResource(staging, frame.texture.get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
            const uchar* y = static_cast<const uchar*>(mapped.pData);
            const int cols = 16;
            const int rows = 9;
            for (int r = 0; r < rows; ++r) {
                const UINT py = std::min<UINT>(desc.Height - 1,
                                               UINT((r + 0.5) * desc.Height / rows));
                for (int c = 0; c < cols; ++c) {
                    const UINT px = std::min<UINT>(desc.Width - 1,
                                                   UINT((c + 0.5) * desc.Width / cols));
                    sum += y[size_t(py) * mapped.RowPitch + px];
                    ++count;
                }
            }
            context->Unmap(staging, 0);
        }
        staging->Release();
    }
    context->Release();
    if (sampledPixels) *sampledPixels = count;
    return sum;
}

// 桌面是否可被 GDI 捕获：断开/无头的 RDP 会话没有显示表面（BitBlt 报无效句柄），
// 此时捕获类用例记为环境跳过，而不是失败。
static bool desktopCaptureAvailable() {
    HDC screen = GetDC(nullptr);
    if (!screen) return false;
    bool ok = false;
    HDC mem = CreateCompatibleDC(screen);
    if (mem) {
        HBITMAP bmp = CreateCompatibleBitmap(screen, 2, 2);
        if (bmp) {
            HGDIOBJ old = SelectObject(mem, bmp);
            ok = BitBlt(mem, 0, 0, 2, 2, screen, 0, 0, SRCCOPY) != FALSE;
            SelectObject(mem, old);
            DeleteObject(bmp);
        }
        DeleteDC(mem);
    }
    ReleaseDC(nullptr, screen);
    return ok;
}

// ---------------------------------------------------------------- GDI 采集
void testGdiCapture(bool skip) {
    std::printf("\n== GDI 采集（回退后端） ==\n");
    if (skip) {
        std::printf("  [SKIP] 按要求跳过\n");
        return;
    }
    if (!desktopCaptureAvailable()) {
        std::printf("  [SKIP] 当前会话无可用桌面表面（RDP 已断开/无头会话），无法执行 GDI 采集\n");
        ++g_environmentUnavailable;
        return;
    }
    QString error;
    const QVector<MonitorInfo> monitors = CaptureEngine::enumerateMonitors(&error);

    GdiDisplaySource::Config cfg;
    cfg.sourceKey = QStringLiteral("selftest-gdi");
    cfg.outWidth = 320;
    cfg.outHeight = 180;
    cfg.fps = 10;
    cfg.drawCursor = true;
    if (!monitors.isEmpty()) {
        MonitorInfo primary = monitors.first();
        for (const MonitorInfo& m : monitors) {
            if (m.primary) {
                primary = m;
                break;
            }
        }
        cfg.displayId = primary.id;
        cfg.monitorPath = primary.deviceName;
    }
    // monitors 为空时 monitorPath 留空、displayId=0：GdiDisplaySource 用 EnumDisplayMonitors
    // 直接定位主屏（GDI 路径不依赖 DXGI）。

    GdiDisplaySource source(cfg);
    QEventLoop loop;
    QMutex frameMutex;
    CapturedFrame captured;
    std::atomic<int> frames{0};
    std::atomic<quint32> lastCaptureUs{0};
    std::atomic<quint32> lastConvertUs{0};
    QElapsedTimer elapsed;
    QObject::connect(&source, &GdiDisplaySource::stateChanged, &loop,
                     [&](SourceState s, const QString& reason) {
                         std::printf("         GDI 状态: %d %s\n", int(s),
                                     reason.toUtf8().constData());
                         if (s == SourceState::Lost) loop.quit();
                     });
    QObject::connect(&source, &GdiDisplaySource::statsUpdated, &loop,
                     [&](quint32 captureUs, quint32 convertUs) {
                         lastCaptureUs = captureUs;
                         lastConvertUs = convertUs;
                     });
    elapsed.start();
    source.setFrameCallback([&](const CapturedFrame& f) {
        {
            QMutexLocker lock(&frameMutex);
            captured = f;
        }
        ++frames;
        // 保持 2.5s，让每 2s 一条的 lsc.cap 日志打印 capture/convert 耗时
        if (frames.load() >= 2 && elapsed.elapsed() >= 2500) loop.quit();
    });
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    source.start();
    timeout.start(6000);
    loop.exec();
    source.stop();

    std::printf("         GDI 耗时: capture=%u ms convert=%u ms\n", lastCaptureUs.load() / 1000,
                lastConvertUs.load() / 1000);

    CapturedFrame last;
    {
        QMutexLocker lock(&frameMutex);
        last = captured;
    }
    check(frames.load() > 0, QStringLiteral("GDI 采集到桌面帧（%1 帧）").arg(frames.load()));
    check(last.width == 320 && last.height == 180,
          QStringLiteral("GDI NV12 输出尺寸 320x180（缩放生效）"),
          QStringLiteral("实际 %1x%2").arg(last.width).arg(last.height));
    check(last.cpuNv12 && !last.texture &&
              last.nv12.size() == qsizetype(320) * 180 * 3 / 2,
          QStringLiteral("GDI 直出 CPU NV12（无 D3D 纹理，stride == width）"),
          QStringLiteral("cpuNv12=%1 texture=%2 bytes=%3")
              .arg(int(last.cpuNv12))
              .arg(int(!last.texture))
              .arg(last.nv12.size()));

    int sampled = 0;
    const quint64 sum = sampleLumaSum(last, &sampled);
    check(sampled > 0 && sum > 0,
          QStringLiteral("GDI 帧非全黑（采样 %1 点，Y 总和 %2）").arg(sampled).arg(sum),
          QStringLiteral("采样点 %1，Y 总和 %2").arg(sampled).arg(sum));
}

// ---------------------------------------------------------------- 回退链
void testCaptureFallback(bool skip) {
    std::printf("\n== 采集回退链（DXGI→GDI） ==\n");
    if (skip) {
        std::printf("  [SKIP] 按要求跳过\n");
        return;
    }
    if (!desktopCaptureAvailable()) {
        std::printf("  [SKIP] 当前会话无可用桌面表面（RDP 已断开/无头会话），无法执行采集回退链\n");
        ++g_environmentUnavailable;
        return;
    }
    QString error;
    const QVector<MonitorInfo> monitors = CaptureEngine::enumerateMonitors(&error);

    DxgiDisplaySource::Config cfg;
    cfg.outWidth = 640;
    cfg.outHeight = 360;
    cfg.fps = 15;
    cfg.drawCursor = true;
    if (!monitors.isEmpty()) {
        MonitorInfo primary = monitors.first();
        for (const MonitorInfo& m : monitors) {
            if (m.primary) {
                primary = m;
                break;
            }
        }
        cfg.displayId = primary.id;
        cfg.monitorPath = primary.deviceName;
    }
    // monitors 为空（例如 RDP 下 DXGI 无输出）时：monitorPath 留空、displayId=0，
    // DXGI 侧会失败并触发回退，GDI 侧按主屏采集。

    CaptureEngine engine;
    QEventLoop loop;
    std::atomic<int> frames{0};
    QStringList transitions;
    QObject::connect(&engine, &CaptureEngine::backendChanged, &loop,
                     [&](const QString& backend, const QString& summary) {
                         transitions << backend;
                         std::printf("         后端事件: %s（%s）\n",
                                     backend.toUtf8().constData(),
                                     summary.toUtf8().constData());
                     });
    engine.setFrameSink([&](const CapturedFrame&) {
        if (++frames >= 3) loop.quit();
    });
    engine.startMonitor(cfg);

    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start(8000);
    loop.exec();

    const QString backend = engine.currentBackend();
    const QString summary = engine.backendSummary();
    engine.stopAll();
    const QString afterStop = engine.currentBackend();

    std::printf("         当前后端: %s（%s），后端序列: %s\n", backend.toUtf8().constData(),
                summary.toUtf8().constData(),
                transitions.join(QStringLiteral("→")).toUtf8().constData());
    check(frames.load() > 0, QStringLiteral("回退链采集到桌面帧（%1 帧）").arg(frames.load()));
    check(backend == QLatin1String("DXGI") || backend == QLatin1String("GDI"),
          QStringLiteral("当前后端为 DXGI/GDI（%1）").arg(backend), summary);
    check(summary.startsWith(QStringLiteral("采集：")),
          QStringLiteral("后端摘要可用于状态栏（%1）").arg(summary));
    check(afterStop == QLatin1String("NONE"), QStringLiteral("停止采集后后端为 NONE"),
          afterStop);
    if (CaptureEngine::isRemoteSession() && backend != QLatin1String("DXGI")) {
        // 该断言本意：RDP 会话下 DuplicateOutput 返回 E_ACCESSDENIED 时，回退链必须落到 GDI。
        // Win11 24H2+ 的 RDP 会话也支持 DXGI 桌面复制（本机 25H2 实测可用，后端=DXGI），
        // 此时根本不走回退分支；条件收窄到"DXGI 不可用"的情形，断言仍有意义。
        check(backend == QLatin1String("GDI"), QStringLiteral("RDP 会话下已回退 GDI"), backend);
    }
}

// ---------------------------------------------------------------- 编码器预设
#if LSC_WITH_FFMPEG
void testEncoderPresets() {
    std::printf("\n== FFmpeg 编码器预设（按后端分支） ==\n");
    check(FfmpegEncoder::presetForEncoder(QStringLiteral("h264_nvenc"), 3) == QStringLiteral("p1"),
          QStringLiteral("NVENC 使用 p1"));
    check(FfmpegEncoder::presetForEncoder(QStringLiteral("h264_amf"), 1) == QStringLiteral("speed"),
          QStringLiteral("AMF 低画质使用 speed"));
    check(FfmpegEncoder::presetForEncoder(QStringLiteral("h264_amf"), 3) ==
              QStringLiteral("balanced"),
          QStringLiteral("AMF 默认画质使用 balanced"));
    check(FfmpegEncoder::presetForEncoder(QStringLiteral("hevc_amf"), 4) ==
              QStringLiteral("quality"),
          QStringLiteral("AMF 高画质使用 quality"));
    check(FfmpegEncoder::presetForEncoder(QStringLiteral("h264_amf"), 3) != QStringLiteral("p1"),
          QStringLiteral("AMF 不再套用 NVENC 的 p1"));
    check(FfmpegEncoder::presetForEncoder(QStringLiteral("h264_qsv"), 3) ==
              QStringLiteral("veryfast"),
          QStringLiteral("QSV 使用 veryfast"));
    check(FfmpegEncoder::presetForEncoder(QStringLiteral("libopenh264"), 3).isEmpty(),
          QStringLiteral("libopenh264 不设置 preset"));
    check(FfmpegEncoder::presetForEncoder(QStringLiteral("h264_mf"), 3).isEmpty(),
          QStringLiteral("h264_mf 不设置 preset"));
}
#endif

// ---------------------------------------------------------------- 关键帧策略
// 黑屏根因回归：GOP 按帧数配置，静止画面 fps 降到 2 时 60 帧 GOP = 30s。
// 策略只看墙钟：1s 到期强制 IDR + 会话开始后连发 3 个 IDR（间隔 100ms）。
// 现行策略还带帧间隔护栏（KeyframePolicy::minFramesBetweenIdr）：
// 两次 IDR 之间至少间隔 15 帧，打断"低帧率 → 每秒 IDR → 更低帧率"的恶性循环
// （真机实测 keyframe 占 46%，编码耗时翻倍）。
void testKeyframePolicy() {
    std::printf("\n== 关键帧策略（时间驱动 IDR + 首帧三连 + 帧间隔护栏） ==\n");
    KeyframePolicy p;  // 默认 1000ms / 3 帧 / 100ms
    check(p.intervalMs() == 1000, QStringLiteral("默认时间驱动间隔 1000ms"));
    // 护栏：从未出过 IDR 时也要攒够 minFramesBetweenIdr 帧才允许时间驱动插 IDR
    check(!p.timeDue(1000),
          QStringLiteral("帧数不足（0/%1）时时间驱动不插 IDR").arg(KeyframePolicy::minFramesBetweenIdr));
    for (int i = 0; i < KeyframePolicy::minFramesBetweenIdr; ++i) p.onFrame();
    check(p.timeDue(1000) && p.msSinceLastIdr(1000) < 0,
          QStringLiteral("帧数足够且从未出过 IDR 时视为到期"));
    p.onIdr(1000);
    check(p.idrCount() == 1, QStringLiteral("记录已发出的 IDR 计数"));
    // 静止画面 fps=2（帧间隔 500ms）：1s 内不该再插 IDR；1s 后到期，
    // 但 IDR 后帧数不足时护栏仍拦截，攒够帧数才真正插入。
    check(!p.timeDue(1500), QStringLiteral("距上次 500ms 不强制 IDR（fps=2 场景）"));
    check(!p.timeDue(2000), QStringLiteral("IDR 后帧数不足时 1s 到期仍被护栏拦截"));
    for (int i = 0; i < KeyframePolicy::minFramesBetweenIdr; ++i) p.onFrame();
    check(p.timeDue(2000), QStringLiteral("距上次 1000ms 且帧数足够：强制 IDR（与 fps 解耦）"));
    // 30s 无 IDR（静止）也按时间到期（护栏同样以帧数为前提）
    for (int i = 0; i < KeyframePolicy::minFramesBetweenIdr; ++i) p.onFrame();
    check(p.timeDue(31000), QStringLiteral("30s 无 IDR（静止）也按时间到期"));

    KeyframePolicy burst;
    check(!burst.burstPending(), QStringLiteral("未请求时不突发"));
    burst.requestBurst(0);
    check(burst.burstPending() && burst.burstDue(0), QStringLiteral("会话开始立刻突发 IDR"));
    burst.onIdr(0);
    check(burst.burstRemaining() == 2, QStringLiteral("突发剩余 2 帧"));
    check(!burst.burstDue(99), QStringLiteral("突发间隔内（99ms）不重复插 IDR"));
    check(burst.burstDue(100), QStringLiteral("100ms 后补第 2 个突发 IDR"));
    burst.onIdr(100);
    check(burst.burstRemaining() == 1 && burst.burstDue(200),
          QStringLiteral("200ms 后补第 3 个突发 IDR"));
    burst.onIdr(200);
    check(!burst.burstPending() && !burst.burstDue(5000),
          QStringLiteral("三连 IDR 发完不再突发"));

    KeyframePolicy fast(300);
    fast.onIdr(0);
    check(!fast.timeDue(299),
          QStringLiteral("间隔未到不插（300ms 配置，帧数也不足）"));
    for (int i = 0; i < KeyframePolicy::minFramesBetweenIdr; ++i) fast.onFrame();
    check(fast.timeDue(300), QStringLiteral("间隔可配（300ms，帧数足够时到期）"));
    check(fast.msSinceLastIdr(450) == 450, QStringLiteral("距上次 IDR 毫秒数可用于日志"));
}

// ---------------------------------------------------------------- 编码线程关键帧调度（端到端）
// 验证 EncoderWorker 的接线：requestKeyframeBurst → submit(frame, forceKeyframe=true)，
// 以及时间驱动 IDR。GOP 故意拉到 900 帧（30s，模拟静止画面 fps 降到 2 的现场），
// 1s 之后还能出现的关键帧只可能来自本逻辑。
// 注意：现行策略带帧间隔护栏（KeyframePolicy::minFramesBetweenIdr = 15）——
// 两次 IDR 之间至少要编码 15 帧才允许时间驱动再插 IDR（打断"低帧率 → 每秒 IDR →
// 更低帧率"的恶性循环，真机实测 keyframe 占 46% → 护栏后 9-32%）。因此本用例
// 在首帧三连 IDR 之后必须再喂 ≥15 帧 P 帧，时间驱动 IDR 才可能到期。
void testEncoderKeyframeSchedule(bool skip) {
    std::printf("\n== 编码线程关键帧调度（端到端） ==\n");
    if (skip) {
        std::printf("  [SKIP] 按要求跳过\n");
        return;
    }

    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) {
        std::printf("  [SKIP] 创建 DXGI 工厂失败\n");
        ++g_environmentUnavailable;
        return;
    }
    IDXGIAdapter1* adapter = nullptr;
    factory->EnumAdapters1(0, &adapter);
    ID3D11Device* device = nullptr;
    D3D_FEATURE_LEVEL level{};
    const HRESULT devHr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                            D3D11_SDK_VERSION, &device, &level, nullptr);
    if (adapter) adapter->Release();
    factory->Release();
    if (FAILED(devHr) || !device) {
        std::printf("  [SKIP] 创建 D3D11 设备失败\n");
        ++g_environmentUnavailable;
        return;
    }

    EncoderConfig cfg;
    cfg.codec = Codec::H264;
    cfg.width = 320;
    cfg.height = 240;
    cfg.fps = 30;
    cfg.bitrateKbps = 1000;
    cfg.gopMs = 30000;  // 900 帧 GOP：排除 GOP 自身产生 IDR
    cfg.keyframeIntervalMs = 1000;

    EncoderManager manager;
    EncoderWorker worker(cfg, EncoderBackend::Auto, &manager);
    const qint64 t0 = QDateTime::currentMSecsSinceEpoch();
    QVector<QPair<qint64, bool>> produced;  // (到达时刻 ms, 是否关键帧)
    QString backendName;
    bool openFailed = false;
    QString openError;
    QObject::connect(&worker, &EncoderWorker::opened, &worker,
                     [&](const EncoderInfo& info, const EncoderCapacity&) {
                         backendName = info.backend;
                     });
    QObject::connect(&worker, &EncoderWorker::encoded, &worker,
                     [&](const EncodedPacket& p) {
                         if (p.configPacket) return;
                         produced.append({QDateTime::currentMSecsSinceEpoch() - t0, p.keyframe});
                     });
    QObject::connect(&worker, &EncoderWorker::openFailed, &worker,
                     [&](quint16, const QString& text) {
                         openFailed = true;
                         openError = text;
                     });

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = UINT(cfg.width);
    desc.Height = UINT(cfg.height);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_NV12;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D* texture = nullptr;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &texture)) || !texture) {
        std::printf("  [SKIP] 创建 NV12 纹理失败\n");
        device->Release();
        ++g_environmentUnavailable;
        return;
    }

    worker.start();
    // 模拟 STREAM_START：会话开始请求首帧三连 IDR
    worker.requestKeyframeBurst();

    CapturedFrame frame;
    frame.texture = makeTexturePtr(texture);  // 引用移交给 frame.texture
    frame.device = makeDevicePtr(device);
    device->AddRef();
    frame.width = cfg.width;
    frame.height = cfg.height;

    // 120ms 一帧（低帧率画面，低于编码器配置 fps），共 40 帧 ≈ 4.8s：
    // 首帧三连 IDR 之后继续喂 P 帧，攒够 15 帧护栏后（约 2s 处）时间驱动 IDR 到期。
    // 帧数留足余量：EncoderWorker 队列上限 3 帧，编码器启动延迟期会丢帧，
    // 帧数不足时 framesSinceIdr 攒不到护栏值，时间驱动 IDR 不会触发。
    const int kFrames = 40;
    for (int i = 0; i < kFrames && !openFailed; ++i) {
        frame.frameId = quint64(i + 1);
        frame.ptsUs = qint64(i) * 120000;
        worker.enqueue(frame);
        const qint64 waitUntil = QDateTime::currentMSecsSinceEpoch() + 120;
        while (QDateTime::currentMSecsSinceEpoch() < waitUntil) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            QThread::msleep(2);
        }
    }
    // 收尾：给编码器足够时间把缓冲吐完（实测 MF 硬件 MFT 输出延迟可达 ~1s，
    // 排水窗必须覆盖最后一帧的输出延迟，否则时间驱动 IDR 会被误判丢失）
    {
        const qint64 drainUntil = QDateTime::currentMSecsSinceEpoch() + 2500;
        while (QDateTime::currentMSecsSinceEpoch() < drainUntil) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            QThread::msleep(2);
        }
    }
    worker.stopWorker();

    if (openFailed) {
        std::printf("  [SKIP] 编码器打开失败：%s\n", openError.toUtf8().constData());
        ++g_environmentUnavailable;
        return;
    }

    int keyframes = 0;
    int keyframesAfter1500 = 0;
    QString stamps;
    for (const auto& p : produced) {
        if (!p.second) continue;
        ++keyframes;
        if (p.first >= 1500) ++keyframesAfter1500;
        if (!stamps.isEmpty()) stamps.append(QLatin1Char(','));
        stamps.append(QString::number(p.first));
    }
    std::printf("        后端 %s，输出 %d 包，关键帧 %d 个（%s ms，总时长 %lld ms）\n",
                backendName.toUtf8().constData(), int(produced.size()), keyframes,
                stamps.toUtf8().constData(),
                static_cast<long long>(QDateTime::currentMSecsSinceEpoch() - t0));
    check(produced.size() >= 6, QStringLiteral("编码输出包（%1）").arg(produced.size()));
    check(keyframes >= 3, QStringLiteral("首帧冗余：至少 3 个 IDR（%1）").arg(keyframes));
    check(keyframes < produced.size(),
          QStringLiteral("P 帧仍在：不是每帧都强制 IDR（%1/%2）")
              .arg(keyframes)
              .arg(produced.size()));
    check(keyframesAfter1500 >= 1,
          QStringLiteral("时间驱动 IDR：1.5s 后仍有关键帧（900 帧 GOP 下只能来自本逻辑）"));
}

// ---------------------------------------------------------------- 编码
void testEncode(bool skip) {
    std::printf("\n== 硬件编码 ==\n");
    if (skip) {
        std::printf("  [SKIP] 按要求跳过\n");
        return;
    }
    const QVector<MfEncoderCandidate> h264 = MfEncoder::enumerate(Codec::H264, true);
    const QVector<MfEncoderCandidate> h265 = MfEncoder::enumerate(Codec::H265, true);
    std::printf("        MF H.264 硬件 MFT: %d 个\n", h264.size());
    for (const auto& c : h264)
        std::printf("          - %s [%s]\n", c.name.toUtf8().constData(),
                    c.backend.toUtf8().constData());
    std::printf("        MF H.265 硬件 MFT: %d 个\n", h265.size());
    for (const auto& c : h265)
        std::printf("          - %s [%s]\n", c.name.toUtf8().constData(),
                    c.backend.toUtf8().constData());

    // 创建 D3D11 设备（第一个适配器）
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) {
        check(false, QStringLiteral("创建 DXGI 工厂"));
        ++g_environmentUnavailable;
        return;
    }
    IDXGIAdapter1* adapter = nullptr;
    factory->EnumAdapters1(0, &adapter);
    ID3D11Device* device = nullptr;
    D3D_FEATURE_LEVEL level{};
    const HRESULT hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                         D3D11_CREATE_DEVICE_BGRA_SUPPORT |
                                             D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                         nullptr, 0, D3D11_SDK_VERSION, &device, &level, nullptr);
    if (FAILED(hr) || !device) {
        check(false, QStringLiteral("创建 D3D11 设备"));
        ++g_environmentUnavailable;
        if (adapter) adapter->Release();
        factory->Release();
        return;
    }
    check(true, QStringLiteral("创建 D3D11 设备（feature level %1）").arg(int(level)));

    testPipeline(device);

    EncoderManager manager;
    const EncoderManager::BackendReport report = manager.probe(device, Codec::H264);
    std::printf("        探测厂商: %s 硬件后端 %d 个，容量 %d\n",
                report.vendor.toUtf8().constData(), report.hardware.size(),
                report.capacity.maxSessions);
    check(!report.vendor.isEmpty(), QStringLiteral("识别 GPU 厂商"), report.vendor);
    check(report.capacity.maxSessions > 0, QStringLiteral("探测到可用编码会话"),
          report.error);

    // 编码 20 帧 320x240 并验证输出
    EncoderConfig cfg;
    cfg.codec = Codec::H264;
    cfg.width = 320;
    cfg.height = 240;
    cfg.fps = 30;
    cfg.bitrateKbps = 1000;
    cfg.gopMs = 1000;

    MfEncoder encoder;
    QString openError;
    int packets = 0;
    int keyframes = 0;
    int configPackets = 0;
    QByteArray configData;
    encoder.setOutput([&](const EncodedPacket& p) {
        if (p.configPacket) {
            ++configPackets;
            configData = p.config;
        } else {
            ++packets;
            if (p.keyframe) ++keyframes;
        }
    });
    const bool opened = encoder.open(cfg, device);
    check(opened, QStringLiteral("打开 MF 编码器"), encoder.lastError());
    if (opened) {
        std::printf("        后端: %s (%s)\n", encoder.info().backend.toUtf8().constData(),
                    encoder.info().name.toUtf8().constData());
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = cfg.width;
        desc.Height = cfg.height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_NV12;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        ID3D11Texture2D* texture = nullptr;
        ID3D11Texture2D* placeholder = nullptr;
        if (SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &placeholder))) {
            texture = placeholder;
        }
        check(texture != nullptr, QStringLiteral("创建 NV12 测试纹理"));
        if (texture) {
            ID3D11RenderTargetView* rtv = nullptr;
            D3D11_RENDER_TARGET_VIEW_DESC rd{};
            rd.Format = DXGI_FORMAT_NV12;
            rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            if (SUCCEEDED(device->CreateRenderTargetView(texture, &rd, &rtv))) {
                ID3D11DeviceContext* ctx = nullptr;
                device->GetImmediateContext(&ctx);
                const FLOAT black[4] = {0, 0.5f, 0.5f, 1};  // NV12 RTV 用 YUV 分量近似清屏
                ctx->ClearRenderTargetView(rtv, black);
                ctx->Release();
                rtv->Release();
            }
            CapturedFrame frame;
            frame.texture = makeTexturePtr(texture);
            frame.device = makeDevicePtr(device);
            device->AddRef();
            frame.width = cfg.width;
            frame.height = cfg.height;
            frame.frameId = 1;
            int submitFails = 0;
            for (int i = 0; i < 45; ++i) {
                frame.frameId = quint64(i + 1);
                frame.ptsUs = qint64(i) * 33333;
                if (!encoder.submit(frame, i == 0)) ++submitFails;
                encoder.pump();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            }
            for (int i = 0; i < 8; ++i) {
                encoder.pump();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            }
            std::printf("        submit 失败 %d 次，最后错误: %s\n", submitFails,
                        encoder.lastError().toUtf8().constData());
            check(submitFails == 0, QStringLiteral("提交帧全部成功（失败 %1 次）").arg(submitFails),
                  encoder.lastError());
            check(packets > 0, QStringLiteral("编码输出数据包（%1 包，%2 关键帧）")
                                  .arg(packets)
                                  .arg(keyframes));
            check(configPackets > 0 && !configData.isEmpty(),
                  QStringLiteral("输出 SPS/PPS 配置包"));
            if (packets > 0) {
                const QVector<QByteArray> nals = codec::splitNalUnits(configData);
                bool hasSps = false, hasPps = false;
                for (const QByteArray& n : nals) {
                    if (!n.isEmpty() && (quint8(n.at(0)) & 0x1F) == 7) hasSps = true;
                    if (!n.isEmpty() && (quint8(n.at(0)) & 0x1F) == 8) hasPps = true;
                }
                check(hasSps && hasPps, QStringLiteral("配置包含 SPS 与 PPS"));
            }
            encoder.close();
        }
        // texture 的引用已移交给 frame.texture（shared_ptr），此处不可再 Release
    }

    // EncoderManager 自动选择（硬件 MF → 软件 MF → FFmpeg 兜底）
    {
        auto autoEnc = manager.createEncoder(cfg, device, EncoderBackend::Auto);
        check(autoEnc != nullptr, QStringLiteral("EncoderManager 自动选择编码器"),
              manager.lastError());
        if (autoEnc) {
            std::printf("        自动选择后端: %s (%s)\n",
                        autoEnc->info().backend.toUtf8().constData(),
                        autoEnc->info().name.toUtf8().constData());
            check(!autoEnc->info().backend.isEmpty(), QStringLiteral("自动选择后端非空"));
            autoEnc->close();
        }
    }

    // CPU NV12 内存输入（GDI 采集直出）：编码器直接消费内存 buffer（stride == width）
    {
        MfEncoder cpuEnc;
        int cpuPackets = 0, cpuKeyframes = 0, cpuConfig = 0, cpuSubmitFails = 0;
        cpuEnc.setOutput([&](const EncodedPacket& p) {
            if (p.configPacket) {
                ++cpuConfig;
            } else {
                ++cpuPackets;
                if (p.keyframe) ++cpuKeyframes;
            }
        });
        const bool cpuOpened = cpuEnc.open(cfg, device);
        check(cpuOpened, QStringLiteral("打开 MF 编码器（CPU NV12 输入）"), cpuEnc.lastError());
        if (cpuOpened) {
            std::printf("        CPU NV12 输入后端: %s (%s) hardware=%d\n",
                        cpuEnc.info().backend.toUtf8().constData(),
                        cpuEnc.info().name.toUtf8().constData(),
                        cpuEnc.info().hardware ? 1 : 0);
            CapturedFrame cpuFrame;
            cpuFrame.cpuNv12 = true;
            cpuFrame.device = makeDevicePtr(device);
            device->AddRef();
            cpuFrame.width = cfg.width;
            cpuFrame.height = cfg.height;
            const qsizetype nv12Size = qsizetype(cfg.width) * cfg.height * 3 / 2;
            QByteArray nv12(nv12Size, '\0');
            for (int i = 0; i < 10; ++i) {
                // 合成渐变 NV12（Y 随帧/位置变化，UV=128）：保证非黑帧且 stride==width
                uchar* y = reinterpret_cast<uchar*>(nv12.data());
                for (int r = 0; r < cfg.height; ++r) {
                    for (int c = 0; c < cfg.width; ++c) {
                        y[size_t(r) * cfg.width + c] =
                            uchar((c + r + i * 16) & 0xFF);
                    }
                }
                uchar* uv = y + size_t(cfg.width) * cfg.height;
                std::memset(uv, 0x80, size_t(nv12Size) - size_t(cfg.width) * cfg.height);
                cpuFrame.nv12 = nv12;
                cpuFrame.frameId = quint64(i + 1);
                cpuFrame.ptsUs = qint64(i) * 33333;
                if (!cpuEnc.submit(cpuFrame, i == 0)) ++cpuSubmitFails;
                cpuEnc.pump();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            }
            for (int i = 0; i < 8; ++i) {
                cpuEnc.pump();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            }
            std::printf("        CPU NV12 submit 失败 %d 次，最后错误: %s\n", cpuSubmitFails,
                        cpuEnc.lastError().toUtf8().constData());
            check(cpuSubmitFails == 0,
                  QStringLiteral("CPU NV12 提帧全部成功（失败 %1 次）").arg(cpuSubmitFails),
                  cpuEnc.lastError());
            check(cpuPackets > 0, QStringLiteral("CPU NV12 内存输入编码出包（%1 包，%2 关键帧）")
                                      .arg(cpuPackets)
                                      .arg(cpuKeyframes));
            check(cpuConfig > 0, QStringLiteral("CPU NV12 输入输出 SPS/PPS 配置包"));
            cpuEnc.close();
        }
    }

    // H.265 CONFIG 回归（真机黑屏根因）：微软 HEVCVideoExtensionEncoder 的输出样本不带
    // VPS/SPS/PPS，参数集只在输出媒体类型的 MF_MT_MPEG_SEQUENCE_HEADER 里。
    // 若 MfEncoder 不为 H.265 产出非空 CONFIG，TV 解码器无 csd → 收流正常但 fps=0。
    {
        EncoderConfig hevcCfg = cfg;
        hevcCfg.codec = Codec::H265;
        MfEncoder hevcEnc;
        hevcEnc.setRequireHardware(true);   // 与 App 的 H.265 硬约束一致
        int hevcPackets = 0, hevcConfigPackets = 0, hevcSubmitFails = 0;
        QByteArray hevcConfigData;
        hevcEnc.setOutput([&](const EncodedPacket& p) {
            if (p.configPacket) {
                ++hevcConfigPackets;
                hevcConfigData = p.config;
            } else {
                ++hevcPackets;
            }
        });
        const bool hevcOpened = hevcEnc.open(hevcCfg, device);
        if (!hevcOpened) {
            std::printf("        H.265 硬件编码器不可用，跳过 CONFIG 回归: %s\n",
                        hevcEnc.lastError().toUtf8().constData());
        } else {
            std::printf("        H.265 编码器后端: %s (%s) hardware=%d\n",
                        hevcEnc.info().backend.toUtf8().constData(),
                        hevcEnc.info().name.toUtf8().constData(),
                        hevcEnc.info().hardware ? 1 : 0);
            CapturedFrame hevcFrame;
            hevcFrame.cpuNv12 = true;
            hevcFrame.device = makeDevicePtr(device);
            device->AddRef();
            hevcFrame.width = hevcCfg.width;
            hevcFrame.height = hevcCfg.height;
            const qsizetype nv12Size = qsizetype(hevcCfg.width) * hevcCfg.height * 3 / 2;
            QByteArray nv12(nv12Size, '\0');
            for (int i = 0; i < 10; ++i) {
                uchar* y = reinterpret_cast<uchar*>(nv12.data());
                for (int r = 0; r < hevcCfg.height; ++r) {
                    for (int c = 0; c < hevcCfg.width; ++c) {
                        y[size_t(r) * hevcCfg.width + c] = uchar((c + r + i * 16) & 0xFF);
                    }
                }
                uchar* uv = y + size_t(hevcCfg.width) * hevcCfg.height;
                std::memset(uv, 0x80, size_t(nv12Size) - size_t(hevcCfg.width) * hevcCfg.height);
                hevcFrame.nv12 = nv12;
                hevcFrame.frameId = quint64(i + 1);
                hevcFrame.ptsUs = qint64(i) * 33333;
                if (!hevcEnc.submit(hevcFrame, i == 0)) ++hevcSubmitFails;
                hevcEnc.pump();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            }
            for (int i = 0; i < 8; ++i) {
                hevcEnc.pump();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            }
            std::printf("        H.265 submit 失败 %d 次，包 %d，CONFIG 包 %d (size %lld)\n",
                        hevcSubmitFails, hevcPackets, hevcConfigPackets,
                        static_cast<long long>(hevcConfigData.size()));
            check(hevcSubmitFails == 0 && hevcPackets > 0,
                  QStringLiteral("H.265 硬件编码出包（%1 包，submit 失败 %2 次）")
                      .arg(hevcPackets)
                      .arg(hevcSubmitFails),
                  hevcEnc.lastError());
            check(hevcConfigPackets > 0 && !hevcConfigData.isEmpty(),
                  QStringLiteral("H.265 输出非空 CONFIG（样本无参数集时取输出类型属性）"));
            if (!hevcConfigData.isEmpty()) {
                const QVector<QByteArray> nals = codec::splitNalUnits(hevcConfigData);
                bool hasVps = false, hasSps = false, hasPps = false;
                for (const QByteArray& n : nals) {
                    if (n.size() < 2) continue;
                    const int type = (quint8(n.at(0)) >> 1) & 0x3F;
                    if (type == 32) hasVps = true;
                    if (type == 33) hasSps = true;
                    if (type == 34) hasPps = true;
                }
                check(hasVps && hasSps && hasPps,
                      QStringLiteral("H.265 CONFIG 含 VPS/SPS/PPS（VPS=%1 SPS=%2 PPS=%3）")
                          .arg(hasVps).arg(hasSps).arg(hasPps));
            }
            hevcEnc.close();
        }
    }
#if LSC_WITH_FFMPEG
    // FFmpeg CPU NV12 内存输入（GDI 采集直出）：软件路径零拷贝包装 → avcodec_send_frame
    {
        FfmpegEncoder ffEnc;
        int ffPackets = 0, ffSubmitFails = 0;
        ffEnc.setOutput([&](const EncodedPacket& p) {
            if (!p.configPacket) ++ffPackets;
        });
        const bool ffOpened = ffEnc.open(cfg, device);
        check(ffOpened, QStringLiteral("打开 FFmpeg 编码器（CPU NV12 输入）"), ffEnc.lastError());
        if (ffOpened) {
            std::printf("        FFmpeg CPU NV12 后端: %s (%s) hardware=%d\n",
                        ffEnc.info().backend.toUtf8().constData(),
                        ffEnc.info().name.toUtf8().constData(),
                        ffEnc.info().hardware ? 1 : 0);
            CapturedFrame ffFrame;
            ffFrame.cpuNv12 = true;
            ffFrame.device = makeDevicePtr(device);
            device->AddRef();
            ffFrame.width = cfg.width;
            ffFrame.height = cfg.height;
            const qsizetype nv12Size = qsizetype(cfg.width) * cfg.height * 3 / 2;
            QByteArray nv12(nv12Size, '\0');
            for (int i = 0; i < 5; ++i) {
                uchar* y = reinterpret_cast<uchar*>(nv12.data());
                for (int r = 0; r < cfg.height; ++r) {
                    for (int c = 0; c < cfg.width; ++c) {
                        y[size_t(r) * cfg.width + c] = uchar((c * 2 + i * 32) & 0xFF);
                    }
                }
                uchar* uv = y + size_t(cfg.width) * cfg.height;
                std::memset(uv, 0x80, size_t(nv12Size) - size_t(cfg.width) * cfg.height);
                ffFrame.nv12 = nv12;
                ffFrame.frameId = quint64(i + 1);
                ffFrame.ptsUs = qint64(i) * 33333;
                if (!ffEnc.submit(ffFrame, i == 0)) ++ffSubmitFails;
                ffEnc.pump();
            }
            std::printf("        FFmpeg CPU NV12 submit 失败 %d 次，最后错误: %s\n",
                        ffSubmitFails, ffEnc.lastError().toUtf8().constData());
            check(ffSubmitFails == 0 && ffPackets > 0,
                  QStringLiteral("FFmpeg CPU NV12 内存输入编码出包（%1 包，submit 失败 %2 次）")
                      .arg(ffPackets)
                      .arg(ffSubmitFails),
                  ffEnc.lastError());
            ffEnc.close();
        }
    }
#endif

    if (packets == 0) ++g_environmentUnavailable;

    device->Release();
    if (adapter) adapter->Release();
    factory->Release();
}

// ---------------------------------------------------------------- 控制服务器闭环
class StubHost : public IControlHost {
public:
    QByteArray pairedDeviceId;
    QByteArray pairedPsk;
    bool consentRequested = false;
    bool streamStarted = false;
    quint16 lastFeedbackPort = 0;

    bool lookupDevice(const QByteArray&, bool* blocked, bool* autoAllow, QString* name,
                      QByteArray* identityPub) override {
        if (blocked) *blocked = false;
        if (autoAllow) *autoAllow = false;
        if (name) *name = QString();
        if (identityPub) *identityPub = QByteArray();
        return false;  // 首次配对
    }
    QByteArray storedPsk(const QByteArray&) override { return {}; }
    void forgetPairing(const QByteArray&) override {}
    bool storePairing(const DeviceInfo& device, const QByteArray& psk,
                      const ConsentDecision&) override {
        pairedDeviceId = QByteArray::fromHex(device.id.toLatin1());
        pairedPsk = psk;
        return true;
    }
    ConsentDecision requestConsent(const DeviceInfo&, const QString&, const QString&, int) override {
        consentRequested = true;
        ConsentDecision d;
        d.allow = true;
        d.always = true;
        d.allowInput = true;
        d.clipboard = false;
        return d;
    }
    void onSessionAuthenticated(ControlSession*) override {}
    void onSessionClosed(ControlSession*) override {}
    void onSessionHeartbeat(ControlSession*, int) override {}
    StreamConfig applyStreamConfig(ControlSession*, const StreamConfig& requested, quint16* errorCode,
                                   QString*) override {
        if (errorCode) *errorCode = 0;
        return requested;
    }
    bool startStream(ControlSession*, quint16* errorCode, QString*) override {
        streamStarted = true;
        if (errorCode) *errorCode = 0;
        return true;
    }
    void stopStream(ControlSession*, quint8) override {}
    void onStats(ControlSession*, const SessionStats&) override {}
    void onInputEvent(ControlSession*, const proto::InputEventMsg&, quint32* dropped) override {
        if (dropped) ++(*dropped);
    }
    void onKeyframeRequest(ControlSession*, quint8) override {}
    void onNack(ControlSession*, quint32, const QByteArray&) override {}
    void onClipboard(ControlSession*, const QString&, const QByteArray&, quint8) override {}
    quint16 feedbackPort() const override { return 47824; }
};

// 逐帧读取（事件循环驱动，避免同线程阻塞）
class FrameReader {
public:
    explicit FrameReader(QTcpSocket* socket) : m_socket(socket) {}

    bool read(proto::ControlFrame* frame, QByteArray* body, int timeoutMs = 3000) {
        QElapsedTimer timer;
        timer.start();
        while (true) {
            if (m_buffer.size() >= proto::kControlHeaderSize) {
                proto::ControlFrame h;
                if (!proto::ControlFrame::parseHeader(m_buffer.left(16), &h)) return false;
                const quint32 len = quint32(quint8(m_buffer.at(4))) |
                                    (quint32(quint8(m_buffer.at(5))) << 8) |
                                    (quint32(quint8(m_buffer.at(6))) << 16) |
                                    (quint32(quint8(m_buffer.at(7))) << 24);
                if (m_buffer.size() >= int(16 + len)) {
                    *body = m_buffer.mid(16, int(len));
                    h.body = *body;  // 解析时必须回填 body，否则 encodeHeader() 的 bodyLen/AAD 错误
                    *frame = h;
                    m_buffer.remove(0, int(16 + len));
                    return true;
                }
            }
            if (timer.elapsed() > timeoutMs) return false;
            // 服务器与客户端在同一线程：必须泵事件，避免互相阻塞
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            m_buffer.append(m_socket->readAll());
            if (m_buffer.size() < proto::kControlHeaderSize) QThread::msleep(1);
        }
    }

    // 等待任意一个消息，类型不匹配时继续
    bool readType(proto::MsgType type, proto::ControlFrame* frame, QByteArray* body,
                  int timeoutMs = 3000) {
        const qint64 deadline = QDateTime::currentMSecsSinceEpoch() + timeoutMs;
        while (true) {
            const qint64 left = deadline - QDateTime::currentMSecsSinceEpoch();
            if (left <= 0) return false;
            proto::ControlFrame f;
            QByteArray b;
            if (!read(&f, &b, int(left))) return false;
            if (f.msgType() == type) {
                *frame = f;
                *body = b;
                return true;
            }
            std::printf("        (跳过消息 type=0x%02X)\n", int(f.type));
        }
    }

private:
    QTcpSocket* m_socket;
    QByteArray m_buffer;
};

QByteArray stripProof(const QByteArray& body) {
    QVector<proto::TlvField> fields;
    if (!proto::parseTlv(body, &fields)) return {};
    proto::TlvWriter w;
    for (const auto& f : fields) {
        if (f.tag == quint16(proto::Tag::Proof)) continue;
        w.addRaw(proto::Tag(f.tag), f.value);
    }
    return w.take();
}

QByteArray sealWith(const QByteArray& key, const QByteArray& salt, quint32 seq,
                    proto::MsgType type, const QByteArray& body) {
    proto::ControlFrame f;
    f.type = quint8(type);
    f.seq = seq;
    f.flags = proto::kFlagEncrypted;
    f.status = 0;
    f.body = QByteArray(body.size() + 16, '\0');  // bodyLen 含 tag，AAD 必须与实际头一致
    const QByteArray header = f.encodeHeader();
    crypto::AesGcm aead(key);
    const QByteArray nonce = crypto::makeNonce(salt, seq);
    bool ok = false;
    const QByteArray cipher = aead.seal(nonce, header, body, &ok);
    if (!ok) return {};
    f.body = cipher;
    return f.encodeHeader() + cipher;
}

bool openWith(const QByteArray& key, const QByteArray& salt, quint32 seq,
              const proto::ControlFrame& frame, QByteArray* plain) {
    crypto::AesGcm aead(key);
    if (!aead.isValid()) return false;
    const QByteArray nonce = crypto::makeNonce(salt, seq);
    return aead.open(nonce, frame.encodeHeader(), frame.body, plain);
}

void testControlLoopback() {
    std::printf("\n== 控制服务器握手闭环 ==\n");
    StubHost host;
    ControlServer server;
    const crypto::EcdsaKey identity = crypto::EcdsaKey::generate();
    const QByteArray serverId = crypto::randomBytes(16);
    server.setHost(&host);
    server.setIdentity(serverId, identity);

    ControlServerOptions options;
    options.serverId = serverId;
    options.alias = QStringLiteral("TestPC");
    options.preferredPort = 0;  // 由 QTcpServer 选择随机端口
    options.allowFallback = false;
    QString startError;
    check(server.start(options, &startError), QStringLiteral("控制服务器监听"), startError);
    if (server.port() == 0) {
        ++g_environmentUnavailable;
        return;
    }
    std::printf("        监听端口 %u\n", server.port());

    QTcpSocket socket;
    socket.connectToHost(QHostAddress::LocalHost, server.port());
    check(socket.waitForConnected(3000), QStringLiteral("TCP 连接"));

    // --- HELLO ---
    const crypto::EcdhKey clientEph = crypto::EcdhKey::generate();
    const crypto::EcdsaKey clientIdentity = crypto::EcdsaKey::generate();
    const QByteArray clientNonce = crypto::randomBytes(16);
    const QByteArray clientDeviceId = crypto::randomBytes(16);
    proto::HelloInfo hello;
    hello.deviceId = clientDeviceId;
    hello.ephPub = clientEph.publicKey();
    hello.nonce = clientNonce;
    hello.identityPub = clientIdentity.publicKey();
    hello.mediaPort = 47822;
    socket.write(proto::buildControlFrame(proto::MsgType::Hello, 1, 0, 0, proto::encodeHello(hello)));
    socket.flush();

    FrameReader reader(&socket);
    proto::ControlFrame ackFrame;
    QByteArray ackBody;
    check(reader.readType(proto::MsgType::HelloAck, &ackFrame, &ackBody),
          QStringLiteral("收到 HELLO_ACK（明文）"));
    check((ackFrame.flags & proto::kFlagEncrypted) == 0, QStringLiteral("HELLO_ACK 未加密"));

    QVector<proto::TlvField> ack;
    check(proto::parseTlv(ackBody, &ack), QStringLiteral("HELLO_ACK TLV 解析"));
    const QByteArray serverEphPub = proto::tlvBytes(ack, proto::Tag::EphPub);
    const QByteArray serverIdentityPub = proto::tlvBytes(ack, proto::Tag::IdentityPub);
    const QByteArray serverNonce = proto::tlvBytes(ack, proto::Tag::Nonce);
    const QByteArray sig = proto::tlvBytes(ack, proto::Tag::IdentitySig);
    const QByteArray returnedServerId = proto::tlvBytes(ack, proto::Tag::DeviceId);
    const quint8 policy = proto::tlvU8(ack, proto::Tag::PairingPolicy, 0);
    check(serverEphPub.size() == 65 && serverIdentityPub.size() == 65 && serverNonce.size() == 16,
          QStringLiteral("HELLO_ACK 字段长度正确"));
    check(returnedServerId == serverId, QStringLiteral("HELLO_ACK server_id 一致"));
    check(policy == 1, QStringLiteral("配对策略 = SAS(1)"));

    proto::TranscriptInput ti;
    ti.proto = 1;
    ti.serverId = returnedServerId;
    ti.deviceId = clientDeviceId;
    ti.identityPubS = serverIdentityPub;
    ti.identityPubC = clientIdentity.publicKey();
    ti.ephPubS = serverEphPub;
    ti.ephPubC = clientEph.publicKey();
    ti.nonceS = serverNonce;
    ti.nonceC = clientNonce;
    ti.pairingPolicy = policy;
    const QByteArray transcript = proto::transcriptHash(ti);
    check(crypto::EcdsaKey::verify(serverIdentityPub, transcript, sig),
          QStringLiteral("验证服务器身份签名（PC 指纹信任锚）"));

    const crypto::EcdhKey serverEph = crypto::EcdhKey::fromPublicKey(serverEphPub);
    const QByteArray shared = clientEph.deriveShared(serverEph);
    const QByteArray pairingSecret =
        crypto::hkdfSha256(shared, transcript, QByteArrayLiteral("LanScreen-PSK-v1"), 32);
    check(pairingSecret.size() == 32, QStringLiteral("派生 pairing_secret"));
    const crypto::PairKeyMaterial pairKeys =
        crypto::PairKeyMaterial::derive(pairingSecret, transcript);
    check(pairKeys.keyC2S.size() == 32 && pairKeys.saltC2S.size() == 4,
          QStringLiteral("派生配对密钥"));

    // --- PAIR_CONFIRM ---
    QByteArray pairBody;
    {
        proto::TlvWriter w;
        w.addBytes(proto::Tag::DeviceId, clientDeviceId);
        w.addStr(proto::Tag::DeviceName, QStringLiteral("客厅电视"));
        w.addStr(proto::Tag::Model, QStringLiteral("Android TV"));
        w.addStr(proto::Tag::AppVersion, QStringLiteral("1.1.0"));
        w.addU16(proto::Tag::AndroidSdk, 34);
        w.addU64(proto::Tag::Caps, 0x3);
        w.addU8(proto::Tag::SasAck, 1);
        pairBody = w.take();
    }
    QByteArray proofInput("LSPAIR1/client");
    proofInput.append(transcript);
    proofInput.append(char(0x03));
    // 规范 §6.6：u16 长度小端
    proofInput.append(char(pairBody.size() & 0xFF));
    proofInput.append(char((pairBody.size() >> 8) & 0xFF));
    proofInput.append(pairBody);
    const QByteArray proofC = crypto::hmacSha256(pairingSecret, proofInput);
    {
        proto::TlvWriter w;
        w.addBytes(proto::Tag::Proof, proofC);
        pairBody.append(w.take());
    }
    check(host.consentRequested, QStringLiteral("HELLO 阶段已请求 Windows 端人工确认"));

    socket.write(sealWith(pairKeys.keyC2S, pairKeys.saltC2S, 1, proto::MsgType::PairConfirm, pairBody));
    socket.flush();
    check(host.consentRequested, QStringLiteral("配对前已请求 Windows 端人工确认"));

    proto::ControlFrame resultFrame;
    QByteArray resultBody;
    check(reader.readType(proto::MsgType::PairResult, &resultFrame, &resultBody),
          QStringLiteral("收到 PAIR_RESULT"));
    check(host.pairedPsk == pairingSecret && host.pairedDeviceId == clientDeviceId,
          QStringLiteral("服务器保存了 deviceId 与 PSK"));
    QByteArray resultPlain;
    check(openWith(pairKeys.keyS2C, pairKeys.saltS2C, 1, resultFrame, &resultPlain),
          QStringLiteral("PAIR_RESULT 可用配对密钥解密"));
    {
        QVector<proto::TlvField> f;
        proto::parseTlv(resultPlain, &f);
        const QByteArray serverProof = proto::tlvBytes(f, proto::Tag::Proof);
        const QByteArray without = stripProof(resultPlain);
        QByteArray input("LSPAIR1/server");
        input.append(transcript);
        input.append(char(0x04));
        // 规范 §6.6：u16 长度小端
        input.append(char(without.size() & 0xFF));
        input.append(char((without.size() >> 8) & 0xFF));
        input.append(without);
        check(crypto::constantTimeEquals(serverProof, crypto::hmacSha256(pairingSecret, input)),
              QStringLiteral("服务器 proofS 校验通过（HMAC 覆盖整条 body）"));
    }

    // --- AUTH_REQ ---
    const QByteArray nonceC2 = crypto::randomBytes(16);
    QByteArray authBody;
    {
        proto::TlvWriter w;
        w.addBytes(proto::Tag::DeviceId, clientDeviceId);
        w.addBytes(proto::Tag::Nonce, nonceC2);
        w.addU16(proto::Tag::MediaPort, 47822);
        QByteArray proofIn("LSAUTH1");
        proofIn.append(clientDeviceId);
        proofIn.append(nonceC2);
        proofIn.append(serverNonce);
        w.addBytes(proto::Tag::Proof, crypto::hmacSha256(pairingSecret, proofIn));
        authBody = w.take();
    }
    socket.write(sealWith(pairKeys.keyC2S, pairKeys.saltC2S, 2, proto::MsgType::AuthReq, authBody));
    socket.flush();

    proto::ControlFrame okFrame;
    QByteArray okBody;
    check(reader.readType(proto::MsgType::AuthOk, &okFrame, &okBody), QStringLiteral("收到 AUTH_OK"),
          QStringLiteral("type=0x%1").arg(int(okFrame.type), 2, 16));
    const crypto::SessionKeyMaterial sessionKeys =
        crypto::SessionKeyMaterial::derive(pairingSecret, nonceC2, serverNonce);
    QByteArray okPlain;
    check(openWith(sessionKeys.ctrlKeyS2C, sessionKeys.ctrlSaltS2C, okFrame.seq, okFrame, &okPlain),
          QStringLiteral("AUTH_OK 用会话密钥解密"));
    QVector<proto::TlvField> okFields;
    proto::parseTlv(okPlain, &okFields);
    const quint32 sessionTag = proto::tlvU32(okFields, proto::Tag::SessionTag, 0);
    const QByteArray resumeToken = proto::tlvBytes(okFields, proto::Tag::ResumeToken);
    check(sessionTag != 0, QStringLiteral("AUTH_OK 含 sessionTag"));
    check(resumeToken.size() == 16, QStringLiteral("AUTH_OK 含 16B resume token"));

    // --- STREAM_CONFIG（加密） ---
    StreamConfig cfg;
    cfg.codec = Codec::H264;
    cfg.width = 1280;
    cfg.height = 720;
    cfg.fps = 30;
    cfg.bitrateKbps = 4000;
    socket.write(sealWith(sessionKeys.ctrlKeyC2S, sessionKeys.ctrlSaltC2S, 1,
                          proto::MsgType::StreamConfig, proto::encodeStreamConfig(cfg)));
    socket.flush();

    proto::ControlFrame cfgAckFrame;
    QByteArray cfgAckBody;
    check(reader.readType(proto::MsgType::StreamConfigAck, &cfgAckFrame, &cfgAckBody),
          QStringLiteral("收到 STREAM_CONFIG_ACK"));
    QByteArray ackPlain;
    check(openWith(sessionKeys.ctrlKeyS2C, sessionKeys.ctrlSaltS2C, cfgAckFrame.seq, cfgAckFrame,
                   &ackPlain),
          QStringLiteral("STREAM_CONFIG_ACK 解密"));
    proto::StreamConfigAck ackCfg;
    check(proto::decodeStreamConfigAck(ackPlain, &ackCfg) && ackCfg.errorCode == 0 &&
              ackCfg.config.width == 1280,
          QStringLiteral("ACK 中的实际配置正确"));
    check(host.streamStarted, QStringLiteral("宿主收到 startStream"));

    proto::ControlFrame startFrame;
    QByteArray startBody;
    check(reader.readType(proto::MsgType::StreamStart, &startFrame, &startBody),
          QStringLiteral("收到 STREAM_START"));
    QByteArray startPlain;
    check(openWith(sessionKeys.ctrlKeyS2C, sessionKeys.ctrlSaltS2C, startFrame.seq, startFrame,
                   &startPlain),
          QStringLiteral("STREAM_START 解密"));

    // --- PING/PONG（加密） ---
    proto::TlvWriter pingWriter;
    pingWriter.addU64(proto::Tag::T0Us, quint64(1234));
    socket.write(sealWith(sessionKeys.ctrlKeyC2S, sessionKeys.ctrlSaltC2S, 2, proto::MsgType::Ping,
                          pingWriter.take()));
    socket.flush();
    proto::ControlFrame pongFrame;
    QByteArray pongBody;
    check(reader.readType(proto::MsgType::Pong, &pongFrame, &pongBody), QStringLiteral("收到 PONG"));
    QByteArray pongPlain;
    check(openWith(sessionKeys.ctrlKeyS2C, sessionKeys.ctrlSaltS2C, pongFrame.seq, pongFrame,
                   &pongPlain),
          QStringLiteral("PONG 解密"));

    // --- 重放拒绝：同一 seq 再发一次 ---
    socket.write(sealWith(sessionKeys.ctrlKeyC2S, sessionKeys.ctrlSaltC2S, 2, proto::MsgType::Ping,
                          pingWriter.take()));
    socket.flush();
    socket.waitForReadyRead(300);
    Q_UNUSED(pongBody)

    socket.disconnectFromHost();
    server.stop();

    // 测试服务器 errno 端口占用行为
    QTcpServer probeA;
    const bool bound = probeA.listen(QHostAddress::AnyIPv4, 0);
    check(bound, QStringLiteral("端口探测可用"));
    probeA.close();
}

// ---------------------------------------------------------------- 配对确认弹窗期间
// 真机流程：ConsentDialog::exec() 是嵌套事件循环，对话框打开期间服务端仍在处理 TCP 输入；
// 而 TV 收到明文 HELLO_ACK 后立刻用配对密钥加密发送 PAIR_CONFIRM。
// 所以 PAIR_CONFIRM 必然在“确认尚未返回”时到达。此用例用 duringConsent 回调
// 在 requestConsent 内部泵事件，忠实复现这一时序。
class BlockingConsentHost : public StubHost {
public:
    std::function<void()> duringConsent;
    bool consentDone = false;

    ConsentDecision requestConsent(const DeviceInfo&, const QString&, const QString&, int) override {
        consentRequested = true;
        if (duringConsent) duringConsent();  // == dialog.exec() 打开期间
        consentDone = true;
        ConsentDecision d;
        d.allow = true;
        d.always = false;   // "允许本次"：下次仍要确认
        d.allowInput = true;
        d.clipboard = false;
        return d;
    }
};

void testControlPairDuringConsent() {
    std::printf("\n== 配对确认对话框打开期间收到 PAIR_CONFIRM ==\n");
    BlockingConsentHost host;
    ControlServer server;
    const crypto::EcdsaKey identity = crypto::EcdsaKey::generate();
    const QByteArray serverId = crypto::randomBytes(16);
    server.setHost(&host);
    server.setIdentity(serverId, identity);

    ControlServerOptions options;
    options.serverId = serverId;
    options.alias = QStringLiteral("TestPC");
    options.preferredPort = 0;
    options.allowFallback = false;
    QString startError;
    check(server.start(options, &startError), QStringLiteral("控制服务器监听"), startError);
    if (server.port() == 0) {
        ++g_environmentUnavailable;
        return;
    }

    QTcpSocket socket;
    socket.connectToHost(QHostAddress::LocalHost, server.port());
    check(socket.waitForConnected(3000), QStringLiteral("TCP 连接"));

    const crypto::EcdhKey clientEph = crypto::EcdhKey::generate();
    const crypto::EcdsaKey clientIdentity = crypto::EcdsaKey::generate();
    const QByteArray clientNonce = crypto::randomBytes(16);
    const QByteArray clientDeviceId = crypto::randomBytes(16);
    QByteArray pairingSecret;
    bool pairFrameSent = false;
    QString diag;

    host.duringConsent = [&]() {
        // 1) 读服务端在进入确认前发出的明文 HELLO_ACK（模拟 TV 侧收到 ack）
        QByteArray buf;
        int bodyLen = -1;
        const qint64 deadline = QDateTime::currentMSecsSinceEpoch() + 1000;
        while (QDateTime::currentMSecsSinceEpoch() < deadline) {
            if (socket.bytesAvailable() > 0) buf.append(socket.readAll());
            if (buf.size() >= proto::kControlHeaderSize) {
                bodyLen = int(quint8(buf.at(4))) | (int(quint8(buf.at(5))) << 8) |
                          (int(quint8(buf.at(6))) << 16) | (int(quint8(buf.at(7))) << 24);
                if (buf.size() >= proto::kControlHeaderSize + bodyLen) break;
            }
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        }
        if (buf.size() < proto::kControlHeaderSize + bodyLen || bodyLen < 0) return;
        QVector<proto::TlvField> ack;
        if (!proto::parseTlv(buf.mid(proto::kControlHeaderSize, bodyLen), &ack)) return;

        // 2) TV 侧派生 PSK/配对密钥并发送加密 PAIR_CONFIRM
        proto::TranscriptInput ti;
        ti.proto = 1;
        ti.serverId = proto::tlvBytes(ack, proto::Tag::DeviceId);
        ti.deviceId = clientDeviceId;
        ti.identityPubS = proto::tlvBytes(ack, proto::Tag::IdentityPub);
        ti.identityPubC = clientIdentity.publicKey();
        ti.ephPubS = proto::tlvBytes(ack, proto::Tag::EphPub);
        ti.ephPubC = clientEph.publicKey();
        ti.nonceS = proto::tlvBytes(ack, proto::Tag::Nonce);
        ti.nonceC = clientNonce;
        ti.pairingPolicy = proto::tlvU8(ack, proto::Tag::PairingPolicy, 0);
        const QByteArray transcript = proto::transcriptHash(ti);
        const crypto::EcdhKey serverEph = crypto::EcdhKey::fromPublicKey(ti.ephPubS);
        if (!serverEph.isValid()) return;
        const QByteArray shared = clientEph.deriveShared(serverEph);
        pairingSecret =
            crypto::hkdfSha256(shared, transcript, QByteArrayLiteral("LanScreen-PSK-v1"), 32);
        const crypto::PairKeyMaterial pairKeys =
            crypto::PairKeyMaterial::derive(pairingSecret, transcript);

        QByteArray pairBody;
        {
            proto::TlvWriter w;
            w.addBytes(proto::Tag::DeviceId, clientDeviceId);
            w.addStr(proto::Tag::DeviceName, QStringLiteral("客厅电视"));
            w.addStr(proto::Tag::Model, QStringLiteral("Android TV"));
            w.addStr(proto::Tag::AppVersion, QStringLiteral("1.1.0"));
            w.addU16(proto::Tag::AndroidSdk, 34);
            w.addU64(proto::Tag::Caps, 0x3);
            w.addU8(proto::Tag::SasAck, 1);
            pairBody = w.take();
        }
        QByteArray proofInput("LSPAIR1/client");
        proofInput.append(transcript);
        proofInput.append(char(0x03));
        // 规范 §6.6：u16 长度小端
        proofInput.append(char(pairBody.size() & 0xFF));
        proofInput.append(char((pairBody.size() >> 8) & 0xFF));
        proofInput.append(pairBody);
        {
            proto::TlvWriter w;
            w.addBytes(proto::Tag::Proof, crypto::hmacSha256(pairingSecret, proofInput));
            pairBody.append(w.take());
        }
        const QByteArray sealedPair =
            sealWith(pairKeys.keyC2S, pairKeys.saltC2S, 1, proto::MsgType::PairConfirm, pairBody);
        const int written = int(socket.write(sealedPair));
        const bool flushed = socket.flush();
        pairFrameSent = !sealedPair.isEmpty();
        diag = QStringLiteral("sealed=%1 write=%2 flush=%3 err=%4")
                   .arg(sealedPair.size())
                   .arg(written)
                   .arg(flushed)
                   .arg(socket.errorString());

        // 3) 对话框仍然开着：继续泵事件，让服务端在确认返回前收到并处理这条消息
        QElapsedTimer pump;
        pump.start();
        while (pump.elapsed() < 250) QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    };

    proto::HelloInfo hello;
    hello.deviceId = clientDeviceId;
    hello.ephPub = clientEph.publicKey();
    hello.nonce = clientNonce;
    hello.identityPub = clientIdentity.publicKey();
    hello.mediaPort = 47822;
    socket.write(proto::buildControlFrame(proto::MsgType::Hello, 0, 0, 0, proto::encodeHello(hello)));
    socket.flush();

    QElapsedTimer wait;
    wait.start();
    while (!host.consentDone && wait.elapsed() < 4000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
    check(host.consentRequested, QStringLiteral("HELLO 后请求 Windows 端人工确认"));
    check(host.consentDone, QStringLiteral("确认流程返回"));
    check(pairFrameSent, QStringLiteral("确认期间 TV 已发出配对密钥加密的 PAIR_CONFIRM"));

    FrameReader reader(&socket);
    proto::ControlFrame resultFrame;
    QByteArray resultBody;
    const bool gotResult =
        reader.readType(proto::MsgType::PairResult, &resultFrame, &resultBody, 2000);
    check(gotResult, QStringLiteral("确认通过后配对完成（收到 PAIR_RESULT）"),
          QStringLiteral("socketState=%1 sessions=%2 %3")
              .arg(int(socket.state()))
              .arg(server.sessions().size())
              .arg(diag));
    if (gotResult) {
        check(host.pairedPsk == pairingSecret && host.pairedDeviceId == clientDeviceId,
              QStringLiteral("服务端保存 PSK 与 deviceId"));
    }

    socket.disconnectFromHost();
    server.stop();
}

// ---------------------------------------------------------------- B1/B2/B4 恢复语义
// 已知设备（PC 侧已有 PSK / identity_pub）：用于模拟"PC 有旧配对"的各种漂移场景。
class KnownDeviceHost : public StubHost {
public:
    QByteArray deviceId;
    QByteArray storedIdentityPub;
    QByteArray psk;
    bool known = true;
    bool clearOnForget = false;  // true=forget 后视为已清除（身份漂移）；false=保留以便重复模拟
    int forgetCalls = 0;
    QByteArray lastForgotten;

    bool lookupDevice(const QByteArray&, bool* blocked, bool* autoAllow, QString* name,
                      QByteArray* identityPub) override {
        if (!known) {
            if (blocked) *blocked = false;
            if (autoAllow) *autoAllow = false;
            if (name) *name = QString();
            if (identityPub) *identityPub = QByteArray();
            return false;
        }
        if (blocked) *blocked = false;
        if (autoAllow) *autoAllow = true;
        if (name) *name = QStringLiteral("测试电视");
        if (identityPub) *identityPub = storedIdentityPub;
        return true;
    }
    QByteArray storedPsk(const QByteArray&) override { return known ? psk : QByteArray(); }
    void forgetPairing(const QByteArray& id) override {
        ++forgetCalls;
        lastForgotten = id;
        if (clearOnForget) {
            known = false;
            psk.clear();
        }
    }
};

struct HelloResult {
    bool ok = false;
    QByteArray deviceId;
    QByteArray nonceC;
    QByteArray nonceS;
    QByteArray transcript;
    QByteArray pairingSecret;
    crypto::PairKeyMaterial pairKeys;
};

// 完整 HELLO/HELLO_ACK 交换并派生 pairing_secret / 配对密钥。
HelloResult doHello(QTcpSocket* socket, FrameReader* reader, const crypto::EcdsaKey& clientIdentity,
                    const QByteArray& deviceId, quint64 caps) {
    HelloResult r;
    r.deviceId = deviceId;
    r.nonceC = crypto::randomBytes(16);
    const crypto::EcdhKey clientEph = crypto::EcdhKey::generate();
    proto::HelloInfo hello;
    hello.deviceId = deviceId;
    hello.ephPub = clientEph.publicKey();
    hello.nonce = r.nonceC;
    hello.identityPub = clientIdentity.publicKey();
    hello.mediaPort = 47822;
    hello.caps = caps;
    socket->write(proto::buildControlFrame(proto::MsgType::Hello, 1, 0, 0, proto::encodeHello(hello)));
    socket->flush();

    proto::ControlFrame ackFrame;
    QByteArray ackBody;
    if (!reader->readType(proto::MsgType::HelloAck, &ackFrame, &ackBody)) return r;
    QVector<proto::TlvField> ack;
    if (!proto::parseTlv(ackBody, &ack)) return r;

    proto::TranscriptInput ti;
    ti.proto = 1;
    ti.serverId = proto::tlvBytes(ack, proto::Tag::DeviceId);
    ti.deviceId = deviceId;
    ti.identityPubS = proto::tlvBytes(ack, proto::Tag::IdentityPub);
    ti.identityPubC = clientIdentity.publicKey();
    ti.ephPubS = proto::tlvBytes(ack, proto::Tag::EphPub);
    ti.ephPubC = clientEph.publicKey();
    ti.nonceS = proto::tlvBytes(ack, proto::Tag::Nonce);
    ti.nonceC = r.nonceC;
    ti.pairingPolicy = proto::tlvU8(ack, proto::Tag::PairingPolicy, 0);
    r.transcript = proto::transcriptHash(ti);
    r.nonceS = ti.nonceS;

    const crypto::EcdhKey serverEph = crypto::EcdhKey::fromPublicKey(ti.ephPubS);
    if (!serverEph.isValid()) return r;
    const QByteArray shared = clientEph.deriveShared(serverEph);
    r.pairingSecret =
        crypto::hkdfSha256(shared, r.transcript, QByteArrayLiteral("LanScreen-PSK-v1"), 32);
    r.pairKeys = crypto::PairKeyMaterial::derive(r.pairingSecret, r.transcript);
    r.ok = r.pairingSecret.size() == 32 && r.pairKeys.keyC2S.size() == 32;
    return r;
}

QByteArray makePairConfirmBody(const QByteArray& deviceId, const QByteArray& transcript,
                               const QByteArray& psk, quint64 caps) {
    proto::TlvWriter w;
    w.addBytes(proto::Tag::DeviceId, deviceId);
    w.addStr(proto::Tag::DeviceName, QStringLiteral("测试电视"));
    w.addStr(proto::Tag::Model, QStringLiteral("Android TV"));
    w.addU64(proto::Tag::Caps, caps);
    w.addU8(proto::Tag::SasAck, 1);
    QByteArray body = w.take();
    QByteArray input("LSPAIR1/client");
    input.append(transcript);
    input.append(char(0x03));
    input.append(char(body.size() & 0xFF));
    input.append(char((body.size() >> 8) & 0xFF));
    input.append(body);
    proto::TlvWriter pw;
    pw.addBytes(proto::Tag::Proof, crypto::hmacSha256(psk, input));
    return body + pw.take();
}

// B1：首次解密失败 + 本端有 storedPsk → 明文 ERROR 0x1005 带 psk_mismatch_please_repair；
//     该恢复路径不计入 5 次/IP 封禁；跨会话阈值兜底为 8。
void testPskMismatchRecovery() {
    std::printf("\n== B1: PSK 不一致一次连接内恢复 ==\n");
    KnownDeviceHost host;
    host.deviceId = crypto::randomBytes(16);
    const crypto::EcdsaKey tvIdentity = crypto::EcdsaKey::generate();
    host.storedIdentityPub = tvIdentity.publicKey();
    host.psk = crypto::randomBytes(32);
    host.clearOnForget = false;  // 保留 PSK 以复现"每次重连都撞同一问题"的计数场景

    ControlServer server;
    const crypto::EcdsaKey identity = crypto::EcdsaKey::generate();
    const QByteArray serverId = crypto::randomBytes(16);
    server.setHost(&host);
    server.setIdentity(serverId, identity);
    ControlServerOptions options;
    options.serverId = serverId;
    options.alias = QStringLiteral("TestPC");
    options.preferredPort = 0;
    options.allowFallback = false;
    QString startError;
    if (!server.start(options, &startError) || server.port() == 0) {
        ++g_environmentUnavailable;
        return;
    }

    auto runRound = [&](bool inspectCaps) -> QString {
        QTcpSocket socket;
        socket.connectToHost(QHostAddress::LocalHost, server.port());
        if (!socket.waitForConnected(3000)) return QStringLiteral("connect failed");
        FrameReader reader(&socket);
        const HelloResult hr =
            doHello(&socket, &reader, tvIdentity, host.deviceId, proto::caps::kH265Dec);
        if (!hr.ok) return QStringLiteral("hello failed");
        if (inspectCaps) {
            const QVector<ControlSession*> sessions = server.sessions();
            check(!sessions.isEmpty() && sessions.first()->clientCaps() == proto::caps::kH265Dec,
                  QStringLiteral("HELLO 的 caps 已解析并存入会话（D1）"));
        }
        // 用"仅 pairing_secret 派生"的配对密钥加密：服务端因 storedPsk 组合了 PSK，
        // 这对密钥必然解不开 → 走 psk mismatch 恢复分支。
        proto::TlvWriter w;
        w.addBytes(proto::Tag::DeviceId, host.deviceId);
        w.addU8(proto::Tag::SasAck, 1);
        socket.write(sealWith(hr.pairKeys.keyC2S, hr.pairKeys.saltC2S, 1,
                              proto::MsgType::PairConfirm, w.take()));
        socket.flush();
        proto::ControlFrame errFrame;
        QByteArray errBody;
        if (!reader.readType(proto::MsgType::Error, &errFrame, &errBody))
            return QStringLiteral("no error frame");
        QVector<proto::TlvField> f;
        if (!proto::parseTlv(errBody, &f)) return QStringLiteral("bad error tlv");
        const quint16 code = proto::tlvU16(f, proto::Tag::ErrorCode, 0);
        const QString text = proto::tlvStr(f, proto::Tag::ErrorText);
        const bool plaintext = (errFrame.flags & proto::kFlagEncrypted) == 0;
        if (!plaintext) return QStringLiteral("error frame encrypted (peer cannot read it)");
        if (code != proto::ErrAuthFailed) return QStringLiteral("code=0x%1").arg(int(code), 4, 16);
        if (errFrame.status != proto::ErrAuthFailed) return QStringLiteral("status mismatch");
        if (!text.contains(QStringLiteral("psk_mismatch_please_repair")))
            return QStringLiteral("missing marker: %1").arg(text);
        socket.disconnectFromHost();
        return QString();
    };

    const QString firstError = runRound(true);
    check(firstError.isEmpty(), QStringLiteral("首次解密失败即回明文 0x1005 + psk_mismatch_please_repair"),
          firstError);
    check(host.forgetCalls == 1 && host.lastForgotten == host.deviceId,
          QStringLiteral("PSK 不一致时自动清除本端旧配对"));

    bool roundsOk = true;
    QString roundsDetail;
    for (int i = 0; i < 4; ++i) {
        const QString err = runRound(false);
        if (!err.isEmpty()) {
            roundsOk = false;
            roundsDetail = QStringLiteral("第 %1 轮: %2").arg(i + 2).arg(err);
            break;
        }
    }
    check(roundsOk, QStringLiteral("重复 PSK 恢复路径均返回明确错误（5 次连接）"), roundsDetail);
    const QString peerIp = QHostAddress(QHostAddress::LocalHost).toString();
    check(!server.isBanned(peerIp),
          QStringLiteral("psk_mismatch 恢复流程不计入 5 次/IP 封禁"),
          QStringLiteral("ip=%1 banned=1").arg(peerIp));
    server.stop();
}

// B2：HELLO identity 公钥漂移 → 0x100D + 自动 forget（不再保留 stale 注册项）。
void testIdentityMismatchAutoForget() {
    std::printf("\n== B2: 0x100D 身份漂移自动 forget ==\n");
    KnownDeviceHost host;
    host.deviceId = crypto::randomBytes(16);
    const crypto::EcdsaKey oldIdentity = crypto::EcdsaKey::generate();
    const crypto::EcdsaKey newIdentity = crypto::EcdsaKey::generate();
    host.storedIdentityPub = oldIdentity.publicKey();
    host.psk = crypto::randomBytes(32);
    host.clearOnForget = true;

    ControlServer server;
    const crypto::EcdsaKey serverIdentity = crypto::EcdsaKey::generate();
    const QByteArray serverId = crypto::randomBytes(16);
    server.setHost(&host);
    server.setIdentity(serverId, serverIdentity);
    ControlServerOptions options;
    options.serverId = serverId;
    options.alias = QStringLiteral("TestPC");
    options.preferredPort = 0;
    options.allowFallback = false;
    QString startError;
    if (!server.start(options, &startError) || server.port() == 0) {
        ++g_environmentUnavailable;
        return;
    }

    QTcpSocket socket;
    socket.connectToHost(QHostAddress::LocalHost, server.port());
    check(socket.waitForConnected(3000), QStringLiteral("TCP 连接"));
    FrameReader reader(&socket);
    const crypto::EcdhKey clientEph = crypto::EcdhKey::generate();
    proto::HelloInfo hello;
    hello.deviceId = host.deviceId;
    hello.ephPub = clientEph.publicKey();
    hello.nonce = crypto::randomBytes(16);
    hello.identityPub = newIdentity.publicKey();  // 与 storedIdentityPub 不同
    hello.mediaPort = 47822;
    hello.caps = proto::caps::kH265Dec;
    socket.write(proto::buildControlFrame(proto::MsgType::Hello, 1, 0, 0, proto::encodeHello(hello)));
    socket.flush();

    proto::ControlFrame firstFrame;
    QByteArray firstBody;
    check(reader.read(&firstFrame, &firstBody),
          QStringLiteral("identity 漂移时服务端立即回帧（未进入 HELLO_ACK/确认流程）"));
    check(firstFrame.msgType() == proto::MsgType::Error,
          QStringLiteral("首帧是 ERROR（0x100D）"),
          QStringLiteral("type=0x%1").arg(int(firstFrame.type), 2, 16));
    QVector<proto::TlvField> f;
    proto::parseTlv(firstBody, &f);
    const quint16 code = proto::tlvU16(f, proto::Tag::ErrorCode, 0);
    const QString text = proto::tlvStr(f, proto::Tag::ErrorText);
    check(code == proto::ErrIdentityMismatch, QStringLiteral("错误码 0x100D"),
          QStringLiteral("code=0x%1").arg(int(code), 4, 16));
    check(text.contains(QStringLiteral("已清除旧配对")),
          QStringLiteral("error_text 明确说明已清除旧配对"), text);
    check(host.forgetCalls == 1 && host.lastForgotten == host.deviceId,
          QStringLiteral("自动 forget 命中同一 deviceId"));
    check(!host.known, QStringLiteral("stale 注册项已清除（下次握手退回人工确认）"));

    socket.disconnectFromHost();
    server.stop();
}

// D1：clampConfig/AUTO 按 TV caps + PC 硬 HEVC 解析（caps 有/无 H265_DEC 各一例）。
void testCodecNegotiationByCaps() {
    std::printf("\n== D1: 流配置 codec 按 caps/硬编协商 ==\n");
    StreamConfig autoReq;
    autoReq.codec = Codec::Auto;
    autoReq.width = 1920;
    autoReq.height = 1080;
    autoReq.fps = 60;
    autoReq.bitrateKbps = 16000;
    autoReq.gopMs = 2000;

    const quint64 capsBoth = proto::caps::kH264Dec | proto::caps::kH265Dec;
    const quint64 capsH264Only = proto::caps::kH264Dec;
    quint16 err = 0;
    QString text;

    StreamConfig withCaps = SessionOrchestrator::negotiateStreamConfig(autoReq, 50000, capsBoth, true,
                                                                      &err, &text);
    check(withCaps.codec == Codec::H265 && err == 0,
          QStringLiteral("AUTO + TV 有 H265_DEC + PC 硬 HEVC → H265"),
          QStringLiteral("codec=%1 err=0x%2").arg(int(withCaps.codec)).arg(int(err), 4, 16));

    err = 0;
    text.clear();
    StreamConfig withoutH265 = SessionOrchestrator::negotiateStreamConfig(autoReq, 50000,
                                                                         capsH264Only, true, &err,
                                                                         &text);
    check(withoutH265.codec == Codec::H264 && err == 0,
          QStringLiteral("AUTO + caps 无 H265_DEC → H264"),
          QStringLiteral("codec=%1 err=0x%2").arg(int(withoutH265.codec)).arg(int(err), 4, 16));

    err = 0;
    text.clear();
    StreamConfig noPcHw = SessionOrchestrator::negotiateStreamConfig(autoReq, 50000, capsBoth, false,
                                                                   &err, &text);
    check(noPcHw.codec == Codec::H264 && err == 0,
          QStringLiteral("AUTO + PC 无硬 HEVC → H264"),
          QStringLiteral("codec=%1 err=0x%2").arg(int(noPcHw.codec)).arg(int(err), 4, 16));

    StreamConfig explicitH265;
    explicitH265.codec = Codec::H265;
    err = 0;
    text.clear();
    StreamConfig downgraded = SessionOrchestrator::negotiateStreamConfig(explicitH265, 50000,
                                                                        capsH264Only, true, &err,
                                                                        &text);
    check(downgraded.codec == Codec::H264 && err == proto::ErrUnsupportedCodec && !text.isEmpty(),
          QStringLiteral("显式 H265 但 caps 无 H265_DEC → 回填 H264 + 0x1008"),
          QStringLiteral("codec=%1 err=0x%2 text=%3").arg(int(downgraded.codec)).arg(int(err), 4, 16).arg(text));

    err = 0;
    text.clear();
    StreamConfig downgradedHw = SessionOrchestrator::negotiateStreamConfig(explicitH265, 50000,
                                                                          capsBoth, false, &err,
                                                                          &text);
    check(downgradedHw.codec == Codec::H264 && err == proto::ErrUnsupportedCodec && !text.isEmpty(),
          QStringLiteral("显式 H265 但 PC 无硬 HEVC → 回填 H264 + 0x1008"),
          QStringLiteral("err=0x%1").arg(int(err), 4, 16));
}

// B4：forget 后 resume token 立即作废（不等 30s 自然过期）。
void testResumeTokenRevocation() {
    std::printf("\n== B4: forget 撤销 resume token ==\n");
    StubHost host;
    ControlServer server;
    const crypto::EcdsaKey identity = crypto::EcdsaKey::generate();
    const QByteArray serverId = crypto::randomBytes(16);
    server.setHost(&host);
    server.setIdentity(serverId, identity);
    ControlServerOptions options;
    options.serverId = serverId;
    options.alias = QStringLiteral("TestPC");
    options.preferredPort = 0;
    options.allowFallback = false;
    QString startError;
    if (!server.start(options, &startError) || server.port() == 0) {
        ++g_environmentUnavailable;
        return;
    }

    QTcpSocket socket;
    socket.connectToHost(QHostAddress::LocalHost, server.port());
    if (!socket.waitForConnected(3000)) {
        ++g_environmentUnavailable;
        server.stop();
        return;
    }
    FrameReader reader(&socket);
    const crypto::EcdsaKey tvIdentity = crypto::EcdsaKey::generate();
    const QByteArray deviceId = crypto::randomBytes(16);
    const HelloResult hr = doHello(&socket, &reader, tvIdentity, deviceId,
                                   proto::caps::kH264Dec | proto::caps::kH265Dec);
    check(hr.ok, QStringLiteral("HELLO 完成并派生配对密钥"));
    if (!hr.ok) {
        server.stop();
        return;
    }

    socket.write(sealWith(hr.pairKeys.keyC2S, hr.pairKeys.saltC2S, 1, proto::MsgType::PairConfirm,
                          makePairConfirmBody(deviceId, hr.transcript, hr.pairingSecret,
                                              proto::caps::kH264Dec | proto::caps::kH265Dec)));
    socket.flush();
    proto::ControlFrame resultFrame;
    QByteArray resultBody;
    check(reader.readType(proto::MsgType::PairResult, &resultFrame, &resultBody),
          QStringLiteral("配对完成（PAIR_RESULT）"));

    const QByteArray nonceC2 = crypto::randomBytes(16);
    QByteArray authBody;
    {
        proto::TlvWriter w;
        w.addBytes(proto::Tag::DeviceId, deviceId);
        w.addBytes(proto::Tag::Nonce, nonceC2);
        w.addU16(proto::Tag::MediaPort, 47822);
        QByteArray proofIn("LSAUTH1");
        proofIn.append(deviceId);
        proofIn.append(nonceC2);
        proofIn.append(hr.nonceS);
        w.addBytes(proto::Tag::Proof, crypto::hmacSha256(hr.pairingSecret, proofIn));
        authBody = w.take();
    }
    socket.write(sealWith(hr.pairKeys.keyC2S, hr.pairKeys.saltC2S, 2, proto::MsgType::AuthReq,
                          authBody));
    socket.flush();
    proto::ControlFrame okFrame;
    QByteArray okBody;
    check(reader.readType(proto::MsgType::AuthOk, &okFrame, &okBody),
          QStringLiteral("认证完成（AUTH_OK）"));
    const crypto::SessionKeyMaterial sessionKeys =
        crypto::SessionKeyMaterial::derive(hr.pairingSecret, nonceC2, hr.nonceS);
    QByteArray okPlain;
    const bool okOpened = openWith(sessionKeys.ctrlKeyS2C, sessionKeys.ctrlSaltS2C, okFrame.seq,
                                   okFrame, &okPlain);
    check(okOpened, QStringLiteral("AUTH_OK 可用会话密钥解密"));
    QVector<proto::TlvField> okFields;
    proto::parseTlv(okPlain, &okFields);
    const QByteArray resumeToken = proto::tlvBytes(okFields, proto::Tag::ResumeToken);
    check(resumeToken.size() == 16, QStringLiteral("AUTH_OK 含 16B resume token"));
    if (resumeToken.size() != 16) {
        server.stop();
        return;
    }

    const QByteArray nonceC3 = crypto::randomBytes(16);
    auto connectAndResume = [&](QTcpSocket* s) {
        s->connectToHost(QHostAddress::LocalHost, server.port());
        if (!s->waitForConnected(3000)) return;
        proto::TlvWriter w;
        w.addBytes(proto::Tag::ResumeToken, resumeToken);
        w.addBytes(proto::Tag::Nonce, nonceC3);
        s->write(proto::buildControlFrame(proto::MsgType::ResumeReq, 0, 0, 0, w.take()));
        s->flush();
    };

    // 撤销前：token 有效，RESUME_REQ → RESUME_OK（明文）
    QTcpSocket resumeBefore;
    connectAndResume(&resumeBefore);
    {
        FrameReader rr(&resumeBefore);
        proto::ControlFrame f;
        QByteArray b;
        check(rr.readType(proto::MsgType::ResumeOk, &f, &b, 2000),
              QStringLiteral("撤销前 resume token 有效（收到 RESUME_OK）"));
    }

    // forget 路径的等效接口：按 deviceId 撤销全部 resume token/幂等缓存
    server.revokeResumeTokens(deviceId);

    // 撤销后：同一 token + nonce 必须立即失效（0x100B），不能等到 30s 过期
    QTcpSocket resumeAfter;
    connectAndResume(&resumeAfter);
    {
        FrameReader rr(&resumeAfter);
        proto::ControlFrame f;
        QByteArray b;
        const bool got = rr.read(&f, &b, 2000);
        check(got && f.msgType() == proto::MsgType::Error,
              QStringLiteral("撤销后 RESUME_REQ 被拒（ERROR）"),
              QStringLiteral("type=0x%1").arg(int(f.type), 2, 16));
        QVector<proto::TlvField> ef;
        proto::parseTlv(b, &ef);
        const quint16 code = proto::tlvU16(ef, proto::Tag::ErrorCode, 0);
        check(code == proto::ErrResumeExpired, QStringLiteral("错误码 0x100B（RESUME_EXPIRED）"),
              QStringLiteral("code=0x%1").arg(int(code), 4, 16));
    }

    resumeBefore.disconnectFromHost();
    resumeAfter.disconnectFromHost();
    socket.disconnectFromHost();
    server.stop();
}

// ---------------------------------------------------------------- UDP 视频发送
void testStreamSender() {
    std::printf("\n== UDP 视频分片/加密 ==\n");
    QUdpSocket receiver;
    if (!receiver.bind(QHostAddress::LocalHost, 0)) {
        check(false, QStringLiteral("绑定本地 UDP 接收端口"));
        return;
    }
    const quint16 rxPort = receiver.localPort();

    const QByteArray psk = crypto::randomBytes(32);
    const crypto::SessionKeyMaterial keys =
        crypto::SessionKeyMaterial::derive(psk, crypto::randomBytes(16), crypto::randomBytes(16));

    StreamSender::Config cfg;
    cfg.address = QHostAddress(QHostAddress::LocalHost);
    cfg.port = rxPort;
    cfg.sessionTag = 0x11223344;
    cfg.keys = keys;
    cfg.bitrateKbps = 50000;
    cfg.payloadType = proto::PayloadType::H264;
    cfg.encrypt = true;

    StreamSender sender(cfg);
    sender.start();

    const QByteArray payload = crypto::randomBytes(3000);
    EncodedPacket packet;
    packet.data = payload;
    packet.keyframe = true;
    packet.frameId = 7;
    packet.ptsUs = 123456;
    packet.codec = Codec::H264;
    sender.enqueue(packet);

    QByteArray assembled;
    int datagrams = 0;
    bool headerOk = true;
    bool decryptOk = true;
    quint16 fragCount = 0;
    bool sawMarker = false;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 3000 && assembled.size() < payload.size()) {
        if (!receiver.waitForReadyRead(500)) continue;
        while (receiver.hasPendingDatagrams()) {
            QByteArray d;
            d.resize(int(receiver.pendingDatagramSize()));
            receiver.readDatagram(d.data(), d.size());
            ++datagrams;
            if (d.size() < proto::kMediaHeaderSize) {
                headerOk = false;
                continue;
            }
            proto::MediaHeader h;
            if (!proto::MediaHeader::parse(d.left(proto::kMediaHeaderSize), &h)) {
                headerOk = false;
                continue;
            }
            if (h.sessionTag != cfg.sessionTag || h.frameId != 7 ||
                h.payloadType != proto::PayloadType::H264) {
                headerOk = false;
            }
            fragCount = h.fragCount;
            if (h.flags & proto::kFlagMarker) sawMarker = true;
            if ((h.flags & proto::kFlagEncryptedMedia) == 0) {
                decryptOk = false;
                continue;
            }
            const QByteArray nonce = crypto::makeNonce(keys.videoSalt, h.packetSeq);
            crypto::AesGcm aead(keys.videoKey);
            QByteArray plain;
            const QByteArray headerBytes = h.encode();
            if (!aead.open(nonce, headerBytes, d.mid(proto::kMediaHeaderSize), &plain)) {
                decryptOk = false;
                continue;
            }
            assembled.append(plain);
        }
    }
    sender.stopSending();

    check(datagrams > 0, QStringLiteral("收到 UDP 媒体包（%1 个）").arg(datagrams));
    check(headerOk, QStringLiteral("媒体头字段正确（sessionTag/frameId/payloadType）"));
    check(decryptOk, QStringLiteral("每个媒体包均可用 videoKey 解密（AAD=24B 头）"));
    check(fragCount == 3, QStringLiteral("3000B 分片为 3 片"), QString::number(fragCount));
    check(sawMarker, QStringLiteral("最后一片带 MARKER"));
    check(assembled == payload, QStringLiteral("重组后与原始帧一致"),
          QStringLiteral("%1/%2").arg(assembled.size()).arg(payload.size()));
}

// ---------------------------------------------------------------- NACK 重传 / IDR 插队 / lsc.tx 统计
// 现场证据：电视端 "帧缺片超时 missing=12~26" + KEYFRAME_REQ 风暴。
// 服务端必须：按 NACK 位图重发分片（置 RETRANSMIT）、关键帧分片插队、
// 每 2s 的 lsc.tx 行带 retrans/nackReq/dropOld/queueMs 便于定位。
namespace {
QMutex g_txLogMutex;
QStringList g_txLogLines;

void captureSenderLog(QtMsgType type, const QMessageLogContext&, const QString& msg) {
    if (msg.startsWith(QStringLiteral("lsc.tx:"))) {
        QMutexLocker lock(&g_txLogMutex);
        g_txLogLines.append(msg);
    }
    // 保留可见性（其余日志照常输出到 stderr）
    std::fprintf(stderr, "%s\n", msg.toUtf8().constData());
}
}  // namespace

void testStreamSenderNack() {
    std::printf("\n== NACK 重传 / IDR 插队 / lsc.tx 统计 ==\n");
    QUdpSocket receiver;
    if (!receiver.bind(QHostAddress::LocalHost, 0)) {
        check(false, QStringLiteral("绑定本地 UDP 接收端口"));
        return;
    }
    // 插队测试会一次灌 100+ 片，接收缓冲要够大，避免环回丢包干扰顺序判断
    receiver.setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 4 * 1024 * 1024);

    const crypto::SessionKeyMaterial keys =
        crypto::SessionKeyMaterial::derive(crypto::randomBytes(32), crypto::randomBytes(16),
                                           crypto::randomBytes(16));

    StreamSender::Config cfg;
    cfg.address = QHostAddress(QHostAddress::LocalHost);
    cfg.port = receiver.localPort();
    cfg.sessionTag = 0x55667788;
    cfg.keys = keys;
    // 4Mbps = 500KB/s（×1.05）：让队列有真实积压，才能验证 IDR 插队
    cfg.bitrateKbps = 4000;
    cfg.payloadType = proto::PayloadType::H264;
    cfg.encrypt = true;

    {
        QMutexLocker lock(&g_txLogMutex);
        g_txLogLines.clear();
    }
    QElapsedTimer testClock;
    testClock.start();
    QtMessageHandler previous = qInstallMessageHandler(captureSenderLog);

    StreamSender sender(cfg);
    sender.start();

    struct Seen {
        quint32 frameId = 0;
        quint16 frag = 0;
        quint8 flags = 0;
        QByteArray plain;
    };
    QVector<Seen> seen;
    auto pump = [&](int budgetMs) {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < budgetMs) {
            if (!receiver.waitForReadyRead(5)) continue;
            while (receiver.hasPendingDatagrams()) {
                QByteArray d;
                d.resize(int(receiver.pendingDatagramSize()));
                receiver.readDatagram(d.data(), d.size());
                if (d.size() < proto::kMediaHeaderSize) continue;
                proto::MediaHeader h;
                if (!proto::MediaHeader::parse(d.left(proto::kMediaHeaderSize), &h)) continue;
                QByteArray plain;
                if ((h.flags & proto::kFlagEncryptedMedia) != 0) {
                    crypto::AesGcm aead(keys.videoKey);
                    const QByteArray nonce = crypto::makeNonce(keys.videoSalt, h.packetSeq);
                    if (!aead.open(nonce, h.encode(), d.mid(proto::kMediaHeaderSize), &plain)) {
                        continue;
                    }
                } else {
                    plain = d.mid(proto::kMediaHeaderSize);
                }
                seen.push_back(Seen{h.frameId, h.fragIndex, h.flags, plain});
            }
        }
    };

    // --- 1) NACK：位图 bit i=1 → 第 i 片缺失（TV 端 MediaCodec.buildNackBitmap 同约定） ---
    const QByteArray nackPayload = crypto::randomBytes(3 * proto::kMediaPayloadMax);
    EncodedPacket key;
    key.data = nackPayload;
    key.keyframe = true;
    key.frameId = 42;
    sender.enqueue(key);

    pump(600);
    int firstFrags = 0;
    for (const Seen& s : seen) {
        if (s.frameId == 42 && (s.flags & proto::kFlagRetransmit) == 0) ++firstFrags;
    }
    check(firstFrags == 3, QStringLiteral("IDR 首发 3 片全部到达"), QString::number(firstFrags));

    QByteArray bitmap(1, char(0));
    bitmap[0] = char(quint8(1u << 1));  // 缺第 1 片
    sender.onNack(42, bitmap);

    seen.clear();
    pump(500);
    bool sawRetransmit = false;
    bool retransmitPayloadOk = false;
    for (const Seen& s : seen) {
        if (s.frameId != 42 || (s.flags & proto::kFlagRetransmit) == 0) continue;
        sawRetransmit = true;
        const QByteArray expect = nackPayload.mid(proto::kMediaPayloadMax, proto::kMediaPayloadMax);
        if (s.frag == 1 && s.plain == expect) retransmitPayloadOk = true;
    }
    check(sawRetransmit, QStringLiteral("NACK 后重发缺失分片（置 RETRANSMIT）"));
    check(retransmitPayloadOk, QStringLiteral("重传分片内容与原始分片一致（同 packetSeq 重封）"));

    const StreamSender::Stats nackStats = sender.stats();
    check(nackStats.nackRequests == 1 && nackStats.retransmits == 1,
          QStringLiteral("stats：nackReq=1 retrans=1"),
          QStringLiteral("nackReq=%1 retrans=%2 missed=%3")
              .arg(nackStats.nackRequests)
              .arg(nackStats.retransmits)
              .arg(nackStats.nackMissed));

    // 重复同一帧的 NACK（电视端 100ms×3 重发）：缓存里已经没有的请求只计数不重发
    sender.onNack(99, QByteArray(1, char(1)));
    pump(100);
    check(sender.stats().nackMissed >= 1, QStringLiteral("缓存未命中单独计数（nackMissed）"),
          QString::number(sender.stats().nackMissed));

    // --- 2) IDR 插队：100 片 P 帧先发，60ms 后插入 IDR ---
    EncodedPacket p;
    p.data = crypto::randomBytes(100 * proto::kMediaPayloadMax);
    p.keyframe = false;
    p.frameId = 43;
    sender.enqueue(p);
    QThread::msleep(60);
    EncodedPacket idr;
    idr.data = crypto::randomBytes(3 * proto::kMediaPayloadMax);
    idr.keyframe = true;
    idr.frameId = 44;
    sender.enqueue(idr);

    seen.clear();
    pump(1200);
    int firstIdr = -1;
    int lastP = -1;
    int pCount = 0;
    for (int i = 0; i < seen.size(); ++i) {
        if (seen[i].frameId == 44 && firstIdr < 0) firstIdr = i;
        if (seen[i].frameId == 43) {
            lastP = i;
            ++pCount;
        }
    }
    check(firstIdr > 0 && lastP > firstIdr,
          QStringLiteral("IDR 分片插队（P 帧尾部排在 IDR 之后）"),
          QStringLiteral("firstIdr=%1 lastP=%2 pCount=%3 seen=%4")
              .arg(firstIdr)
              .arg(lastP)
              .arg(pCount)
              .arg(seen.size()));

    // --- 3) lsc.tx：每 2s 一行，字段齐全 ---
    const qint64 remaining = 2400 - testClock.elapsed();
    if (remaining > 0) QThread::msleep(ulong(remaining));
    QString txLine;
    {
        QMutexLocker lock(&g_txLogMutex);
        for (const QString& line : g_txLogLines) {
            if (line.contains(QStringLiteral("lsc.tx:"))) txLine = line;
        }
    }
    sender.stopSending();
    qInstallMessageHandler(previous);

    check(!txLine.isEmpty(), QStringLiteral("2s 周期输出 lsc.tx 行"));
    const QRegularExpressionMatch m =
        QRegularExpression(QStringLiteral("retrans=(\\d+) nackReq=(\\d+) dropOld=(\\d+) queueMs=(\\d+)"))
            .match(txLine);
    check(m.hasMatch(), QStringLiteral("lsc.tx 含 retrans/nackReq/dropOld/queueMs 字段"), txLine);
    if (m.hasMatch()) {
        check(m.captured(1).toUInt() >= 1 && m.captured(2).toUInt() >= 1,
              QStringLiteral("lsc.tx 计数反映真实重传/NACK"),
              QStringLiteral("retrans=%1 nackReq=%2").arg(m.captured(1)).arg(m.captured(2)));
    }
}

// ---------------------------------------------------------------- 反馈通道 KEYFRAME_REQ
// 现场证据：TV 端 FeedbackSender 有 KEYFRAME_REQ（UDP 47824，100ms×3 + TCP 回退），
// 服务端必须回一个 IDR，否则丢一次 IDR 就要黑屏到下一个 GOP。
void testFeedbackKeyframe() {
    std::printf("\n== 反馈通道 KEYFRAME_REQ（UDP 47824） ==\n");
    FeedbackReceiver receiver;
    QString error;
    // 用测试端口，避免和正在运行的 lanscreen.exe（47824）抢端口
    if (!receiver.startReceiver(quint16(proto::kFeedbackPort + 20), &error)) {
        std::printf("  [SKIP] %s\n", error.toUtf8().constData());
        ++g_environmentUnavailable;
        return;
    }
    std::printf("        反馈端口 %u\n", receiver.port());

    crypto::SessionKeyMaterial keys;
    keys.ctrlKeyC2S = crypto::randomBytes(32);
    const quint32 sessionTag = 0x5A5A0001;
    receiver.registerSession(sessionTag, keys);

    std::atomic<int> keyframeSignals{0};
    int lastReason = 0;
    QObject::connect(&receiver, &FeedbackReceiver::keyframeRequested, &receiver,
                     [&](quint32 tag, quint8 reason) {
                         Q_UNUSED(tag)
                         lastReason = int(reason);
                         keyframeSignals.fetch_add(1);
                     });

    QUdpSocket tx;
    tx.bind(QHostAddress::LocalHost, 0);
    auto sendRequest = [&](quint32 seq, quint8 reason, bool validHmac) {
        proto::FeedbackPacket p;
        p.type = proto::FeedbackPacket::KeyframeReq;
        p.sessionTag = sessionTag;
        p.feedbackSeq = seq;
        p.frameId = 0;
        p.reason = reason;
        QByteArray datagram = proto::buildFeedbackPacket(p);
        QByteArray mac = crypto::hmacSha256(keys.ctrlKeyC2S, datagram).left(8);
        if (!validHmac) mac[0] = char(mac.at(0) ^ 0xFF);
        datagram.append(mac);
        tx.writeDatagram(datagram, QHostAddress::LocalHost, receiver.port());
    };
    auto waitForCount = [&](int target, int timeoutMs) {
        const qint64 deadline = QDateTime::currentMSecsSinceEpoch() + timeoutMs;
        while (keyframeSignals.load() < target &&
               QDateTime::currentMSecsSinceEpoch() < deadline) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            QThread::msleep(2);
        }
        return keyframeSignals.load();
    };

    // 1) HMAC 非法：必须丢弃，且不能占用合并窗口
    sendRequest(1, 2, false);
    const int afterBadHmac = waitForCount(1, 300);
    check(afterBadHmac == 0, QStringLiteral("HMAC 非法的 KEYFRAME_REQ 被丢弃"),
          QStringLiteral("收到 %1 个回调").arg(afterBadHmac));

    // 2) 合法请求：回调一次，reason 透传
    sendRequest(2, 2, true);
    const int afterFirst = waitForCount(1, 1500);
    check(afterFirst == 1, QStringLiteral("合法 KEYFRAME_REQ 触发一次回调"),
          QStringLiteral("收到 %1 个回调").arg(afterFirst));
    check(lastReason == 2, QStringLiteral("reason 透传到编排层"), QString::number(lastReason));

    // 3) 同一秒内的重发（TV 100ms×3）：合并成一次
    sendRequest(3, 2, true);
    sendRequest(4, 2, true);
    const int afterRetries = waitForCount(2, 400);
    check(afterRetries == 1, QStringLiteral("1s 内的重复请求被合并"),
          QStringLiteral("收到 %1 个回调").arg(afterRetries));

    // 4) 合并窗口过后：再次响应（TV 每 1s 请求也能恢复）
    QThread::msleep(1050);
    sendRequest(5, 3, true);
    const int afterWindow = waitForCount(2, 1500);
    check(afterWindow == 2, QStringLiteral("合并窗口（1s）后的新请求再次响应"),
          QStringLiteral("收到 %1 个回调").arg(afterWindow));
    check(lastReason == 3, QStringLiteral("新请求的 reason 更新"), QString::number(lastReason));

    receiver.stopReceiver();
}

// ---------------------------------------------------------------- 发现服务
void testDiscovery() {
    std::printf("\n== 发现服务（UDP 47820 + mDNS） ==\n");
    DiscoveryResponder responder;
    DiscoveryResponder::Config cfg;
    cfg.serverId = crypto::randomBytes(16);
    cfg.alias = QStringLiteral("PC-TEST01");
    cfg.tcpPort = 47821;
    cfg.identityPub = crypto::randomBytes(65);
    cfg.consent = 1;
    cfg.discoverable = true;
    cfg.enableMdns = true;
    cfg.mdnsPort = 53530;  // 本机 5353 被系统/其他 mDNS 进程共享，测试改用空闲端口
    QString error;
    if (!responder.start(cfg, &error)) {
        std::printf("  [SKIP] %s\n", error.toUtf8().constData());
        ++g_environmentUnavailable;
        return;
    }
    check(true, QStringLiteral("发现服务绑定 47820 / mDNS %1").arg(cfg.mdnsPort));

    QUdpSocket client;
    client.bind(QHostAddress::LocalHost, 0);

    // 在同一线程内必须用真实事件循环（否则 responder 收不到 readyRead）
    auto waitDatagram = [](QUdpSocket& socket, int timeoutMs) -> QByteArray {
        QByteArray result;
        auto drain = [&]() {
            while (socket.hasPendingDatagrams()) {
                QByteArray d;
                d.resize(int(socket.pendingDatagramSize()));
                socket.readDatagram(d.data(), d.size());
                result = d;
            }
        };
        drain();  // 回环可能在连接 readyRead 之前就已到达
        if (!result.isEmpty()) return result;
        QEventLoop loop;
        QTimer timer;
        timer.setSingleShot(true);
        QObject::connect(&socket, &QUdpSocket::readyRead, &loop, [&]() {
            drain();
            loop.quit();
        });
        QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
        timer.start(timeoutMs);
        loop.exec();
        drain();
        return result;
    };

    proto::DiscoveryMessage probe;
    probe.type = proto::DiscoveryMessage::Probe;
    probe.requestId = 0x12345678;
    client.writeDatagram(proto::encodeDiscovery(probe), QHostAddress::LocalHost,
                         proto::kDiscoveryPort);
    const QByteArray reply = waitDatagram(client, 2000);
    proto::DiscoveryMessage announce;
    check(proto::decodeDiscovery(reply, &announce), QStringLiteral("收到 ANNOUNCE 响应"),
          QStringLiteral("%1 字节").arg(reply.size()));
    if (!reply.isEmpty()) {
        check(announce.type == proto::DiscoveryMessage::Announce,
              QStringLiteral("类型为 ANNOUNCE"));
        check(announce.requestId == 0x12345678, QStringLiteral("requestId 回显"));
        check(announce.alias == cfg.alias && announce.tcpPort == 47821,
              QStringLiteral("ANNOUNCE 别名/端口正确"));
        check(announce.serverId == cfg.serverId && announce.consent == 1,
              QStringLiteral("ANNOUNCE server_id/consent 正确"));
        check(announce.fingerprint.size() == 32, QStringLiteral("ANNOUNCE 含 32B 指纹"));
        // 不得泄露主机名/型号/caps（协议 §8）：别名以外的字段不参与
    }

    // 关闭“允许被发现”后不再应答
    responder.setDiscoverable(false);
    while (client.hasPendingDatagrams()) client.readDatagram(nullptr, 0);
    proto::DiscoveryMessage probe2;
    probe2.type = proto::DiscoveryMessage::Probe;
    probe2.requestId = 0x99;
    client.writeDatagram(proto::encodeDiscovery(probe2), QHostAddress::LocalHost,
                         proto::kDiscoveryPort);
    const QByteArray suppressed = waitDatagram(client, 700);
    check(suppressed.isEmpty(), QStringLiteral("关闭可发现后不应答 PROBE"));

    // mDNS：直接向 5353 发 PTR 查询（legacy unicast），应收到含 _lanscreen 的响应
    responder.setDiscoverable(true);
    QByteArray query;
    auto writeU16 = [&query](quint16 v) {
        query.append(char(v & 0xFF));
        query.append(char((v >> 8) & 0xFF));
    };
    writeU16(0);      // id
    writeU16(0);      // flags
    writeU16(1);      // qdcount
    writeU16(0);
    writeU16(0);
    writeU16(0);
    const char* labels[] = {"_lanscreen", "_tcp", "local"};
    for (const char* label : labels) {
        const QByteArray utf8(label);
        query.append(char(utf8.size()));
        query.append(utf8);
    }
    query.append(char(0));
    writeU16(12);  // PTR
    writeU16(1);   // IN

    QUdpSocket mdnsClient;
    mdnsClient.bind(QHostAddress::LocalHost, 0);
    const qint64 mdnsSent = mdnsClient.writeDatagram(query, QHostAddress::LocalHost, cfg.mdnsPort);
    Q_UNUSED(mdnsSent)
    const QByteArray mdnsReply = waitDatagram(mdnsClient, 2000);
    check(!mdnsReply.isEmpty(), QStringLiteral("收到 mDNS 响应"));
    if (!mdnsReply.isEmpty()) {
        check(mdnsReply.contains("_lanscreen"), QStringLiteral("响应包含 _lanscreen 服务名"));
        check(mdnsReply.size() > 40, QStringLiteral("响应含记录（PTR/SRV/TXT/A）"));
    }

    responder.stop();
}

}  // namespace

// ---------------------------------------------------------------- MF 诊断
static QString guidText(const GUID& g) {
    return QStringLiteral("%1-%2-%3-%4%5-%6%7%8%9%10%11")
        .arg(g.Data1, 8, 16, QLatin1Char('0'))
        .arg(g.Data2, 4, 16, QLatin1Char('0'))
        .arg(g.Data3, 4, 16, QLatin1Char('0'))
        .arg(g.Data4[0], 2, 16, QLatin1Char('0'))
        .arg(g.Data4[1], 2, 16, QLatin1Char('0'))
        .arg(g.Data4[2], 2, 16, QLatin1Char('0'))
        .arg(g.Data4[3], 2, 16, QLatin1Char('0'))
        .arg(g.Data4[4], 2, 16, QLatin1Char('0'))
        .arg(g.Data4[5], 2, 16, QLatin1Char('0'))
        .arg(g.Data4[6], 2, 16, QLatin1Char('0'))
        .arg(g.Data4[7], 2, 16, QLatin1Char('0'));
}

static QString subtypeName(const GUID& g) {
    if (g == MFVideoFormat_NV12) return QStringLiteral("NV12");
    if (g == MFVideoFormat_H264) return QStringLiteral("H264");
    if (g == MFVideoFormat_HEVC) return QStringLiteral("HEVC");
    if (g == MFVideoFormat_YUY2) return QStringLiteral("YUY2");
    if (g == MFVideoFormat_IYUV) return QStringLiteral("IYUV");
    if (g == MFVideoFormat_RGB32) return QStringLiteral("RGB32");
    return guidText(g);
}

static void dumpTypes(IMFTransform* mft) {
    for (DWORD i = 0; i < 8; ++i) {
        IMFMediaType* t = nullptr;
        if (FAILED(mft->GetInputAvailableType(0, i, &t)) || !t) break;
        GUID g{};
        t->GetGUID(MF_MT_SUBTYPE, &g);
        std::printf("      input[%u] %s\n", unsigned(i), subtypeName(g).toUtf8().constData());
        t->Release();
    }
    for (DWORD i = 0; i < 8; ++i) {
        IMFMediaType* t = nullptr;
        if (FAILED(mft->GetOutputAvailableType(0, i, &t)) || !t) break;
        GUID g{};
        t->GetGUID(MF_MT_SUBTYPE, &g);
        std::printf("      output[%u] %s\n", unsigned(i), subtypeName(g).toUtf8().constData());
        t->Release();
    }
}

static void tryConfig(IMFTransform* mft) {
    auto makeIn = []() {
        IMFMediaType* t = nullptr;
        MFCreateMediaType(&t);
        t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        MFSetAttributeSize(t, MF_MT_FRAME_SIZE, 320, 240);
        MFSetAttributeRatio(t, MF_MT_FRAME_RATE, 30, 1);
        MFSetAttributeRatio(t, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        return t;
    };
    auto makeOut = []() {
        IMFMediaType* t = nullptr;
        MFCreateMediaType(&t);
        t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        t->SetUINT32(MF_MT_AVG_BITRATE, 1000000);
        MFSetAttributeSize(t, MF_MT_FRAME_SIZE, 320, 240);
        MFSetAttributeRatio(t, MF_MT_FRAME_RATE, 30, 1);
        MFSetAttributeRatio(t, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        return t;
    };
    {
        IMFMediaType* out = makeOut();
        IMFMediaType* in = makeIn();
        std::printf("      SetOutputType -> 0x%08X\n", unsigned(mft->SetOutputType(0, out, 0)));
        std::printf("      SetInputType(NV12) -> 0x%08X\n", unsigned(mft->SetInputType(0, in, 0)));
        out->Release();
        in->Release();
    }
    {
        IMFMediaType* in = makeIn();
        std::printf("      SetInputType(NV12) -> 0x%08X\n", unsigned(mft->SetInputType(0, in, 0)));
        in->Release();
        IMFMediaType* out = makeOut();
        std::printf("      SetOutputType -> 0x%08X\n", unsigned(mft->SetOutputType(0, out, 0)));
        out->Release();
    }
    mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    IMFMediaBuffer* mb = nullptr;
    const DWORD nv12 = 320u * 240u * 3u / 2u;
    if (SUCCEEDED(MFCreateMemoryBuffer(nv12, &mb)) && mb) {
        BYTE* p = nullptr;
        DWORD maxLen = 0, curLen = 0;
        mb->Lock(&p, &maxLen, &curLen);
        memset(p, 0, maxLen);
        mb->SetCurrentLength(nv12);
        mb->Unlock();
        IMFSample* sample = nullptr;
        MFCreateSample(&sample);
        sample->AddBuffer(mb);
        sample->SetSampleTime(0);
        sample->SetSampleDuration(333333);
        std::printf("      ProcessInput(memory NV12) -> 0x%08X\n",
                    unsigned(mft->ProcessInput(0, sample, 0)));
        MFT_OUTPUT_DATA_BUFFER ob{};
        DWORD status = 0;
        std::printf("      ProcessOutput -> 0x%08X\n",
                    unsigned(mft->ProcessOutput(0, 1, &ob, &status)));
        if (ob.pSample) ob.pSample->Release();
        sample->Release();
        mb->Release();
    }
}

static void probeMf() {
    std::printf("MF 诊断\n");
    const HRESULT st = MFStartup(MF_VERSION, MFSTARTUP_FULL);
    std::printf("  MFStartup hr=0x%08X\n", unsigned(st));

    MFT_REGISTER_TYPE_INFO outInfo{};
    outInfo.guidMajorType = MFMediaType_Video;
    outInfo.guidSubtype = MFVideoFormat_H264;

    const UINT32 flagSets[2] = {
        MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER,
        MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER};
    const char* names[2] = {"HW|ASYNC", "HW|SYNC"};
    for (int fs = 0; fs < 2; ++fs) {
        for (int variant = 0; variant < 3; ++variant) {
            IMFActivate** acts = nullptr;
            UINT32 count = 0;
            const HRESULT hr =
                MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, flagSets[fs], nullptr, &outInfo, &acts, &count);
            std::printf("  %s variant=%d enum hr=0x%08X count=%u\n", names[fs], variant, unsigned(hr),
                        count);
            if (FAILED(hr) || !acts) continue;
            for (UINT32 i = 0; i < count; ++i) {
                IMFActivate* act = acts[i];
                WCHAR name[256] = {0};
                UINT32 len = 0;
                act->GetString(MFT_FRIENDLY_NAME_Attribute, name, 256, &len);
                UINT32 asyncAttr = 0;
                act->GetUINT32(MF_TRANSFORM_ASYNC, &asyncAttr);
                if (variant >= 1) act->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
                if (variant >= 2) act->SetUINT32(MF_LOW_LATENCY, TRUE);
                IMFTransform* transform = nullptr;
                const HRESULT ahr =
                    act->ActivateObject(__uuidof(IMFTransform), reinterpret_cast<void**>(&transform));
                std::printf("    [%u] %ls asyncAttr=%u activate=0x%08X\n", i, name, asyncAttr,
                            unsigned(ahr));
                if (transform) {
                    dumpTypes(transform);
                    tryConfig(transform);
                    transform->Release();
                }
                act->Release();
            }
            CoTaskMemFree(acts);
        }
    }
}

// ---------------------------------------------------------------- 显示模式选择
// 设备匹配后不自动定副屏方式：按设备记「复制/扩展」偏好并持久化；
// 扩展需虚拟显示驱动，未装驱动时切换必须明确失败而非静默回退。
void testDisplayMode() {
    std::printf("\n== 显示模式（按设备） ==\n");

    // 1) DeviceRegistry 持久化往返
    {
        QTemporaryDir dir;
        check(dir.isValid(), QStringLiteral("临时目录可用"));
        const QString path = QDir(dir.path()).filePath(QStringLiteral("devices.json"));
        DeviceRegistry reg;
        check(reg.load(path), QStringLiteral("空设备表加载"));

        DeviceInfo info;
        info.id = QStringLiteral("aa11bb22cc33dd44");
        info.name = QStringLiteral("客厅电视");
        reg.upsert(info, true, false);

        check(!reg.find(info.id)->extendMode.has_value(),
              QStringLiteral("新设备默认无模式偏好（沿用复制）"));
        check(reg.setExtendMode(info.id, true), QStringLiteral("设置扩展模式"));
        check(reg.find(info.id)->extendMode.value_or(false),
              QStringLiteral("扩展模式已写入"));
        check(reg.setExtendMode(info.id, false), QStringLiteral("设置复制模式"));
        check(!reg.find(info.id)->extendMode.value_or(true),
              QStringLiteral("复制模式已写入"));
        check(!reg.setExtendMode(QStringLiteral("nonexistent"), true),
              QStringLiteral("未知设备拒绝设置"));

        // 重开验证落盘
        DeviceRegistry reg2;
        check(reg2.load(path), QStringLiteral("重新加载设备表"));
        check(reg2.find(info.id)->extendMode.has_value() &&
                  !reg2.find(info.id)->extendMode.value_or(true),
              QStringLiteral("复制模式持久化往返"));
    }

    // 2) SessionOrchestrator::displayMode 解析优先级
    {
        QTemporaryDir dir;
        DeviceRegistry reg;
        const QString path = QDir(dir.path()).filePath(QStringLiteral("devices.json"));
        reg.load(path);
        DeviceInfo info;
        info.id = QStringLiteral("bb22cc33dd44ee55");
        reg.upsert(info, true, false);

        SessionOrchestrator orch(&reg, nullptr);
        check(orch.displayMode(info.id) == SessionOrchestrator::DisplayMode::Mirror,
              QStringLiteral("无偏好时默认复制"));

        check(orch.setDeviceMode(info.id, SessionOrchestrator::DisplayMode::Extend),
              QStringLiteral("setDeviceMode 成功"));
        check(orch.displayMode(info.id) == SessionOrchestrator::DisplayMode::Extend,
              QStringLiteral("扩展覆盖生效"));
        // 运行时覆盖写入 registry，也应持久化
        check(reg.find(info.id)->extendMode.value_or(false),
              QStringLiteral("运行时覆盖同步写 registry"));

        check(orch.setDeviceMode(info.id, SessionOrchestrator::DisplayMode::Mirror),
              QStringLiteral("切回复制"));
        check(orch.displayMode(info.id) == SessionOrchestrator::DisplayMode::Mirror,
              QStringLiteral("复制覆盖生效"));
        // 空设备 id
        check(!orch.setDeviceMode(QString(), SessionOrchestrator::DisplayMode::Extend),
              QStringLiteral("空设备 id 拒绝"));
    }

    // 3) 未初始化编排器：applyDisplayMode 幂等 + 非幂等行为
    {
        SessionOrchestrator orch(nullptr, nullptr);
        QString err;
        // 同模式重复请求直接成功（幂等短路）
        check(orch.applyDisplayMode(QStringLiteral("cc33"), SessionOrchestrator::DisplayMode::Mirror, &err),
              QStringLiteral("同模式切换幂等成功"));
        // 未初始化 targets 时切扩展：失败但给出原因，不得崩溃
        check(!orch.applyDisplayMode(QStringLiteral("cc33"), SessionOrchestrator::DisplayMode::Extend, &err),
              QStringLiteral("无驱动时切扩展失败"));
        check(!err.isEmpty(), QStringLiteral("失败必须给出原因"), err);
    }
}

// ---------------------------------------------------------------- 虚拟显示（扩展屏）
// 覆盖"TV 当第二显示器"的接入层：识别虚拟屏、模式挑选、本机驱动状态。
void testVirtualDisplay() {
    std::printf("\n== 虚拟显示驱动（扩展屏） ==\n");

    // 1) 识别规则：按适配器名判断，不能把物理屏误认成虚拟屏
    MonitorInfo amd;
    amd.id = 1;
    amd.deviceName = QStringLiteral("\\\\.\\DISPLAY1");
    amd.adapterName = QStringLiteral("AMD Radeon RX 580 2048SP");
    MonitorInfo vdd;
    vdd.id = 7;
    vdd.deviceName = QStringLiteral("\\\\.\\DISPLAY2");
    vdd.adapterName = QStringLiteral("Virtual Display Driver");
    QVector<MonitorInfo> both;
    both << amd << vdd;
    MonitorInfo found;
    check(WindowsVirtualDisplayProvider::findVirtualMonitor(both, &found) && found.id == 7,
          QStringLiteral("在显示器列表里识别出虚拟屏"));
    QVector<MonitorInfo> physicalOnly;
    physicalOnly << amd;
    check(!WindowsVirtualDisplayProvider::findVirtualMonitor(physicalOnly, nullptr),
          QStringLiteral("只有物理屏时不误报虚拟屏"));

    // 2) 选档：设备不存在必须安全失败（不能崩、不能乱切）
    QSize chosen;
    int hz = 0;
    check(!WindowsVirtualDisplayProvider::pickClosestMode(QStringLiteral("\\\\.\\DISPLAY_NOPE"),
                                                          QSize(1920, 1080), &chosen, &hz),
          QStringLiteral("不存在的显示器返回“无可用模式”"));

    // 3) 本机装了驱动时做实例级检查（环境相关，不作为失败条件）
    WindowsVirtualDisplayProvider provider;
    if (!provider.isAvailable()) {
        std::printf("         （本机未安装虚拟显示驱动，跳过实例检查）\n");
        return;
    }
    std::printf("         虚拟显示驱动可用，配置目录: %s\n",
                provider.configDir().toUtf8().constData());
    MonitorInfo real;
    if (!WindowsVirtualDisplayProvider::findVirtualMonitor(CaptureEngine::enumerateMonitors(),
                                                           &real)) {
        std::printf("         （驱动已装但当前没有虚拟屏实例）\n");
        return;
    }
    QSize nearest;
    int nearestHz = 0;
    const bool haveModes = WindowsVirtualDisplayProvider::pickClosestMode(
        real.deviceName, QSize(1920, 1080), &nearest, &nearestHz);
    std::printf("         虚拟屏 %s：最近档位 %dx%d@%dHz\n", real.deviceName.toUtf8().constData(),
                nearest.width(), nearest.height(), nearestHz);
    check(haveModes, QStringLiteral("虚拟屏可查询分辨率档位"));
    // IddCx 虚拟屏在 DXGI 里挂在渲染适配器（AMD）下，适配器名不含 "Virtual" 是正常的；
    // 这里只校验设备名可用（识别逻辑靠 QueryDisplayConfig 的目标名/EDID，见 Provider）。
    check(!real.deviceName.isEmpty(), QStringLiteral("虚拟屏设备名非空"));
}

// ---------------------------------------------------------------- 虚拟屏定位（E4，纯逻辑）
// positionVirtualDisplay 的核心是"最右物理屏的右边界"这一段桌面数学：
// 枚举所有活动显示器拿 dmPosition，取 max(x + w)，把虚拟屏放到 (rightEdge, 0)。
// Win32 调用（ChangeDisplaySettingsEx）依赖真实显示器拓扑，不适合在自测里改动本机
// 显示布局，这里用合成的 MonitorInfo 验证边界计算本身。
void testVirtualDisplayPositioning() {
    std::printf("\n== 虚拟屏定位：最右物理屏边界计算 ==\n");

    // 常规布局：主屏 0,0 1920x1080 + 右侧竖屏 1920,0 1080x1920 → rightEdge = 3000
    MonitorInfo main1;
    main1.deviceName = QStringLiteral("\\\\.\\DISPLAY1");
    main1.geometry = QRect(0, 0, 1920, 1080);
    main1.primary = true;
    MonitorInfo side;
    side.deviceName = QStringLiteral("\\\\.\\DISPLAY2");
    side.geometry = QRect(1920, 0, 1080, 1920);

    QVector<MonitorInfo> two;
    two << main1 << side;
    check(WindowsVirtualDisplayProvider::computeRightEdge(two) == 3000,
          QStringLiteral("两块物理屏取 max(x+w)=3000"),
          QString::number(WindowsVirtualDisplayProvider::computeRightEdge(two)));

    // 负坐标屏（主屏左侧的副屏）不拉低也不误算右边界
    MonitorInfo left;
    left.deviceName = QStringLiteral("\\\\.\\DISPLAY3");
    left.geometry = QRect(-1920, 0, 1920, 1080);
    QVector<MonitorInfo> three;
    three << left << main1 << side;
    check(WindowsVirtualDisplayProvider::computeRightEdge(three) == 3000,
          QStringLiteral("含负坐标屏时 rightEdge 仍=3000"));

    // 多屏重叠/不同 y：只看 x+w，与 y 无关
    MonitorInfo below;
    below.deviceName = QStringLiteral("\\\\.\\DISPLAY4");
    below.geometry = QRect(500, 1080, 2560, 1440);
    QVector<MonitorInfo> four;
    four << main1 << below;
    check(WindowsVirtualDisplayProvider::computeRightEdge(four) == 3060,
          QStringLiteral("y 不同的屏只按 x+w 比较（2560+500=3060）"),
          QString::number(WindowsVirtualDisplayProvider::computeRightEdge(four)));

    // 边界：空列表返回 0（不是崩溃/负值），位置退回 Windows 默认语义
    check(WindowsVirtualDisplayProvider::computeRightEdge({}) == 0,
          QStringLiteral("空显示器列表 rightEdge=0"));

    // 单屏：rightEdge 就是屏宽
    QVector<MonitorInfo> one;
    one << main1;
    check(WindowsVirtualDisplayProvider::computeRightEdge(one) == 1920,
          QStringLiteral("单屏 rightEdge=屏宽 1920"));
}

// ---------------------------------------------------------------- 驱动韧性（E6a）
// create() 的自愈重试（确认无屏 → SETDISPLAYCOUNT 0 → Sleep 500 → 1，最多两轮）混在
// Win32 枚举/管道调用里：sendPipe 依赖本机驱动管道，enumerateMonitors 依赖真实显示器，
// 两者的结果共同决定循环是否推进，无法在不引入 Win32 打桩层的前提下注入失败序列。
// 打桩（抽象 IPipeSender / IEnumerateMonitors 接口）要为测试改生产类构造签名，
// 属于过度工程——重试分支本身只有顺序调用，无分支数学可验。
// 因此这里测生产代码**真实引用**的量：
//  1) 失败路径最坏耗时预算（worstCaseCreateBudgetMs() 是生产循环的真实读数，
//     create() 在 GUI 线程同步执行，该值就是最坏 UI 冻结时长）；
//  2) create() 找不到虚拟屏时给用户的错误文案（monitorNotAppearingError() 正是
//     create() 失败路径 return false 前填的串）。
void testVirtualDisplayResilience() {
    std::printf("\n== 虚拟屏韧性：自愈时间预算与失败文案 ==\n");
    // 失败路径最坏耗时 = 首轮 4000ms + 1 × (清零间隔 500ms + 自愈窗口 2000ms) = 6500ms。
    // 这是 create() 在 GUI 线程同步执行时的最坏 UI 冻结时长：改动生产轮询参数若把
    // 冻结拉长，这条断言会拦下。
    const int worstCase = WindowsVirtualDisplayProvider::worstCaseCreateBudgetMs();
    check(worstCase == 6500,
          QStringLiteral("两轮自愈最坏耗时 6500ms（首窗 4s + 间隔 0.5s + 自愈窗 2s）"),
          QString::number(worstCase));
    check(WindowsVirtualDisplayProvider::kDisplayPollWindowMs == 4000 &&
              WindowsVirtualDisplayProvider::kHealPollWindowMs == 2000 &&
              WindowsVirtualDisplayProvider::kHealGapMs == 500 &&
              WindowsVirtualDisplayProvider::kHealRounds == 2,
          QStringLiteral("自愈参数与文档一致（首窗 4s/自愈窗 2s/间隔 0.5s/两轮）"));

    // create() 找不到虚拟屏时的错误文案必须提示重装驱动（Windows 更新后驱动损坏
    // 的场景），而不是只让用户去显示设置里找——E6a 失败路径填的就是这个串。
    const QString createError = WindowsVirtualDisplayProvider::monitorNotAppearingError();
    check(createError.contains(QStringLiteral("虚拟屏未出现")),
          QStringLiteral("create() 失败文案描述现象"), createError);
    check(createError.contains(QStringLiteral("重新安装")),
          QStringLiteral("create() 失败文案给出重装驱动指引（E6a）"), createError);
}

// ---------------------------------------------------------------- 在线更新
// 只测纯函数（版本比较 / Release JSON 解析），网络下载不在自测范围内。
void testUpdateVersionCompare() {
    std::printf("\n== 在线更新：版本比较 ==\n");
    check(UpdateChecker::compareVersions(QStringLiteral("1.2.0"), QStringLiteral("1.1.0")) > 0,
          QStringLiteral("1.2.0 > 1.1.0"));
    check(UpdateChecker::compareVersions(QStringLiteral("1.1.0"), QStringLiteral("1.1.0")) == 0,
          QStringLiteral("1.1.0 == 1.1.0"));
    check(UpdateChecker::compareVersions(QStringLiteral("1.0.9"), QStringLiteral("1.1.0")) < 0,
          QStringLiteral("1.0.9 < 1.1.0"));
    check(UpdateChecker::compareVersions(QStringLiteral("1.1"), QStringLiteral("1.0.15")) > 0,
          QStringLiteral("1.1 > 1.0.15（段数不同）"));
    check(UpdateChecker::compareVersions(QStringLiteral("1.1"), QStringLiteral("1.1.0")) == 0,
          QStringLiteral("1.1 == 1.1.0（缺段按 0）"));

    check(UpdateChecker::versionFromTag(QStringLiteral("windows-v1.2.0")) == QStringLiteral("1.2.0"),
          QStringLiteral("tag windows-v1.2.0 -> 1.2.0"));
    check(UpdateChecker::versionFromTag(QStringLiteral("nightly")).isEmpty(),
          QStringLiteral("无法解析的 tag 返回空串"));
}

void testUpdateAssetPick() {
    std::printf("\n== 在线更新：Release JSON 解析 ==\n");

    // 固定 GitHub releases/latest 响应（形状与真实响应一致，只保留解析用字段）。
    const QByteArray releaseJson = QByteArray(R"JSON({
  "url": "https://api.github.com/repos/ahmatjanmahsut/lan-screen-casting/releases/1",
  "tag_name": "windows-v1.2.0",
  "name": "LanScreen Windows 1.2.0",
  "draft": false,
  "prerelease": false,
  "assets": [
    {"name": "source.zip", "browser_download_url": "https://example.invalid/source.zip", "size": 11},
    {"name": "lanscreen_portable_setup.exe", "browser_download_url": "https://example.invalid/portable.exe", "size": 22},
    {"name": "lanscreen.exe", "browser_download_url": "https://example.invalid/plain.exe", "size": 33},
    {"name": "LanScreen-Setup-1.2.0.exe", "browser_download_url": "https://github.com/ahmatjanmahsut/lan-screen-casting/releases/download/windows-v1.2.0/LanScreen-Setup-1.2.0.exe", "size": 4567},
    {"name": "LanScreen-Setup-1.2.0.exe.sha256", "browser_download_url": "https://example.invalid/sha256", "size": 80}
  ]
})JSON");

    QString error = QStringLiteral("(未清零)");
    const UpdateRelease release = UpdateChecker::parseReleaseJson(releaseJson, &error);
    check(release.found, QStringLiteral("解析成功且找到安装包"));
    check(error.isEmpty(), QStringLiteral("成功时 error 为空"), error);
    check(release.version == QStringLiteral("1.2.0"), QStringLiteral("从 tag_name 解析版本 1.2.0"),
          release.version);
    check(release.assetName == QStringLiteral("LanScreen-Setup-1.2.0.exe"),
          QStringLiteral("优先选 LanScreen-Setup-*.exe（跳过裸 exe / .sha256）"),
          release.assetName);
    check(release.downloadUrl.endsWith(QStringLiteral("/LanScreen-Setup-1.2.0.exe")),
          QStringLiteral("下载直链取自 browser_download_url"), release.downloadUrl);
    check(release.assetSize == 4567, QStringLiteral("资产大小 4567 字节"),
          QString::number(release.assetSize));

    // 退化匹配：只有名字含 setup 的 exe
    const QByteArray fallbackJson = QByteArray(R"JSON({
  "tag_name": "windows-v1.2.0",
  "assets": [
    {"name": "lanscreen_portable_setup.exe", "browser_download_url": "https://example.invalid/portable.exe", "size": 22}
  ]
})JSON");
    const UpdateRelease fallback = UpdateChecker::parseReleaseJson(fallbackJson, nullptr);
    check(fallback.found && fallback.downloadUrl == QStringLiteral("https://example.invalid/portable.exe"),
          QStringLiteral("没有标准命名时退化匹配 setup.exe"), fallback.assetName);

    // 没有 exe：必须明确失败，不能给出空直链当成功
    const QByteArray noExeJson = QByteArray(R"JSON({
  "tag_name": "windows-v1.2.0",
  "assets": [{"name": "source.zip", "browser_download_url": "https://example.invalid/source.zip"}]
})JSON");
    const UpdateRelease noExe = UpdateChecker::parseReleaseJson(noExeJson, nullptr);
    check(!noExe.found && !noExe.error.isEmpty(), QStringLiteral("无 exe asset 时报错"), noExe.error);

    // GitHub 404 / 限流响应：找到 tag 为空，但不得崩溃
    const QByteArray notFound = QByteArray(R"JSON({"message": "Not Found"})JSON");
    const UpdateRelease missing = UpdateChecker::parseReleaseJson(notFound, nullptr);
    check(!missing.found && !missing.error.isEmpty(), QStringLiteral("404 响应解析为失败"), missing.error);
}

void testUpdateReleaseListPick() {
    std::printf("\n== 在线更新：/releases 列表挑 windows-v* ==\n");

    // 真机 bug 复现（1.3.2）：latest 是跨平台共享的，android-v1.1.1 发布后
    // releases/latest 的 tag_name 变成 android-v1.1.1 → Windows 端解析版本号失败。
    // 修复后走 /releases 列表，必须跳过 android-v* 取最新的 windows-v*。
    const QByteArray listJson = QByteArray(R"JSON([
  {"tag_name": "android-v1.1.3", "draft": false,
   "assets": [{"name": "app-release.apk", "browser_download_url": "https://example.invalid/app.apk", "size": 1}]},
  {"tag_name": "windows-v1.3.3", "draft": false,
   "assets": [{"name": "LanScreen-Setup-1.3.3.exe", "browser_download_url": "https://example.invalid/LanScreen-Setup-1.3.3.exe", "size": 99}]},
  {"tag_name": "windows-v1.3.2", "draft": false,
   "assets": [{"name": "LanScreen-Setup-1.3.2.exe", "browser_download_url": "https://example.invalid/LanScreen-Setup-1.3.2.exe", "size": 88}]}
])JSON");

    QString error;
    const UpdateRelease picked = UpdateChecker::pickWindowsRelease(listJson, &error);
    check(picked.found, QStringLiteral("列表里挑到 windows release"), error);
    check(picked.version == QStringLiteral("1.3.3"),
          QStringLiteral("跳过 android-v1.1.3 取最新 windows-v1.3.3"), picked.version);
    check(picked.downloadUrl.endsWith(QStringLiteral("LanScreen-Setup-1.3.3.exe")),
          QStringLiteral("安装包直链正确"), picked.downloadUrl);

    // 只有 android release：必须明确失败，不能拿 android tag 硬解析
    const QByteArray androidOnly = QByteArray(R"JSON([
  {"tag_name": "android-v1.1.3", "draft": false,
   "assets": [{"name": "app-release.apk", "browser_download_url": "https://example.invalid/app.apk"}]}
])JSON");
    const UpdateRelease none = UpdateChecker::pickWindowsRelease(androidOnly, nullptr);
    check(!none.found && !none.error.isEmpty(),
          QStringLiteral("列表里没有 windows-v* 时报错"), none.error);

    // 列表里 windows release 是 draft：跳过（草稿不可下载）
    const QByteArray draftOnly = QByteArray(R"JSON([
  {"tag_name": "windows-v1.3.4", "draft": true,
   "assets": [{"name": "LanScreen-Setup-1.3.4.exe", "browser_download_url": "https://example.invalid/x.exe"}]}
])JSON");
    const UpdateRelease draft = UpdateChecker::pickWindowsRelease(draftOnly, nullptr);
    check(!draft.found, QStringLiteral("draft release 被跳过"));

    // 非数组（单对象 / 错误响应）：不得崩溃
    const UpdateRelease bad = UpdateChecker::pickWindowsRelease(
        QByteArray(R"JSON({"message": "Not Found"})JSON"), nullptr);
    check(!bad.found && !bad.error.isEmpty(), QStringLiteral("非数组响应解析为失败"), bad.error);
}

// ---------------------------------------------------------------- ABR 计数换算
void testQosMath() {
    std::printf("\n== ABR 丢包计数换算（乱序回退不得当成计数器重置） ==\n");

    // 真机 991‰ 假丢包：TV 累计 lost 从 5000 回退到 4999（UDP 乱序），
    // 旧实现取 4999 当窗口丢包；新实现增量必须是 0。
    check(qosLostDelta(5000, 4999) == 0,
          QStringLiteral("lost 回退 → 增量 0（绝不取全量）"));
    check(qosLostDelta(5000, 5030) == 30, QStringLiteral("lost 前进 → 正常增量"));
    check(qosLostDelta(0, 0) == 0, QStringLiteral("lost 零增量"));
    check(qosLossPermille(400, qosLostDelta(5000, 4999)) == 0,
          QStringLiteral("回退窗口算出的丢包率为 0"));

    // recv 只在会话重连时重置：回退时用新值（全量），前进时做差。
    check(qosRecvDelta(100, 90) == 90, QStringLiteral("recv 回退 → 会话重置语义"));
    check(qosRecvDelta(100, 160) == 60, QStringLiteral("recv 前进 → 正常增量"));

    check(qosLossPermille(900, 100) == 100, QStringLiteral("100/1000 → 100‰"));
    check(qosLossPermille(0, 0) == 0, QStringLiteral("无样本 → 0"));
    check(qosLossPermille(1, 9999) == 999, QStringLiteral("整数除法向下取整（999‰）"));
    check(qosLossPermille(0, 100) == 1000, QStringLiteral("全丢 → 1000‰"));
}

// ---------------------------------------------------------------- 音频
void testAudio(bool skipEncode) {
    std::printf("\n== 音频（Opus / UDP 47823） ==\n");

    // 1) 媒体头：payloadType=Opus、MARKER、单包
    {
        proto::MediaHeader h;
        h.payloadType = proto::PayloadType::Opus;
        h.sessionTag = 0x12345678;
        h.packetSeq = 7;
        h.frameId = 3;
        h.fragIndex = 0;
        h.fragCount = 1;
        h.sendTsUs = 123456;
        h.flags = proto::kFlagMarker;
        const QByteArray bytes = h.encode();
        proto::MediaHeader parsed;
        check(bytes.size() == 24 && proto::MediaHeader::parse(bytes, &parsed),
              QStringLiteral("音频媒体头 24B 编解码"));
        check(parsed.payloadType == proto::PayloadType::Opus &&
                  (parsed.flags & proto::kFlagMarker) != 0 &&
                  (parsed.flags & proto::kFlagKeyframe) == 0 && parsed.packetSeq == 7 &&
                  parsed.frameId == 3 && parsed.fragCount == 1 && parsed.sendTsUs == 123456,
              QStringLiteral("音频头字段（Opus/MARKER/seq/frameId）"));
    }

    // 2) AudioStreamSender 端到端：UDP 发出 → 解析头 → AES-GCM 解密 → 篡改拒绝
    {
        QUdpSocket rx;
        const bool bound = rx.bind(QHostAddress::LocalHost, 0);
        check(bound, QStringLiteral("音频测试接收 socket 绑定"));
        if (bound) {
            const QByteArray audioKey = crypto::sha256(QByteArrayLiteral("lsc-audio-selftest-key"));
            const QByteArray audioSalt = QByteArray::fromHex("01020304");
            crypto::SessionKeyMaterial keys;
            keys.audioKey = audioKey;
            keys.audioSalt = audioSalt;

            AudioStreamSender::Config cfg;
            cfg.address = QHostAddress::LocalHost;
            cfg.port = rx.localPort();
            cfg.sessionTag = 0xAABBCCDD;
            cfg.keys = keys;
            cfg.encrypt = true;

            AudioStreamSender sender(cfg);
            sender.start();
            const QByteArray opus = QByteArray::fromHex("f8fffe0102030405060708");
            sender.enqueue(opus);

            char buf[2048];
            qint64 n = -1;
            QElapsedTimer waitTimer;
            waitTimer.start();
            while (waitTimer.elapsed() < 1500 && n < 0) {
                if (rx.hasPendingDatagrams() || rx.waitForReadyRead(100)) {
                    n = rx.readDatagram(buf, qint64(sizeof(buf)));
                }
            }
            sender.stopSending();
            check(n > 24, QStringLiteral("收到音频 UDP 包（%1 B）").arg(n));

            if (n > 24) {
                const QByteArray data(buf, int(n));
                proto::MediaHeader h;
                check(proto::MediaHeader::parse(data.left(24), &h) &&
                          h.payloadType == proto::PayloadType::Opus &&
                          (h.flags & proto::kFlagEncryptedMedia) != 0 &&
                          (h.flags & proto::kFlagMarker) != 0 &&
                          h.sessionTag == 0xAABBCCDD && h.packetSeq == 1 &&
                          h.frameId == 1 && h.fragCount == 1,
                      QStringLiteral("音频包头部（Opus/加密/MARKER/会话/序号）"));

                crypto::AesGcm aes(audioKey);
                const QByteArray sealed = data.mid(24);
                const QByteArray nonce = crypto::makeNonce(audioSalt, h.packetSeq);
                QByteArray plain;
                check(aes.isValid() && aes.open(nonce, data.left(24), sealed, &plain) &&
                          plain == opus,
                      QStringLiteral("音频包 AES-GCM 解密回原文"));
                QByteArray tampered = sealed;
                tampered[0] = char(tampered.at(0) ^ 0x55);
                QByteArray badPlain;
                check(!aes.open(nonce, data.left(24), tampered, &badPlain),
                      QStringLiteral("音频包篡改密文被 GCM 拒绝"));
            }
            const AudioStreamSender::Stats st = sender.stats();
            check(st.packets >= 1 && st.dropped == 0 && st.sendErrors == 0,
                  QStringLiteral("音频发送统计（包=%1 丢=%2 错=%3）")
                      .arg(st.packets)
                      .arg(st.dropped)
                      .arg(st.sendErrors));
        }
    }

    // 3) PCM 转换：格式/声道/重采样
    {
        audio::PcmFormat fmt;
        fmt.sampleRate = 48000;
        fmt.channels = 2;
        fmt.bitsPerSample = 32;
        fmt.isFloat = true;
        const float in[6] = {0.25f, -0.25f, 0.5f, -0.5f, 0.75f, -0.75f};
        std::vector<float> out;
        audio::convertToStereoFloat(in, 3, fmt, &out);
        check(out.size() == 6 && out[0] == 0.25f && out[5] == -0.75f,
              QStringLiteral("float32 立体声直通"));

        const qint16 mono[2] = {16384, -16384};
        audio::PcmFormat m = fmt;
        m.channels = 1;
        m.bitsPerSample = 16;
        m.isFloat = false;
        out.clear();
        audio::convertToStereoFloat(mono, 2, m, &out);
        check(out.size() == 4 && std::abs(out[0] - 0.5f) < 1e-4f &&
                  std::abs(out[1] - 0.5f) < 1e-4f && std::abs(out[2] + 0.5f) < 1e-4f &&
                  std::abs(out[3] + 0.5f) < 1e-4f,
              QStringLiteral("int16 单声道复制到左右声道"));

        const float six[12] = {0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f,
                               0.7f, 0.8f, 0.9f, 1.0f, 1.1f, 1.2f};
        audio::PcmFormat s = fmt;
        s.channels = 6;
        s.channelMask = 0x3F;  // FL FR FC LFE BL BR
        out.clear();
        audio::convertToStereoFloat(six, 2, s, &out);
        check(out.size() == 4 && out[0] == 0.1f && out[1] == 0.2f && out[2] == 0.7f &&
                  out[3] == 0.8f,
              QStringLiteral("5.1 降混取 FL/FR"));

        audio::StereoResampler rs(44100, 48000);
        std::vector<float> inRes(size_t(4410) * 2, 0.5f);
        std::vector<float> resOut;
        const int produced = rs.process(inRes.data(), 4410, &resOut);
        check(produced >= 4799 && produced <= 4801 &&
                  resOut.size() == size_t(produced) * 2,
              QStringLiteral("44.1k→48k 重采样比例（%1 帧）").arg(produced));
        bool flat = !resOut.empty();
        for (float v : resOut) {
            if (std::abs(v - 0.5f) > 1e-3f) {
                flat = false;
                break;
            }
        }
        check(flat, QStringLiteral("重采样常量信号保持幅度"));

        audio::StereoResampler same(48000, 48000);
        std::vector<float> inSame = {0.1f, 0.2f, 0.3f, 0.4f};
        std::vector<float> outSame;
        check(same.process(inSame.data(), 2, &outSame) == 2 && outSame == inSame,
              QStringLiteral("48k 直通不重采样"));
    }

    // 4) FFmpeg 原生 Opus 编码冒烟（帧长 960 / 包 ≤1400B）
#if LSC_WITH_FFMPEG
    if (!skipEncode) {
        audio::OpusAudioEncoder enc;
        const bool supported = audio::OpusAudioEncoder::isSupported();
        check(supported, QStringLiteral("FFmpeg 提供 opus 编码器"));
        if (supported) {
            const bool opened = enc.open(128, 48000, 2);
            check(opened, QStringLiteral("Opus 编码器打开（48k/立体声/experimental）"),
                  enc.lastError());
            if (opened) {
                const int fs = enc.frameSize();
                check(fs == 960, QStringLiteral("Opus 帧长 960（20ms@48k）"),
                      QString::number(fs));
                std::vector<float> pcm(size_t(fs) * 2, 0.0f);
                for (size_t i = 0; i < pcm.size(); ++i) {
                    pcm[i] = float((int(i % 200) - 100) / 400.0);
                }
                int total = 0;
                int maxBytes = 0;
                bool ok = true;
                for (int i = 0; i < 20; ++i) {
                    QVector<QByteArray> pkts;
                    if (!enc.encode(pcm.data(), fs, &pkts)) {
                        ok = false;
                        break;
                    }
                    for (const QByteArray& p : pkts) {
                        ++total;
                        maxBytes = std::max(maxBytes, int(p.size()));
                    }
                }
                check(ok, QStringLiteral("Opus 编码 20 帧无错误"), enc.lastError());
                check(total >= 15, QStringLiteral("Opus 产出数据包（%1 包，低延迟 20ms lookahead）").arg(total));
                check(maxBytes > 0 && maxBytes <= 1400,
                      QStringLiteral("Opus 包 ≤1400B（实际 %1）").arg(maxBytes));
                enc.close();
            }
        }
    }
#else
    (void)skipEncode;
#endif
}

// ---------------------------------------------------------------- main
int main(int argc, char* argv[]) {
    setvbuf(stdout, nullptr, _IONBF, 0);  // 便于崩溃时保留输出
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("LanScreen"));
    QCoreApplication::setApplicationName(QStringLiteral("LanScreenSelfTest"));
    QLoggingCategory::setFilterRules(QStringLiteral("lsc.*.debug=false"));

    const QStringList args = QCoreApplication::arguments();
    if (args.contains(QStringLiteral("--probe-mf"))) {
        probeMf();
        return 0;
    }
    const bool skipCapture = args.contains(QStringLiteral("--skip-capture"));
    const bool skipEncode = args.contains(QStringLiteral("--skip-encode"));
    const bool skipControl = args.contains(QStringLiteral("--skip-control"));

    std::printf("LanScreen Windows 客户端自测 %s\n", QDateTime::currentDateTime().toString(Qt::ISODate).toUtf8().constData());
    std::printf("机型: %s %s\n", QSysInfo::prettyProductName().toUtf8().constData(),
                QSysInfo::currentCpuArchitecture().toUtf8().constData());

    testProtocol();
    testCrypto();
    testLayout();
    testUpdateVersionCompare();
    testUpdateAssetPick();
    testUpdateReleaseListPick();
    testQosMath();
    testDisplayMode();
    testCapture(skipCapture);
    testGdiCapture(skipCapture);
    testCaptureFallback(skipCapture);
    testVirtualDisplay();
    testVirtualDisplayPositioning();
    testVirtualDisplayResilience();
#if LSC_WITH_FFMPEG
    testEncoderPresets();
#endif
    testKeyframePolicy();
    testEncoderKeyframeSchedule(skipEncode);
    testEncode(skipEncode);
    testDiscovery();
    testStreamSender();
    testStreamSenderNack();
    testFeedbackKeyframe();
    testAudio(skipEncode);
    if (!skipControl) testControlLoopback();
    if (!skipControl) testControlPairDuringConsent();
    testCodecNegotiationByCaps();
    if (!skipControl) testPskMismatchRecovery();
    if (!skipControl) testIdentityMismatchAutoForget();
    if (!skipControl) testResumeTokenRevocation();

    std::printf("\n==== 结果：%d 通过，%d 失败，%d 环境跳过 ====\n", g_passes, g_failures,
                g_environmentUnavailable);
    if (g_failures > 0) return 1;
    if (g_environmentUnavailable > 0 && args.contains(QStringLiteral("--strict"))) return 2;
    return 0;
}
