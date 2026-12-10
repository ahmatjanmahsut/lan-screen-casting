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

/**
 * 编码器输出媒体类型上的参数集 blob（MF_MT_MPEG_SEQUENCE_HEADER）→ Annex-B。
 *
 * 微软文档：h264/h265 的该属性是带起始码的 SPS/PPS（h265 为 VPS/SPS/PPS）Annex-B；
 * 但部分驱动的 MFT 会按 avcC/hvcC 配置记录返回。两种形式都接受：
 * - 已是 Annex-B：原样返回；
 * - avcC（H.264）/ hvcC（H.265）记录：解析后拼成 Annex-B；
 * - 无法识别：返回空（调用方按"无参数集"处理，不得把垃圾塞进 csd）。
 *
 * 背景（真机黑屏根因）：微软 HEVCVideoExtensionEncoder 输出样本不带 VPS/SPS/PPS，
 * 参数集只在输出类型属性里；旧实现只扫样本 NAL，导致 CONFIG 永远为空、TV 解码器
 * 无 csd 配置后静默不出帧（rx 有包、fps=0）。
 */
QByteArray sequenceHeaderToAnnexB(Codec codec, const QByteArray& blob);

// 该访问单元是否含 IDR/CRA
bool accessUnitIsKeyframe(Codec codec, const QVector<QByteArray>& nals);

}  // namespace lsc::codec
