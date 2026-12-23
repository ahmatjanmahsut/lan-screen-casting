#include "dlna/MpegTsMuxer.h"

#include <QMutexLocker>

#include <algorithm>

namespace lsc {

quint64 MpegTsMuxer::ptsUsTo90k(qint64 ptsUs) {
    if (ptsUs <= 0) return 0;
    const quint64 us = quint64(ptsUs);
    // 避免 us * 9 溢出：拆成整百 + 余数
    const quint64 v = (us / 100) * 9 + ((us % 100) * 9) / 100;
    return v & 0x1FFFFFFFFULL;  // 33-bit PTS 回绕
}

quint32 MpegTsMuxer::crc32Mpeg2(const QByteArray& data) {
    quint32 crc = 0xFFFFFFFFu;
    for (const char ch : data) {
        crc ^= (quint32(quint8(ch)) << 24);
        for (int i = 0; i < 8; ++i) {
            crc = (crc & 0x80000000u) ? ((crc << 1) ^ 0x04C11DB7u) : (crc << 1);
        }
    }
    return crc;
}

void MpegTsMuxer::appendCrc(QByteArray& section) {
    const quint32 crc = crc32Mpeg2(section);
    section.append(char((crc >> 24) & 0xFF));
    section.append(char((crc >> 16) & 0xFF));
    section.append(char((crc >> 8) & 0xFF));
    section.append(char(crc & 0xFF));
}

QByteArray MpegTsMuxer::buildPatSection() {
    QByteArray sec;
    sec.append(char(0x00));  // table_id = PAT
    // section_syntax_indicator=1, '0', reserved '11' → 0xB0 | length high nibble
    sec.append(char(0xB0));
    sec.append(char(0x0D));  // section_length = 13
    sec.append(char(0x00));
    sec.append(char(0x01));  // transport_stream_id = 1
    sec.append(char(0xC1));  // reserved '11' | version 0 | current_next 1
    sec.append(char(0x00));  // section_number
    sec.append(char(0x00));  // last_section_number
    // program_number = 1 → program_map_PID = 0x1000
    sec.append(char(0x00));
    sec.append(char(0x01));
    sec.append(char(0xE0 | ((kPmtPid >> 8) & 0x1F)));
    sec.append(char(kPmtPid & 0xFF));
    appendCrc(sec);
    return sec;
}

QByteArray MpegTsMuxer::buildPmtSection(bool audioEnabled) {
    QByteArray body;
    body.append(char(0x00));
    body.append(char(0x01));  // program_number = 1
    body.append(char(0xC1));  // version 0, current_next 1
    body.append(char(0x00));  // section_number
    body.append(char(0x00));  // last_section_number
    // PCR_PID = 视频 PID
    body.append(char(0xE0 | ((kVideoPid >> 8) & 0x1F)));
    body.append(char(kVideoPid & 0xFF));
    body.append(char(0xF0));  // program_info_length = 0
    body.append(char(0x00));
    // 视频 ES：stream_type 0x1B + PID + ES_info_length 0
    body.append(char(kVideoStreamType));
    body.append(char(0xE0 | ((kVideoPid >> 8) & 0x1F)));
    body.append(char(kVideoPid & 0xFF));
    body.append(char(0xF0));
    body.append(char(0x00));
    // 音频 ES：stream_type 0x0F + PID + ES_info_length 0（仅音频实际启动时声明）
    if (audioEnabled) {
        body.append(char(kAudioStreamType));
        body.append(char(0xE0 | ((kAudioPid >> 8) & 0x1F)));
        body.append(char(kAudioPid & 0xFF));
        body.append(char(0xF0));
        body.append(char(0x00));
    }

    const int sectionLen = body.size() + 4;  // + CRC32
    QByteArray sec;
    sec.append(char(0x02));  // table_id = PMT
    sec.append(char(0xB0 | ((sectionLen >> 8) & 0x0F)));
    sec.append(char(sectionLen & 0xFF));
    sec.append(body);
    appendCrc(sec);
    return sec;
}

void MpegTsMuxer::appendPsiPacket(quint16 pid, const QByteArray& section, quint8& cc,
                                  QByteArray& out) {
    QByteArray payload;
    payload.reserve(kPacketSize);
    payload.append(char(0x00));  // pointer_field
    payload.append(section);
    if (payload.size() < 184) {
        payload.append(QByteArray(184 - payload.size(), char(0xFF)));
    }
    QByteArray pkt;
    pkt.reserve(kPacketSize);
    pkt.append(char(0x47));
    pkt.append(char(0x40 | ((pid >> 8) & 0x1F)));  // PUSI=1
    pkt.append(char(pid & 0xFF));
    pkt.append(char(0x10 | (cc & 0x0F)));  // payload only
    pkt.append(payload.left(184));
    out.append(pkt);
    cc = quint8((cc + 1) & 0x0F);
}

void MpegTsMuxer::appendPsi(QByteArray& out) {
    appendPsiPacket(kPatPid, buildPatSection(), m_ccPat, out);
    appendPsiPacket(kPmtPid, buildPmtSection(m_audioEnabled), m_ccPmt, out);
}

void MpegTsMuxer::setAudioEnabled(bool enabled) {
    QMutexLocker lock(&m_mutex);
    m_audioEnabled = enabled;
}

void MpegTsMuxer::appendPcrPacket(quint64 pcrBase90, quint8 cc, QByteArray& out) {
    QByteArray pkt;
    pkt.reserve(kPacketSize);
    pkt.append(char(0x47));
    pkt.append(char((kVideoPid >> 8) & 0x1F));  // PUSI=0
    pkt.append(char(kVideoPid & 0xFF));
    // adaptation only（AFC=10）：无 payload，连续计数不递增
    pkt.append(char(0x20 | (cc & 0x0F)));
    pkt.append(char(183));  // adaptation_field_length：填满剩余 183 字节
    pkt.append(char(0x10));  // PCR_flag
    const quint64 base = pcrBase90 & 0x1FFFFFFFFULL;
    const quint64 ext = 0;  // 90kHz 输入时间轴 → 27MHz 扩展位为 0
    pkt.append(char((base >> 25) & 0xFF));
    pkt.append(char((base >> 17) & 0xFF));
    pkt.append(char((base >> 9) & 0xFF));
    pkt.append(char((base >> 1) & 0xFF));
    pkt.append(char(((base & 0x1) << 7) | 0x7E | ((ext >> 8) & 0x1)));
    pkt.append(char(ext & 0xFF));
    pkt.append(QByteArray(kPacketSize - pkt.size(), char(0xFF)));
    if (pkt.size() == kPacketSize) out.append(pkt);
}

void MpegTsMuxer::maybeAppendPcr(qint64 ptsUs, QByteArray& out) {
    if (m_lastPcrPtsUs >= 0 && ptsUs - m_lastPcrPtsUs < kPcrIntervalUs) return;
    appendPcrPacket(ptsUsTo90k(ptsUs), m_ccVideo, out);
    m_lastPcrPtsUs = ptsUs;
}

QByteArray MpegTsMuxer::buildPes(quint8 streamId, const QByteArray& payload, quint64 pts90,
                                 bool video) {
    if (payload.isEmpty()) return {};
    QByteArray pes;
    pes.reserve(14 + payload.size());
    pes.append(char(0x00));
    pes.append(char(0x00));
    pes.append(char(0x01));
    pes.append(char(streamId));
    if (video) {
        pes.append(char(0x00));  // PES_packet_length = 0（视频允许未指定长度）
        pes.append(char(0x00));
    } else {
        const int len = 8 + payload.size();  // 3 字节可选头 + 5 字节 PTS + 载荷
        if (len > 0xFFFF) return {};
        pes.append(char((len >> 8) & 0xFF));
        pes.append(char(len & 0xFF));
    }
    pes.append(char(0x80));  // '10' marker + 无加扰
    pes.append(char(0x80));  // PTS_DTS_flags = 10（仅 PTS）
    pes.append(char(0x05));  // PES_header_data_length = 5
    const quint64 pts = pts90 & 0x1FFFFFFFFULL;
    pes.append(char(0x21 | ((pts >> 29) & 0x0E)));
    pes.append(char((pts >> 22) & 0xFF));
    pes.append(char(0x01 | ((pts >> 14) & 0xFE)));
    pes.append(char((pts >> 7) & 0xFF));
    pes.append(char(0x01 | ((pts << 1) & 0xFE)));
    pes.append(payload);
    return pes;
}

void MpegTsMuxer::appendTsPackets(quint16 pid, const QByteArray& payload, quint8& cc,
                                  QByteArray& out) {
    int offset = 0;
    const int total = payload.size();
    bool first = true;
    while (offset < total) {
        const int remaining = total - offset;
        const int chunk = std::min(remaining, 184);
        const bool needAf = chunk < 184;
        QByteArray pkt;
        pkt.reserve(kPacketSize);
        pkt.append(char(0x47));
        pkt.append(char((first ? 0x40 : 0x00) | ((pid >> 8) & 0x1F)));
        pkt.append(char(pid & 0xFF));
        pkt.append(char((needAf ? 0x30 : 0x10) | (cc & 0x0F)));
        if (needAf) {
            // adaptation_field_length = 183 - chunk（其后紧跟 flags(1) + stuffing）
            const int afLen = 183 - chunk;
            pkt.append(char(afLen));
            if (afLen >= 1) {
                pkt.append(char(0x00));  // adaptation flags
                pkt.append(QByteArray(afLen - 1, char(0xFF)));
            }
        }
        pkt.append(payload.constData() + offset, chunk);
        // 正常路径下恰好 188 字节；异常时不输出半包
        if (pkt.size() == kPacketSize) out.append(pkt);
        offset += chunk;
        cc = quint8((cc + 1) & 0x0F);
        first = false;
    }
}

QByteArray MpegTsMuxer::writeVideo(const QByteArray& annexB, qint64 ptsUs, bool keyframe) {
    if (annexB.isEmpty()) return {};
    QMutexLocker lock(&m_mutex);
    const qint64 tsUs = std::max<qint64>(0, ptsUs);
    QByteArray out;
    const bool needPsi = m_lastPsiPtsUs < 0 || keyframe ||
                         (tsUs - m_lastPsiPtsUs) >= kPsiIntervalUs;
    if (needPsi) {
        appendPsi(out);
        m_lastPsiPtsUs = tsUs;
    }
    maybeAppendPcr(tsUs, out);
    const QByteArray pes = buildPes(0xE0, annexB, ptsUsTo90k(tsUs), true);
    if (pes.isEmpty()) return out;
    appendTsPackets(kVideoPid, pes, m_ccVideo, out);
    return out;
}

QByteArray MpegTsMuxer::writeAudio(const QByteArray& adtsFrame, qint64 ptsUs) {
    if (adtsFrame.isEmpty()) return {};
    if (8 + adtsFrame.size() > 0xFFFF) return {};
    QMutexLocker lock(&m_mutex);
    if (!m_audioEnabled) return {};
    const qint64 tsUs = std::max<qint64>(0, ptsUs);
    QByteArray out;
    const bool needPsi = m_lastPsiPtsUs < 0 || (tsUs - m_lastPsiPtsUs) >= kPsiIntervalUs;
    if (needPsi) {
        appendPsi(out);
        m_lastPsiPtsUs = tsUs;
    }
    maybeAppendPcr(tsUs, out);
    const QByteArray pes = buildPes(0xC0, adtsFrame, ptsUsTo90k(tsUs), false);
    if (pes.isEmpty()) return out;
    appendTsPackets(kAudioPid, pes, m_ccAudio, out);
    return out;
}

void MpegTsMuxer::reset() {
    QMutexLocker lock(&m_mutex);
    m_ccPat = 0;
    m_ccPmt = 0;
    m_ccVideo = 0;
    m_ccAudio = 0;
    m_lastPsiPtsUs = -1;
    m_lastPcrPtsUs = -1;
}

}  // namespace lsc
