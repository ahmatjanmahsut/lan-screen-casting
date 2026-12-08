# 许可与发布门禁（v1.1）

## 0. 本协议库自身的许可结论

`shared-protocol`（C++ 与 Kotlin）**不引入任何第三方运行库**：

- C++ 仅使用 Windows SDK 的 CNG/BCrypt（`bcrypt.lib`，Windows 系统组件）与 C++20 标准库；
- Kotlin 仅使用 JDK/Android 平台的 `java.security`、`javax.crypto` 与 Kotlin 标准库（Apache-2.0）；
- 无 OpenSSL、无 BoringSSL、无 libsodium、无 protobuf、无 NDK 依赖。

因此协议库可按项目自身许可（建议 Apache-2.0 或 MIT）单独发布；不得在本模块内引入 GPL 代码或复制粘贴 GPL 实现（含 x264/x265 源码片段）。

## 1. FFmpeg 特性与许可边界（Windows 端，W19 门禁）

依据本机 vcpkg 端口 `dev-tools/vcpkg/ports/ffmpeg/vcpkg.json`（已核对行号）：

| 行 | 事实 |
|---|---|
| 35 | `all` 特性 = "compatible with the lgpl license" |
| 121 | LGPL 集合包含 `openh264` |
| 153 / 193 / 201 | `amf` / `qsv` / `nvcodec` 均在 LGPL 集合内 |
| 207-230 | `all-gpl` 集合包含 `gpl`、`x264`、`x265` |
| 717-727 | `x264` 特性依赖 `gpl` |
| 730-740 | `x265` 特性依赖 `gpl` |
| 456-458 | `gpl` 特性说明：产物转为 GPL |
| 509-512 | `openh264` 提供 H.264 编解码 |

结论：

1. **分发版** `windows-client/vcpkg.json` 只允许：`avcodec`、`avformat`、`avutil`、`swscale`、`swresample`、`nvcodec`、`amf`、`qsv`、`openh264`。**禁止** `gpl`、`x264`、`x265`、`all-gpl`。
2. **内部构建**（不对外分发）使用独立 `vcpkg-gpl.json` 启用 `x264`/`x265`，产物不得进入安装包或商店包。
3. 构建日志门禁：CI 必须检查 `ffmpeg` 配置行/编译日志不得出现 `--enable-gpl`、`--enable-libx264`、`--enable-libx265`；出现即失败。
4. 安装包 `LICENSES/` 必须包含：FFmpeg（LGPL-2.1+，附 `ffmpeg` 的 `COPYING.LGPLv2.1` 与 `--enable-lgpl` 配置摘要）、OpenH264（BSD-2-Clause，附 Cisco 二进制分发说明）、Qt（LGPL-3.0，动态链接，附源码获取地址）、Kotlin 标准库（Apache-2.0）。About 页展示同一清单与源码获取链接。
5. OpenH264 的 Cisco 二进制分发条款只适用于从 Cisco 下载的官方二进制；自编译 OpenH264 时 Cisco 的专利授权不自动生效，需法务确认。

## 2. HEVC / H.265 专利

- HEVC 使用涉及 MPEG LA / Access Advance 等专利池，**与技术许可无关**，属于商业风险。
- 策略：默认 `codec=auto` 时优先 H.264 以规避风险；H.265 仅在用户显式选择且 TV 声明 `H265_DEC` 时启用；产品文案不得承诺"免专利"。
- 发布前必须完成 HEVC 许可评估（本文件不构成法律意见）。

## 3. 协议库发布检查项（S05）

| # | 检查项 | 判定 |
|---|---|---|
| 1 | 无 GPL/AGPL 依赖（含静态链接） | `dumpbin /dependents` 与 CMake 依赖清单核对 |
| 2 | 无第三方源码复制（尤其加密实现） | 代码评审 + 许可扫描 |
| 3 | 端口清单与防火墙规则一致 | 对照 `spec/ports.md` §2 |
| 4 | 向量与规范同步 | `vectors/*.json` 的 `spec_version` 字段 == 规范版本 |
| 5 | 双端 conformance 通过 | C++ `ctest` + Kotlin `gradle test` 均通过 |
| 6 | 日志脱敏抽查 | 运行日志中无 key/PSK/proof/token/剪贴板正文 |
| 7 | 文档声明 | README 注明"47820-47824 未注册"与 DRM/安全桌面限制 |

## 4. 依赖清单（协议库）

| 组件 | 版本 | 许可 | 用途 | 分发 |
|---|---|---|---|---|
| Windows CNG (bcrypt) | 系统 | Windows SDK 条款 | P-256 / AES-GCM / SHA-256 / HMAC / 随机 | 系统组件 |
| C++ 标准库 | MSVC 14.44 | MSVC 运行库条款（/MD，随应用分发 VC Redist） | 容器/字符串 | 随 Qt 部署 |
| Kotlin 标准库 | 2.0.x | Apache-2.0 | Kotlin 运行时 | 随 APK |
| JCA/JCE (SunEC, SunJCE) | JDK 17 / Android 平台 | GPLv2+CE / Android 平台条款 | 加密原语 | 平台组件 |
