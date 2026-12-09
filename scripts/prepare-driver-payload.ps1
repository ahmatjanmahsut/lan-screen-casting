# Prepare installer\payload\driver for the NSIS package (idempotent).
# Downloads the upstream VDD driver release (MIT), exports its signing cert chain,
# copies devcon.exe from the installed WDK and writes option.txt.
# Usage: powershell -ExecutionPolicy Bypass -File scripts\prepare-driver-payload.ps1
param(
  [string]$VddTag = '26.12.3',
  [string]$Dest = 'windows-client\installer\payload\driver'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$destPath = Join-Path $root $Dest
New-Item -ItemType Directory -Force -Path $destPath | Out-Null
$tmp = Join-Path $env:TEMP ("lsc-vdd-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $tmp | Out-Null

Write-Output "[1/4] downloading VirtualDisplayDriver-x64.Driver.Only.zip ($VddTag)"
$zip = Join-Path $tmp 'vdd.zip'
$url = "https://github.com/VirtualDrivers/Virtual-Display-Driver/releases/download/$VddTag/VirtualDisplayDriver-x64.Driver.Only.zip"
Invoke-WebRequest -Uri $url -OutFile $zip -UseBasicParsing
Expand-Archive -Path $zip -DestinationPath $tmp -Force

Copy-Item (Join-Path $tmp 'MttVDD.inf') $destPath -Force
Copy-Item (Join-Path $tmp 'MttVDD.cat') $destPath -Force
Copy-Item (Join-Path $tmp 'MttVDD.dll') $destPath -Force

Write-Output "[2/4] exporting catalog signing chain"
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

Write-Output "[3/4] locating devcon.exe"
$devcon = Get-ChildItem 'C:\Program Files (x86)\Windows Kits\10\Tools' -Recurse -Filter devcon.exe -ErrorAction SilentlyContinue |
  Where-Object { $_.FullName -match '\\x64\\' } | Sort-Object FullName -Descending | Select-Object -First 1
if (-not $devcon) { throw 'devcon.exe not found; install the Windows Driver Kit (Tools) or copy it manually' }
Copy-Item $devcon.FullName $destPath -Force
Write-Output ("  " + $devcon.FullName)

Write-Output "[4/4] writing option.txt"
$modes = @('1','1920, 1080, 60','1920, 1080, 120','2560, 1440, 60','3840, 2160, 30','3840, 2160, 60','1280, 720, 60','1600, 900, 60')
Set-Content -Path (Join-Path $destPath 'option.txt') -Value ($modes -join "`r`n") -Encoding ASCII

Remove-Item $tmp -Recurse -Force -ErrorAction SilentlyContinue
Write-Output "DONE: $destPath"
Get-ChildItem $destPath | Select-Object Name, Length | Format-Table -AutoSize
