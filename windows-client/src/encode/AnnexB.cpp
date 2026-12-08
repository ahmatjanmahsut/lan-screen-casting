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

bool accessUnitIsKeyframe(Codec codec, const QVector<QByteArray>& nals) {
    for (const QByteArray& nal : nals) {
        if (isKeyframeNal(codec, nal)) return true;
    }
    return false;
}

}  // namespace lsc::codec
