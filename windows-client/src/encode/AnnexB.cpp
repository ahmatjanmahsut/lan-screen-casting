#include "AnnexB.h"

namespace lsc::codec {
namespace {

bool startsWithStartCode(const QByteArray& data, int pos, int* len) {
    if (pos + 4 <= data.size() && data.at(pos) == 0 && data.at(pos + 1) == 0 &&
        data.at(pos + 2) == 0 && data.at(pos + 3) == 1) {
        *len = 4;
        return true;
    }
    if (pos + 3 <= data.size() && data.at(pos) == 0 && data.at(pos + 1) == 0 &&
        data.at(pos + 2) == 1) {
        *len = 3;
        return true;
    }
    return false;
}

QVector<QByteArray> splitAnnexB(const QByteArray& bitstream) {
    QVector<QByteArray> nals;
    int pos = 0;
    int scLen = 0;
    // 找第一个起始码
    while (pos + 3 <= bitstream.size()) {
        if (startsWithStartCode(bitstream, pos, &scLen)) break;
        ++pos;
    }
    if (pos + 3 > bitstream.size()) return nals;
    pos += scLen;

    while (pos < bitstream.size()) {
        int next = pos;
        int nextLen = 0;
        bool found = false;
        while (next + 3 <= bitstream.size()) {
            if (startsWithStartCode(bitstream, next, &nextLen)) {
                found = true;
                break;
            }
            ++next;
        }
        int end = found ? next : bitstream.size();
        // 去掉 NAL 末尾的 0 补位
        while (end > pos && bitstream.at(end - 1) == 0) --end;
        if (end > pos) nals.append(bitstream.mid(pos, end - pos));
        if (!found) break;
        pos = next + nextLen;
    }
    return nals;
}

QVector<QByteArray> splitAvcc(const QByteArray& bitstream) {
    QVector<QByteArray> nals;
    int pos = 0;
    while (pos + 4 <= bitstream.size()) {
        const quint32 len = (quint32(quint8(bitstream.at(pos))) << 24) |
                            (quint32(quint8(bitstream.at(pos + 1))) << 16) |
                            (quint32(quint8(bitstream.at(pos + 2))) << 8) |
                            quint32(quint8(bitstream.at(pos + 3)));
        pos += 4;
        if (len == 0 || pos + int(len) > bitstream.size()) break;
        nals.append(bitstream.mid(pos, int(len)));
        pos += int(len);
    }
    return nals;
}

}  // namespace

bool isAnnexB(const QByteArray& bitstream) {
    int len = 0;
    for (int i = 0; i + 3 <= bitstream.size() && i < 32; ++i) {
        if (startsWithStartCode(bitstream, i, &len)) return true;
    }
    return false;
}

QVector<QByteArray> splitNalUnits(const QByteArray& bitstream) {
    if (bitstream.isEmpty()) return {};
    if (isAnnexB(bitstream)) return splitAnnexB(bitstream);
    return splitAvcc(bitstream);
}

QByteArray joinAnnexB(const QVector<QByteArray>& nals) {
    QByteArray out;
    for (const QByteArray& nal : nals) {
        out.append(char(0));
        out.append(char(0));
        out.append(char(0));
        out.append(char(1));
        out.append(nal);
    }
    return out;
}

bool isParameterSet(Codec codec, const QByteArray& nal) {
    if (nal.isEmpty()) return false;
    if (codec == Codec::H265) {
        if (nal.size() < 2) return false;
        const int type = (quint8(nal.at(0)) >> 1) & 0x3F;
        return type == 32 || type == 33 || type == 34;
    }
    const int type = quint8(nal.at(0)) & 0x1F;
    return type == 7 || type == 8;
}

bool isKeyframeNal(Codec codec, const QByteArray& nal) {
    if (nal.isEmpty()) return false;
    if (codec == Codec::H265) {
        if (nal.size() < 2) return false;
        const int type = (quint8(nal.at(0)) >> 1) & 0x3F;
        return type >= 16 && type <= 21;  // BLA / IDR / CRA
    }
    const int type = quint8(nal.at(0)) & 0x1F;
    return type == 5;
}

QByteArray extractConfig(Codec codec, const QVector<QByteArray>& nals) {
    QVector<QByteArray> params;
    for (const QByteArray& nal : nals) {
        if (isParameterSet(codec, nal)) params.append(nal);
    }
    if (params.isEmpty()) return {};
    return joinAnnexB(params);
}

QByteArray sequenceHeaderToAnnexB(Codec codec, const QByteArray& blob) {
    if (blob.isEmpty()) return {};
    if (isAnnexB(blob)) return blob;   // 微软文档承诺的形式：直接可用

    const auto* p = reinterpret_cast<const uchar*>(blob.constData());
    const int size = blob.size();
    if (quint8(p[0]) != 1) return {};   // 不是 avcC/hvcC 配置记录：拒绝，避免污染 csd

    QByteArray out;
    auto appendNal = [&out](const uchar* data, int len) {
        if (len <= 0) return false;
        out.append(char(0));
        out.append(char(0));
        out.append(char(0));
        out.append(char(1));
        out.append(reinterpret_cast<const char*>(data), len);
        return true;
    };

    if (codec == Codec::H265) {
        // HEVCDecoderConfigurationRecord：22 字节头（configurationVersion..lengthSizeMinusOne）
        // 之后 numOfArrays(1B)，每个数组：array_completeness+NAL_unit_type(1B)、
        // numNalus(2B)，每个 NAL：len(2B)+数据。
        if (size < 23) return {};
        int offset = 22;
        const int numArrays = p[offset++];
        for (int a = 0; a < numArrays; ++a) {
            if (offset + 3 > size) return {};
            ++offset;   // array_completeness(1bit) + reserved(1bit) + NAL_unit_type(6bit)
            const int numNalus = (p[offset] << 8) | p[offset + 1];
            offset += 2;
            for (int i = 0; i < numNalus; ++i) {
                if (offset + 2 > size) return {};
                const int len = (p[offset] << 8) | p[offset + 1];
                offset += 2;
                if (offset + len > size || !appendNal(p + offset, len)) return {};
                offset += len;
            }
        }
        return out;
    }

    // AVCDecoderConfigurationRecord：5 字节头 → SPS 段（numOfSequenceParameterSets 在 p[5] 低 5 位）
    if (size < 7) return {};
    int offset = 5;
    const int numSps = p[offset++] & 0x1F;
    for (int i = 0; i < numSps; ++i) {
        if (offset + 2 > size) return {};
        const int len = (p[offset] << 8) | p[offset + 1];
        offset += 2;
        if (offset + len > size || !appendNal(p + offset, len)) return {};
        offset += len;
    }
    if (offset >= size) return out;
    const int numPps = p[offset++];
    for (int i = 0; i < numPps; ++i) {
        if (offset + 2 > size) return {};
        const int len = (p[offset] << 8) | p[offset + 1];
        offset += 2;
        if (offset + len > size || !appendNal(p + offset, len)) return {};
        offset += len;
    }
    return out;
}

bool accessUnitIsKeyframe(Codec codec, const QVector<QByteArray>& nals) {
    for (const QByteArray& nal : nals) {
        if (isKeyframeNal(codec, nal)) return true;
    }
    return false;
}

}  // namespace lsc::codec
