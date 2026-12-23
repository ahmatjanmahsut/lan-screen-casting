#pragma once
// 纯 MPEG-TS 封装器（DLNA 实时流 /live.ts 用）
//
// 输入：H.264 Annex-B 访问单元（视频）+ AAC ADTS 帧（音频）；
// 输出：188 字节 MPEG-TS 包组成的 QByteArray。
//
// 固定参数：
//   - PAT/PMT：transport_stream_id / program_number = 1；PMT PID 0x1000；
//   - 视频 PID 0x100、stream_type 0x1B（H.264）；PCR_PID = 视频 PID；
//   - 音频 PID 0x101、stream_type 0x0F（ADTS AAC）；
//   - PES：视频 stream_id 0xE0（PES_packet_length=0），音频 0xC0（正确长度）；
//     PTS-only（flags 0x80）+ 5 字节 33-bit 90kHz PTS；
//   - 首次输出、每个关键帧前、以及间隔 ≥400ms（≤500ms）时插入 PAT+PMT；
//   - PCR：在 PCR_PID（视频 PID）上以独立 adaptation-only 包按 ≤80ms（<100ms）
//     写入 33-bit 90kHz base + 9-bit extension=0，使用与 PTS 相同的输入时间轴。
//
// 线程安全：内部用 QMutex 串行化 writeVideo/writeAudio/reset，可从编码线程与
// 音频线程并发调用；但若调用方需要「封装顺序 == 发布顺序」，请在外层再串行化
// （DlnaCastSession 在 mux+publish 外层持同一把锁）。

#include <QByteArray>
#include <QMutex>
#include <QtGlobal>

namespace lsc {

class MpegTsMuxer {
public:
    static constexpr int kPacketSize = 188;
    static constexpr quint16 kPatPid = 0x0000;
    static constexpr quint16 kPmtPid = 0x1000;
    static constexpr quint16 kVideoPid = 0x0100;
    static constexpr quint16 kAudioPid = 0x0101;
    static constexpr quint16 kProgramNumber = 1;
    static constexpr quint8 kVideoStreamType = 0x1B;
    static constexpr quint8 kAudioStreamType = 0x0F;
    static constexpr qint64 kPsiIntervalUs = 400000;  // 定期 PAT/PMT（≤500ms）
    static constexpr qint64 kPcrIntervalUs = 80000;   // PCR 间隔（≤100ms 规范）

    MpegTsMuxer() = default;

    /** 写视频访问单元（Annex-B）。返回本次产生的 TS 字节（可能含前置 PAT/PMT） */
    QByteArray writeVideo(const QByteArray& annexB, qint64 ptsUs, bool keyframe);
    /** 写音频 ADTS 帧。返回本次产生的 TS 字节（可能含前置 PAT/PMT） */
    QByteArray writeAudio(const QByteArray& adtsFrame, qint64 ptsUs);
    /** PMT 是否声明音频 ES（音频未启动时必须关闭，避免渲染器等待永不来的流） */
    void setAudioEnabled(bool enabled);
    /** 清空连续计数与 PSI 状态（新会话/重连时调用） */
    void reset();

    // ---- 静态工具（可单测） ----
    /** 微秒 → 90kHz 33-bit PTS（负值按 0 处理） */
    static quint64 ptsUsTo90k(qint64 ptsUs);
    /** MPEG-2 CRC32（poly 0x04C11DB7，初值 0xFFFFFFFF，不反转，无最终异或） */
    static quint32 crc32Mpeg2(const QByteArray& data);

private:
    static QByteArray buildPes(quint8 streamId, const QByteArray& payload, quint64 pts90,
                               bool video);
    static void appendTsPackets(quint16 pid, const QByteArray& payload, quint8& cc,
                                QByteArray& out);
    static void appendPsiPacket(quint16 pid, const QByteArray& section, quint8& cc,
                                QByteArray& out);
    /** PCR-only TS 包（PID=视频 PID，adaptation-only，不递增连续计数） */
    static void appendPcrPacket(quint64 pcrBase90, quint8 cc, QByteArray& out);
    static QByteArray buildPatSection();
    static QByteArray buildPmtSection(bool audioEnabled);
    static void appendCrc(QByteArray& section);
    void appendPsi(QByteArray& out);
    void maybeAppendPcr(qint64 ptsUs, QByteArray& out);

    QMutex m_mutex;
    bool m_audioEnabled = true;
    quint8 m_ccPat = 0;
    quint8 m_ccPmt = 0;
    quint8 m_ccVideo = 0;
    quint8 m_ccAudio = 0;
    qint64 m_lastPsiPtsUs = -1;  // -1 = 尚未输出过 PSI
    qint64 m_lastPcrPtsUs = -1;  // -1 = 尚未输出过 PCR
};

}  // namespace lsc
