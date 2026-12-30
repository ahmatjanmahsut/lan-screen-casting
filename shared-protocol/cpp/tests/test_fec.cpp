// RS(255,k) FEC / GF(256) 测试（向量 + 随机丢片属性）
#include "test_framework.h"

#include <algorithm>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "lsc/protocol/fec.h"
#include "util/json_min.h"
#include "util/vector_loader.h"

using namespace lsc::protocol;

namespace {

std::vector<int> intArray(const jsonmin::Value &value) {
    std::vector<int> out;
    for (const auto &item : value.items()) out.push_back(static_cast<int>(item.asInt()));
    return out;
}

std::vector<Bytes> hexArray(const jsonmin::Value &value) {
    std::vector<Bytes> out;
    for (const auto &item : value.items()) out.push_back(vectest::hexOf(item));
    return out;
}

std::vector<ByteView> viewsOf(const std::vector<Bytes> &bytes) {
    std::vector<ByteView> views;
    views.reserve(bytes.size());
    for (const auto &b : bytes) views.emplace_back(b);
    return views;
}

}  // namespace

LST_TEST(fec_gf_vectors_and_field_axioms) {
    const jsonmin::Value doc = vectest::loadV2("fec_cases.json");
    const auto &cases = doc.at("gf_cases").items();
    LST_CHECK(cases.size() >= 8);
    for (const auto &item : cases) {
        const auto a = static_cast<std::uint8_t>(item.at("a").asInt());
        const auto b = static_cast<std::uint8_t>(item.at("b").asInt());
        LST_EQ(static_cast<int>(gfMul(a, b)), static_cast<int>(item.at("mul").asInt()));
        LST_EQ(static_cast<int>(gfInv(a)), static_cast<int>(item.at("inv_a").asInt()));
        LST_EQ(static_cast<int>(gfPow(a, 7)), static_cast<int>(item.at("pow_a_7").asInt()));
    }

    // 全域性质：乘法交换/结合/分配，非零元逆存在。
    LST_EQ(static_cast<int>(gfInv(0)), 0);
    LST_EQ(static_cast<int>(gfMul(0, 123)), 0);
    LST_EQ(static_cast<int>(gfPow(0, 0)), 1);
    LST_EQ(static_cast<int>(gfPow(5, 0)), 1);
    for (int a = 0; a < 256; ++a) {
        const auto ua = static_cast<std::uint8_t>(a);
        LST_EQ(static_cast<int>(gfMul(ua, 1)), a);
        LST_EQ(static_cast<int>(gfMul(1, ua)), a);
        if (a != 0) {
            LST_EQ(static_cast<int>(gfMul(ua, gfInv(ua))), 1);
            LST_EQ(static_cast<int>(gfInv(static_cast<std::uint8_t>(gfInv(ua)))), a);
        }
        for (int b = 0; b < 256; ++b) {
            const auto ub = static_cast<std::uint8_t>(b);
            LST_CHECK(gfMul(ua, ub) == gfMul(ub, ua));
            if (a != 0) {
                // 乘法结合律抽样：a*(b*3) == (a*b)*3
                LST_CHECK(gfMul(ua, gfMul(ub, 3)) == gfMul(gfMul(ua, ub), 3));
            }
        }
    }
}

LST_TEST(fec_cauchy_coeffs_vector) {
    const jsonmin::Value doc = vectest::loadV2("fec_cases.json");
    const jsonmin::Value &coeffs = doc.at("cauchy_coeffs");
    const int k = static_cast<int>(coeffs.at("k").asInt());
    const auto &rows = coeffs.at("rows").items();
    LST_EQ(rows.size(), static_cast<std::size_t>(2));
    for (std::size_t p = 0; p < rows.size(); ++p) {
        const auto row = intArray(rows[p]);
        LST_EQ(static_cast<int>(row.size()), k);
        for (int j = 0; j < k; ++j) {
            LST_EQ(static_cast<int>(fecCauchyCoeff(static_cast<int>(p), j)), row[static_cast<std::size_t>(j)]);
        }
    }
    // 越界系数返回 0
    LST_EQ(static_cast<int>(fecCauchyCoeff(-1, 0)), 0);
    LST_EQ(static_cast<int>(fecCauchyCoeff(0, -1)), 0);
    LST_EQ(static_cast<int>(fecCauchyCoeff(kFecMaxM, 0)), 0);
    LST_EQ(static_cast<int>(fecCauchyCoeff(0, kFecMaxK)), 0);
}

LST_TEST(fec_encode_vector_and_prefix) {
    const jsonmin::Value doc = vectest::loadV2("fec_cases.json");
    const auto &cases = doc.at("encode_cases").items();
    LST_CHECK(!cases.empty());
    for (const auto &item : cases) {
        const std::string name = item.at("name").asString();
        const int k = static_cast<int>(item.at("k").asInt());
        const int m = static_cast<int>(item.at("m").asInt());
        const auto baseFrag = static_cast<std::uint16_t>(item.at("baseFrag").asInt());
        const auto totalFragCount = static_cast<std::uint16_t>(item.at("totalFragCount").asInt());
        const auto shardLen = static_cast<std::uint16_t>(item.at("shardLen").asInt());
        const auto lastShardLen = static_cast<std::uint16_t>(item.at("lastShardLen").asInt());
        const std::vector<Bytes> data = hexArray(item.at("data_hex"));
        LST_EQ(static_cast<int>(data.size()), k);
        LST_EQ(data.back().size(), static_cast<std::size_t>(lastShardLen));

        const auto views = viewsOf(data);
        auto parity = fecEncode(views, shardLen, m);
        if (!parity.ok())
            throw lstest::Failure("fecEncode 失败: " + name + " (" + statusName(parity.status()) + ")");
        LST_EQ(static_cast<int>(parity.value().size()), m);
        const std::vector<Bytes> expectedParity = hexArray(item.at("parity_hex"));
        LST_EQ(expectedParity.size(), parity.value().size());
        for (int p = 0; p < m; ++p) {
            LST_BYTES_EQ(parity.value()[static_cast<std::size_t>(p)],
                         expectedParity[static_cast<std::size_t>(p)]);
        }

        FecGroupParams params;
        params.k = static_cast<std::uint8_t>(k);
        params.m = static_cast<std::uint8_t>(m);
        params.baseFrag = baseFrag;
        params.totalFragCount = totalFragCount;
        params.shardLen = shardLen;
        params.lastShardLen = lastShardLen;
        const Bytes prefix = encodeFecPrefix(params);
        LST_EQ(prefix.size(), kFecParityPrefixSize);

        const std::vector<Bytes> expectedPayloads = hexArray(item.at("packet_payload_hex"));
        LST_EQ(expectedPayloads.size(), parity.value().size());
        for (int p = 0; p < m; ++p) {
            Bytes payload = prefix;
            payload.insert(payload.end(), parity.value()[static_cast<std::size_t>(p)].begin(),
                           parity.value()[static_cast<std::size_t>(p)].end());
            LST_BYTES_EQ(payload, expectedPayloads[static_cast<std::size_t>(p)]);
            auto decoded = decodeFecPrefix(ByteView(payload));
            LST_CHECK(decoded.ok());
            LST_EQ(static_cast<int>(decoded.value().k), k);
            LST_EQ(static_cast<int>(decoded.value().m), m);
            LST_EQ(decoded.value().baseFrag, baseFrag);
            LST_EQ(decoded.value().totalFragCount, totalFragCount);
            LST_EQ(decoded.value().shardLen, shardLen);
            LST_EQ(decoded.value().lastShardLen, lastShardLen);
        }
    }
}

LST_TEST(fec_recover_vectors) {
    const jsonmin::Value doc = vectest::loadV2("fec_cases.json");
    const jsonmin::Value &encodeCase = doc.at("encode_cases").items().front();
    const int k = static_cast<int>(encodeCase.at("k").asInt());
    const auto shardLen = static_cast<std::uint16_t>(encodeCase.at("shardLen").asInt());
    const auto lastShardLen = static_cast<std::uint16_t>(encodeCase.at("lastShardLen").asInt());

    const auto &cases = doc.at("recover_cases").items();
    LST_CHECK(cases.size() >= 5);
    for (const auto &item : cases) {
        const std::string name = item.at("name").asString();
        const std::vector<int> rows = intArray(item.at("row_indices"));
        const std::vector<Bytes> shards = hexArray(item.at("shard_hex_list"));
        LST_EQ(rows.size(), shards.size());
        const std::vector<Bytes> expected = hexArray(item.at("expected_data_hex"));
        LST_EQ(static_cast<int>(expected.size()), k);

        auto recovered = fecRecover(rows, viewsOf(shards), k, shardLen);
        if (!recovered.ok())
            throw lstest::Failure("fecRecover 失败: " + name + " (" + statusName(recovered.status()) + ")");
        LST_EQ(static_cast<int>(recovered.value().size()), k);
        for (int j = 0; j < k; ++j) {
            Bytes actual = recovered.value()[static_cast<std::size_t>(j)];
            const std::size_t len = (j == k - 1) ? lastShardLen : shardLen;
            if (actual.size() > len) actual.resize(len);
            LST_BYTES_EQ(actual, expected[static_cast<std::size_t>(j)]);
        }
    }
}

LST_TEST(fec_prefix_validation) {
    FecGroupParams good;
    good.k = 4;
    good.m = 2;
    good.baseFrag = 1;
    good.totalFragCount = 5;
    good.shardLen = 16;
    good.lastShardLen = 8;
    const Bytes prefix = encodeFecPrefix(good);
    LST_EQ(prefix.size(), kFecParityPrefixSize);

    // 版本错
    Bytes badVersion = prefix;
    badVersion[0] = 2;
    LST_STATUS(decodeFecPrefix(ByteView(badVersion)).status(), Status::BadVersion);

    // 截断
    LST_STATUS(decodeFecPrefix(ByteView(prefix).first(11)).status(), Status::Truncated);

    // k 越界
    FecGroupParams bad = good;
    bad.k = 0;
    LST_CHECK(encodeFecPrefix(bad).empty());
    bad.k = 128;
    LST_CHECK(encodeFecPrefix(bad).empty());
    // m 越界
    bad = good;
    bad.m = 101;
    LST_CHECK(encodeFecPrefix(bad).empty());
    // shardLen 0 / lastShardLen > shardLen
    bad = good;
    bad.shardLen = 0;
    LST_CHECK(encodeFecPrefix(bad).empty());
    bad = good;
    bad.lastShardLen = 17;
    LST_CHECK(encodeFecPrefix(bad).empty());
    // k=0 解码拒绝
    Bytes badK = prefix;
    badK[1] = 0;
    LST_STATUS(decodeFecPrefix(ByteView(badK)).status(), Status::OutOfRange);
    // m=101 解码拒绝
    Bytes badM = prefix;
    badM[2] = 101;
    LST_STATUS(decodeFecPrefix(ByteView(badM)).status(), Status::OutOfRange);
    // shardLen=0 解码拒绝
    Bytes badLen = prefix;
    badLen[8] = 0;
    badLen[9] = 0;
    LST_STATUS(decodeFecPrefix(ByteView(badLen)).status(), Status::OutOfRange);
    // m=0 合法（不生成 parity）
    good.m = 0;
    auto decodedZero = decodeFecPrefix(ByteView(encodeFecPrefix(good)));
    LST_CHECK(decodedZero.ok());
    LST_EQ(static_cast<int>(decodedZero.value().m), 0);
}

LST_TEST(fec_encode_parameter_errors) {
    const Bytes one(4, 0xAA);
    const std::vector<ByteView> oneView{ByteView(one)};
    LST_STATUS(fecEncode(oneView, 0, 1).status(), Status::OutOfRange);
    LST_STATUS(fecEncode(oneView, 4, -1).status(), Status::OutOfRange);
    LST_STATUS(fecEncode(oneView, 4, kFecMaxM + 1).status(), Status::OutOfRange);
    LST_STATUS(fecEncode({}, 4, 1).status(), Status::OutOfRange);
    std::vector<ByteView> tooMany(128, ByteView(one));
    LST_STATUS(fecEncode(tooMany, 4, 1).status(), Status::OutOfRange);
    // m=0：返回空 parity 列表
    auto none = fecEncode(oneView, 4, 0);
    LST_CHECK(none.ok());
    LST_CHECK(none.value().empty());
    // 短分片补零 / 长分片截断
    const Bytes shortShard{0x01, 0x02};
    auto encoded = fecEncode({ByteView(shortShard)}, 4, 1);
    LST_CHECK(encoded.ok());
    LST_EQ(encoded.value()[0].size(), static_cast<std::size_t>(4));
    const std::uint8_t c0 = fecCauchyCoeff(0, 0);
    LST_BYTES_EQ(encoded.value()[0],
                 (Bytes{gfMul(c0, 0x01), gfMul(c0, 0x02), 0x00, 0x00}));
}

LST_TEST(fec_recover_parameter_and_duplicate_rejection) {
    const Bytes shard(8, 0x11);
    const std::vector<ByteView> shards3(3, ByteView(shard));
    // 不足 k 片
    LST_STATUS(fecRecover({0, 1, 2}, shards3, 4, 8).status(), Status::OutOfRange);
    // row/shards 数量不一致
    const std::vector<ByteView> shards4(4, ByteView(shard));
    LST_STATUS(fecRecover({0, 1, 2}, shards4, 4, 8).status(), Status::OutOfRange);
    // 重复行号不足以凑 k 个不同行
    LST_STATUS(fecRecover({0, 0, 1, 1}, shards4, 4, 8).status(), Status::OutOfRange);
    // 非法行号（负数 / 超过 k + MaxM - 1）
    LST_STATUS(fecRecover({-1, 1, 2, 3}, shards4, 4, 8).status(), Status::OutOfRange);
    LST_STATUS(fecRecover({0, 1, 2, 4 + kFecMaxM}, shards4, 4, 8).status(), Status::OutOfRange);
    // k 或 shardLen 非法
    LST_STATUS(fecRecover({0, 1, 2, 3}, shards4, 0, 8).status(), Status::OutOfRange);
    LST_STATUS(fecRecover({0, 1, 2, 3}, shards4, 128, 8).status(), Status::OutOfRange);
    LST_STATUS(fecRecover({0, 1, 2, 3}, shards4, 4, 0).status(), Status::OutOfRange);
}

LST_TEST(fec_parity_percent_policy) {
    LST_EQ(fecParityPercentForLoss(0, false), 5);
    LST_EQ(fecParityPercentForLoss(10, false), 5);
    LST_EQ(fecParityPercentForLoss(11, false), 10);
    LST_EQ(fecParityPercentForLoss(30, false), 10);
    LST_EQ(fecParityPercentForLoss(31, false), 15);
    LST_EQ(fecParityPercentForLoss(80, false), 15);
    LST_EQ(fecParityPercentForLoss(81, false), 20);
    LST_EQ(fecParityPercentForLoss(150, false), 20);
    LST_EQ(fecParityPercentForLoss(151, false), 25);
    LST_EQ(fecParityPercentForLoss(1000, false), 25);
    LST_EQ(fecParityPercentForLoss(0, true), 15);
    LST_EQ(fecParityPercentForLoss(10, true), 15);
    LST_EQ(fecParityPercentForLoss(100, true), 20);
    LST_EQ(fecParityPercentForLoss(1000, true), 25);
    LST_CHECK(fecParityPercentForLoss(100000, true) <= 30);
}

LST_TEST(fec_random_erasure_property) {
    std::mt19937 rng(0xC0FFEEu);
    const auto randomByte = [&rng]() { return static_cast<std::uint8_t>(rng() & 0xFF); };

    for (int k = 1; k <= 20; ++k) {
        for (int m = 1; m <= 8; ++m) {
            for (int trial = 0; trial < 6; ++trial) {
                const auto shardLen = static_cast<std::uint16_t>(1 + (rng() % 64));
                const auto lastLen = static_cast<std::uint16_t>(1 + (rng() % shardLen));

                std::vector<Bytes> data(static_cast<std::size_t>(k));
                for (int j = 0; j < k; ++j) {
                    const std::size_t realLen =
                        (j == k - 1) ? lastLen : shardLen;
                    data[static_cast<std::size_t>(j)].resize(realLen);
                    for (auto &b : data[static_cast<std::size_t>(j)]) b = randomByte();
                }

                auto parity = fecEncode(viewsOf(data), shardLen, m);
                LST_CHECK(parity.ok());
                LST_EQ(static_cast<int>(parity.value().size()), m);

                // 所有 k+m 片（数据片补零到 shardLen，parity 片天然 shardLen）
                std::vector<Bytes> all(static_cast<std::size_t>(k + m));
                for (int j = 0; j < k; ++j) {
                    all[static_cast<std::size_t>(j)].assign(shardLen, 0);
                    const Bytes &src = data[static_cast<std::size_t>(j)];
                    std::copy(src.begin(), src.end(), all[static_cast<std::size_t>(j)].begin());
                }
                for (int p = 0; p < m; ++p) {
                    all[static_cast<std::size_t>(k + p)] = parity.value()[static_cast<std::size_t>(p)];
                }

                // 随机选 k 个不同行（覆盖纯 parity 行、混合行）
                std::vector<int> pool(static_cast<std::size_t>(k + m));
                for (int i = 0; i < k + m; ++i) pool[static_cast<std::size_t>(i)] = i;
                std::shuffle(pool.begin(), pool.end(), rng);
                std::vector<int> rows(pool.begin(), pool.begin() + k);
                std::shuffle(rows.begin(), rows.end(), rng);

                std::vector<Bytes> picked;
                picked.reserve(static_cast<std::size_t>(k));
                for (int row : rows) picked.push_back(all[static_cast<std::size_t>(row)]);

                auto recovered = fecRecover(rows, viewsOf(picked), k, shardLen);
                if (!recovered.ok()) {
                    throw lstest::Failure("随机恢复失败 k=" + std::to_string(k) +
                                          " m=" + std::to_string(m) + " (" +
                                          statusName(recovered.status()) + ")");
                }
                for (int j = 0; j < k; ++j) {
                    const std::size_t realLen = (j == k - 1) ? lastLen : shardLen;
                    Bytes actual = recovered.value()[static_cast<std::size_t>(j)];
                    actual.resize(realLen);
                    LST_BYTES_EQ(actual, data[static_cast<std::size_t>(j)]);
                }

                // 追加重复行（多于 k 行输入）仍应取前 k 个不同行恢复
                std::vector<int> rowsWithDup = rows;
                rowsWithDup.insert(rowsWithDup.begin(), rows.front());
                std::vector<Bytes> pickedWithDup = picked;
                pickedWithDup.insert(pickedWithDup.begin(), picked.front());
                auto recoveredDup = fecRecover(rowsWithDup, viewsOf(pickedWithDup), k, shardLen);
                LST_CHECK(recoveredDup.ok());
                for (int j = 0; j < k; ++j) {
                    const std::size_t realLen = (j == k - 1) ? lastLen : shardLen;
                    Bytes actual = recoveredDup.value()[static_cast<std::size_t>(j)];
                    actual.resize(realLen);
                    LST_BYTES_EQ(actual, data[static_cast<std::size_t>(j)]);
                }

                // 纯 parity 可恢复（当 m >= k 时）
                if (m >= k) {
                    std::vector<int> parityRows;
                    std::vector<Bytes> parityShards;
                    for (int p = 0; p < k; ++p) {
                        parityRows.push_back(k + p);
                        parityShards.push_back(parity.value()[static_cast<std::size_t>(p)]);
                    }
                    auto recoveredParity =
                        fecRecover(parityRows, viewsOf(parityShards), k, shardLen);
                    LST_CHECK(recoveredParity.ok());
                    for (int j = 0; j < k; ++j) {
                        const std::size_t realLen = (j == k - 1) ? lastLen : shardLen;
                        Bytes actual = recoveredParity.value()[static_cast<std::size_t>(j)];
                        actual.resize(realLen);
                        LST_BYTES_EQ(actual, data[static_cast<std::size_t>(j)]);
                    }
                }
            }
        }
    }
}

LST_TEST(fec_small_group_exhaustive_rows) {
    // k=3, m=3 穷举所有 C(6,3)=20 种选中行组合，验证 Cauchy 任意 k 行可逆。
    const auto shardLen = static_cast<std::uint16_t>(12);
    std::vector<Bytes> data(3, Bytes(shardLen));
    for (int j = 0; j < 3; ++j) {
        for (std::size_t t = 0; t < shardLen; ++t) {
            data[static_cast<std::size_t>(j)][t] =
                static_cast<std::uint8_t>((j + 1) * 37 + static_cast<int>(t) * 11);
        }
    }
    auto parity = fecEncode(viewsOf(data), shardLen, 3);
    LST_CHECK(parity.ok());
    std::vector<Bytes> all(6);
    for (int j = 0; j < 3; ++j) all[static_cast<std::size_t>(j)] = data[static_cast<std::size_t>(j)];
    for (int p = 0; p < 3; ++p) all[static_cast<std::size_t>(3 + p)] = parity.value()[static_cast<std::size_t>(p)];

    for (int a = 0; a < 6; ++a) {
        for (int b = a + 1; b < 6; ++b) {
            for (int c = b + 1; c < 6; ++c) {
                const std::vector<int> rows{a, b, c};
                const std::vector<ByteView> shards{ByteView(all[static_cast<std::size_t>(a)]),
                                                   ByteView(all[static_cast<std::size_t>(b)]),
                                                   ByteView(all[static_cast<std::size_t>(c)])};
                auto recovered = fecRecover(rows, shards, 3, shardLen);
                LST_CHECK(recovered.ok());
                for (int j = 0; j < 3; ++j) {
                    LST_BYTES_EQ(recovered.value()[static_cast<std::size_t>(j)],
                                 data[static_cast<std::size_t>(j)]);
                }
            }
        }
    }
}
