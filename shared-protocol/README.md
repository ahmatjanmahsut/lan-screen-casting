# shared-protocol — LanScreen 协议库 v1.1

Windows 端（C++/CNG）与 Android TV 端（Kotlin/JCA）共用的私有二进制协议实现。
规范以 `spec/` 为唯一事实来源，`vectors/*.json` 用十六进制字节锁定双端一致性。

## 目录

```
spec/            protocol.md（协议全量）、tags.md（TLV 表）、ports.md、licensing.md
vectors/         crypto_hkdf / handshake / ecdsa / control_frames / media_packets / feedback_packets / discovery
cpp/             lsc_protocol 静态库 + 单元测试（MSVC / CMake，Windows CNG）
kotlin/          :protocol JVM 模块 + 单元测试（Kotlin 2.0 / JUnit5，JCA）
tools/           GenVectors.java（向量生成）、VerifyVectors.java（独立复核）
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
`Media.kt`、`Feedback.kt`、`Discovery.kt`。纯 JVM，无 Android/NDK 依赖，可直接被 app 模块依赖。

错误处理：`ProtocolException(status)`（fail-fast），`Status` 与 C++ 一一对应。

## 测试与向量

- C++：`ctest` 共 10 个测试组（bytes/tlv/codec/crypto/handshake/media/feedback/discovery/vectors/all）。
- Kotlin：`gradle test`，共 7 个 suite（CoreTest 覆盖 bytes/tlv、CryptoTest、CodecTest、HandshakeTest、MediaTest、DiscoveryTest、VectorsTest），并读取同一份 `vectors/*.json`。
- 非 ASCII 检出路径（如中文目录）：CMake 的 `file(COPY)`/`ctest` 参数在此环境下会损坏路径。
  C++ 测试支持 `--vectors=<ASCII 目录>`，CMake 变量 `-DLSC_VECTORS_DIR=<ASCII 目录>`；
  Kotlin 测试支持 `-Dlsc.vectors.dir=<目录>`（Gradle 已默认指向 `../vectors`）。
- 向量重生：见 `spec/protocol.md` §15 的命令。

## 许可

协议库自身无第三方运行库；FFmpeg/OpenH264/HEVC 的边界见 `spec/licensing.md`。
47820-47830 未在 IANA 注册，端口冲突处理见 `spec/ports.md`。
