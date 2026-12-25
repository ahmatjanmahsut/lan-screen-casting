# 代码签名与更新包信任闭环

状态：2026-12-25 落地「SHA-256 校验 + 签名验证机制」；Windows 正式 Authenticode 证书**尚未购买/配置**，
配置后 CI 自动签名（见下）。Android 分发 keystore 在仓库内（`RELEASE-KEYSTORE.txt`，v1 已接受该风险）。

## 1. 更新包完整性（已实现）

两端 CI 在发布 Release 时随安装包/APK 一起发布 `SHA256SUMS.txt`（`<64位小写hex>  <文件名>`，sha256sum 约定）：

- `.github/workflows/windows-ci.yml` → `Compute installer SHA-256`
- `.github/workflows/android-ci.yml` → `Compute APK SHA-256`

更新器下载产物后强制哈希比对：

- **Windows** `src/update/UpdateDownloader.cpp`：先取同 release 同目录的 `SHA256SUMS.txt`
  （直连/ghproxy 候选），再下载安装包；落盘后 SHA-256 不符即删包报失败。
- **Android** `update/UpdateDownloader.kt`：`verifySha256` 同上；通过后才写 `.ok` 标记。

降级与失败策略（两端一致）：

| 情形 | 行为 |
| --- | --- |
| sums 文件 404（旧 release 未发布） | 退回仅大小/长度校验，日志告警 |
| sums 存在但无本产物条目 | 拒装（release 产物不完整/被替换） |
| sums 存在、哈希不符 | 拒装并删包 |
| sums 获取失败（非 404，全部候选） | 拒装 |

纯函数（sums 直链推导/文本解析）有离线单测：Windows `lsc_selftest` `testUpdateSha256Sums`，
Android `UpdateDownloaderSumsTest`。

## 2. 签名验证（已实现机制）

- **Windows**：`UpdateDownloader::verifyAuthenticode`（WinVerifyTrust，静默、离线吊销检查）。
  策略：**有签名必须有效**（无效/不受信任即拒装）；**未签名暂放行**并告警——当前发布即未签名。
  正式证书接入、首个签名版本发布后，应把策略收紧为「必须签名」（一行改动，届时另议）。
- **Android**：`UpdateInstaller.verifySigner` —— 待装 APK 的签名证书 SHA-256 指纹集合必须与
  本机已安装应用一致（`GET_SIGNING_CERTIFICATES`，minSdk 28 恒可用），且包名一致。
  这是**独立于下载镜像**的信任锚：镜像即使替换 APK 也过不了这一关。`UpdateFlow` 在安装前强制调用。

## 3. 启用 Windows Authenticode 签名（待用户决策）

需要一张代码签名证书（OV/EV 证书，或 Azure Trusted Signing 等云签名服务；自签证书不被
WinVerifyTrust 信任链接受，不能用于发布）。拿到 PFX 后：

1. 把 PFX 文件 base64：`[Convert]::ToBase64String([IO.File]::ReadAllBytes("cert.pfx"))`
2. 仓库 Settings → Secrets and variables → Actions 新增：
   - `WIN_SIGN_CERT_PFX_BASE64`：上一步的 base64 文本
   - `WIN_SIGN_PASSWORD`：PFX 密码
3. 之后 `windows-ci.yml` 自动用 signtool（SHA-256 + RFC3161 时间戳）签名
   `lanscreen.exe`、`lsc_vdd_helper.exe` 与安装包本体；未配置时跳过签名步骤，不影响构建。

注意：VDD 驱动包（`payload/driver`，第三方 MttVDD）自带证书链，不在本签名范围内；
驱动安装策略见 `scripts/prepare-driver-payload.ps1`。

## 4. 残余风险（如实记录）

- ghproxy 等第三方镜像同时代理 API/下载：恶意镜像可一致性篡改「产物 + sums」，或对 sums 返回 404
  迫使降级。Android 由签名证书锚兜底；Windows 在正式证书接入前只有哈希+大小（机会性篡改/截断可防，
  定向恶意镜像防不住）——这正是需要购买证书的原因。
- 时间戳服务（timestamp.digicert.com）不可达时 signtool 失败，CI 会报错而非产出无时间戳签名。
- RETRANSMIT/nonce 复用评估见 `shared-protocol/spec/protocol.md` §7.2 评估注记（未实施）。