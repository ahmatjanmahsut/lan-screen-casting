# Prepare installer\payload\driver for the NSIS package (idempotent).
# 下载上游 VDD 驱动（MIT）、导出签名证书链、下载 nefcon（MIT，用于创建 Root\MttVDD
# 设备节点；pnputil 只能把驱动装到已存在的设备上，不能创建根枚举设备）并生成 option.txt。
# 不再需要 WDK/devcon.exe，CI runner 与用户机都不装 WDK。
# Usage: powershell -ExecutionPolicy Bypass -File scripts\prepare-driver-payload.ps1
param(
  [string]$VddTag = '26.12.3',
  [string]$NefconTag = 'v1.21.1',
  [string]$Dest = 'windows-client\installer\payload\driver'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$destPath = Join-Path $root $Dest
New-Item -ItemType Directory -Force -Path $destPath | Out-Null
$tmp = Join-Path $env:TEMP ("lsc-vdd-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $tmp | Out-Null

# 旧脚本会把 WDK 的 devcon.exe 拷进来；清掉残留，避免继续打进安装包。
Remove-Item (Join-Path $destPath 'devcon.exe') -Force -ErrorAction SilentlyContinue

Write-Output "[1/5] downloading VirtualDisplayDriver-x64.Driver.Only.zip ($VddTag)"
$zip = Join-Path $tmp 'vdd.zip'
$url = "https://github.com/VirtualDrivers/Virtual-Display-Driver/releases/download/$VddTag/VirtualDisplayDriver-x64.Driver.Only.zip"
Invoke-WebRequest -Uri $url -OutFile $zip -UseBasicParsing
Expand-Archive -Path $zip -DestinationPath $tmp -Force

Copy-Item (Join-Path $tmp 'MttVDD.inf') $destPath -Force
Copy-Item (Join-Path $tmp 'MttVDD.cat') $destPath -Force
Copy-Item (Join-Path $tmp 'MttVDD.dll') $destPath -Force

Write-Output "[2/5] exporting catalog signing chain"
# 先清旧证书，避免上游证书链变化后残留同名旧文件被打进安装包。
Get-ChildItem $destPath -Filter 'cert-*.cer' -ErrorAction SilentlyContinue | Remove-Item -Force
$sig = Get-AuthenticodeSignature (Join-Path $destPath 'MttVDD.cat')
if ($sig.Status -ne 'Valid') { Write-Warning "catalog signature status: $($sig.Status)" }
$chain = New-Object System.Security.Cryptography.X509Certificates.X509Chain
$chain.ChainPolicy.RevocationMode = 'NoCheck'
[void]$chain.Build($sig.SignerCertificate)
foreach ($el in $chain.ChainElements) {
  $c = $el.Certificate
  $name = 'cert-' + ($c.Subject -replace '[^A-Za-z0-9]', '_') + '.cer'
  [System.IO.File]::WriteAllBytes((Join-Path $destPath $name), $c.Export('Cert'))
  Write-Output ("  " + $name)
}

Write-Output "[3/5] downloading nefcon ($NefconTag)"
$nefconVersion = $NefconTag.TrimStart('v')
$nefconZip = Join-Path $tmp 'nefcon.zip'
$nefconUrl = "https://github.com/nefarius/nefcon/releases/download/v$nefconVersion/nefcon_v$nefconVersion.zip"
Invoke-WebRequest -Uri $nefconUrl -OutFile $nefconZip -UseBasicParsing
Expand-Archive -Path $nefconZip -DestinationPath (Join-Path $tmp 'nefcon') -Force
$nefconc = Join-Path $tmp 'nefcon\x64\nefconc.exe'
if (-not (Test-Path $nefconc)) { throw "nefcon 压缩包里找不到 x64\nefconc.exe: $nefconZip" }
Copy-Item $nefconc $destPath -Force
# 固定版本校验：避免缓存/上游资产被替换后静默打进不同版本。
$nefconBanner = (& (Join-Path $destPath 'nefconc.exe') --version 2>&1 | Out-String)
if (-not $nefconBanner.Contains($nefconVersion)) {
  throw "nefcon 版本不符：期望 $nefconVersion，实际输出 [$nefconBanner]"
}
Write-Output ("  " + $nefconBanner.Trim())

# MIT 许可要求随二进制分发版权与许可声明。
Invoke-WebRequest -Uri "https://raw.githubusercontent.com/nefarius/nefcon/v$nefconVersion/LICENSE" `
  -OutFile (Join-Path $destPath 'nefcon-LICENSE.txt') -UseBasicParsing

Write-Output "[4/5] writing option.txt"
$modes = @('1','1920, 1080, 60','1920, 1080, 120','2560, 1440, 60','3840, 2160, 30','3840, 2160, 60','1280, 720, 60','1600, 900, 60')
Set-Content -Path (Join-Path $destPath 'option.txt') -Value ($modes -join "`r`n") -Encoding ASCII

Write-Output "[5/5] checking payload"
$required = @('MttVDD.inf', 'MttVDD.cat', 'MttVDD.dll', 'nefconc.exe', 'nefcon-LICENSE.txt', 'option.txt')
foreach ($f in $required) {
  if (-not (Test-Path (Join-Path $destPath $f))) { throw "驱动 payload 缺少 $f" }
}
# 证书文件名由 Subject 派生，数量随链变化；至少要有发布者 + 中间 + 根三张。
$certCount = (Get-ChildItem $destPath -Filter 'cert-*.cer').Count
if ($certCount -lt 3) { throw "证书链导出不完整：只找到 $certCount 张 cert-*.cer" }

Remove-Item $tmp -Recurse -Force -ErrorAction SilentlyContinue
Write-Output "DONE: $destPath"
Get-ChildItem $destPath | Select-Object Name, Length | Format-Table -AutoSize
