#pragma once
// H.264 / H.265 码流工具：Annex-B 拆分/组装、NAL 类型识别、参数集提取。
//
// 编码器（MF MFT 与 FFmpeg）输出可能是 Annex-B（起始码）或 AVCC（4 字节长度前缀），
// 这里统一转换为“NAL 列表”，再按协议 §9 组装 config 包（VPS/SPS/PPS）与访问单元。

#include "core/Types.h"

#include <QByteArray>
#include <QVector>

namespace lsc::codec {

QVector<QByteArray> splitNalUnits(const QByteArray& bitstream);
QByteArray joinAnnexB(const QVector<QByteArray>& nals);
bool isAnnexB(const QByteArray& bitstream);

// H.264: 7=SPS, 8=PPS; HEVC: 32=VPS, 33=SPS, 34=PPS
bool isParameterSet(Codec codec, const QByteArray& nal);
bool isKeyframeNal(Codec codec, const QByteArray& nal);

// 从 NAL 列表里抽取 VPS/SPS/PPS（Annex-B 形式）
QByteArray extractConfig(Codec codec, const QVector<QByteArray>& nals);

// 该访问单元是否含 IDR/CRA
bool accessUnitIsKeyframe(Codec codec, const QVector<QByteArray>& nals);

}  // namespace lsc::codec
