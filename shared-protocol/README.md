# shared-protocol — LanScreen 协议库 v1.1（支持协议 V1 + V2）

Windows 端（C++/CNG）与 Android TV 端（Kotlin/JCA）共用的私有二进制协议实现。
规范以 `spec/` 为唯一事实来源，`vectors/*.json`（V1）与 `vectors/v2/*.json`（V2）用十六进制字节锁定双端一致性。
**V1 完全兼容**：`kProtocolVersion` / `Protocol.VERSION` 保持 `1`；协商版本为 1 时线上字节与 V1 逐字节一致。

## 协议 V2 摘要（详见 `spec/protocol.md` §17）

- 版本协商：HELLO/HELLO_ACK 帧头 version 固定 1，通过 TLV `proto_min=1` / `proto_max=2` 协商；其后帧头 version=协商版本。transcript 前缀仍为 `"LanScreen/1"`，其中 u16 proto 填协商版本。
- 会话密钥：`protoVersion >= 2` 用 HKDF info `"LanScreen-Session-v2"` 派生 208 B（`[144,176)` fecKey、`[176,180)` fecSalt、其余保留）；V1 仍用 `"LanScreen-Session-v1"` 144 B。
- 媒体 GCM AAD：头部 version >= 2 时 AAD 副本清除 flags bit3 RETRANSMIT（线上头保留该位），重传包与原包密文+tag 相同；控制帧 AAD 不掩码。
- FEC：RS(255,k)/GF(256)（多项式 0x11D），Cauchy 系数 `c(p,j)=gfInv(p^(128+j))`；parity 包 flags bit7=`0x80`，载荷为 12 B 前缀 + shardLen 字节 parity。C++ `fec.h`/`fec.cpp` 与 Kotlin `Fec.kt` 同算法。
- 反馈：STATS_FAST 支持 18 B 载荷（也可为 V1 空载荷）；NACK 非空、KEYFRAME_REQ 空。
- 新 TLV：`0x0076 stats_interval_ms`(u16)、`0x0077 encoder_out_kbps`(u32)、`0x0079 qos_action`(u8)，均仅非默认值编码。能力位 bit17 = `V2_FEATURES`。

## 目录

```
spec/            protocol.md（协议全量，§17 为 V2）、tags.md（TLV 表）、ports.md、licensing.md
vectors/         crypto_hkdf / handshake / ecdsa / control_frames / media_packets / feedback_packets / discovery
vectors/v2/      V2 向量：handshake_v2 / control_frames_v2 / media_packets_v2 / feedback_packets_v2 / fec_cases / timestamp_wrap
cpp/             lsc_protocol 静态库 + 单元测试（MSVC / CMake，Windows CNG）
kotlin/          :protocol JVM 模块 + 单元测试（Kotlin 2.0 / JUnit5，JCA）
tools/           GenVectors.java（V1 向量生成）、GenVectorsV2.java（V2 向量生成）、VerifyVectors.java（独立复核）
```

## C++（Windows）

依赖：CMake ≥ 3.20、MSVC v143、Windows SDK（CNG/bcrypt）。**无第三方库**。

```bat
cmake -S cpp -B build -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=Debug
cmake --build build
ctest --test-dir build --output-on-failure
```

`lsc_protocol` 的公开头文件在 `cpp/include/lsc/protocol/`：

| 头文件 | 内容 |
|---|---|
| `types.h` | 常量、枚举、消息结构、控制帧头 |
| `codec.h` | 26 种控制消息的 encode/decode |
| `tlv.h` | TLV 读写与限值 |
| `media.h` | 媒体头、分片、GCM 封装、帧组装、重放窗口 |
| `feedback.h` | UDP 反馈通道（HMAC 截断） |
| `discovery.h` | UDP 发现 + mDNS/DNS 记录 |
| `crypto.h` | SHA-256/HMAC/HKDF/ECDH/ECDSA/AES-GCM |
| `handshake.h` | transcript、6 位码、密钥派生、证明、控制面封装 |
| `fec.h` | GF(256) 运算、Cauchy 系数、RS(k+m,k) FEC 编码/恢复、12B 前缀 |
| `qt_interop.h` | 可选的 `QByteArray` 零拷贝互操作 |

错误处理：`Result<T>` + `Status`（不抛异常）；所有解析函数做边界检查。

## Kotlin（Android TV / JVM）

```bat
gradle -p kotlin test          :: 或使用 android-tv-client 的 gradlew :protocol:test
```

> 中文（非 ASCII）检出路径下，Gradle 8 的 test worker 类路径会被系统代码页破坏，
> 表现为 `ClassNotFoundException: com.lanscreen.protocol.XxxTest`。把构建输出与向量目录指到
> ASCII 路径即可（本机实测通过）：
> `gradle -p kotlin test -Plsc.buildDir=D:/lsc-build/kotlin-gradle -Plsc.vectorsDir=D:/lsc-vectors`
> （`D:/lsc-vectors` 是指向 `vectors/` 的目录联接。）

包 `com.lanscreen.protocol`：`Types.kt`、`Tlv.kt`、`Codec.kt`、`Crypto.kt`、`Handshake.kt`、
`Media.kt`、`Feedback.kt`、`Discovery.kt`、`Fec.kt`。纯 JVM，无 Android/NDK 依赖，可直接被 app 模块依赖。

错误处理：`ProtocolException(status)`（fail-fast），`Status` 与 C++ 一一对应。

## 测试与向量

- C++：`ctest` 共 12 个测试组（bytes/tlv/codec/crypto/handshake/media/feedback/discovery/vectors/fec/v2/all），其中 `fec`/`v2` 读取 `vectors/v2/*.json`。
- Kotlin：`gradle test`，共 9 个 suite（CoreTest 覆盖 bytes/tlv、CryptoTest、CodecTest、HandshakeTest、MediaTest、DiscoveryTest、VectorsTest、FecTest、V2VectorsTest），并读取同一份 `vectors/*.json` 与 `vectors/v2/*.json`。
- 非 ASCII 检出路径（如中文目录）：CMake 的 `file(COPY)`/`ctest` 参数在此环境下会损坏路径。
  C++ 测试支持 `--vectors=<ASCII 目录>`，CMake 变量 `-DLSC_VECTORS_DIR=<ASCII 目录>`；
  Kotlin 测试支持 `-Dlsc.vectors.dir=<目录>`（Gradle 已默认指向 `../vectors`）。
- 向量重生：见 `spec/protocol.md` §15 的命令。

## 许可

协议库自身无第三方运行库；FFmpeg/OpenH264/HEVC 的边界见 `spec/licensing.md`。
47820-47830 未在 IANA 注册，端口冲突处理见 `spec/ports.md`。
