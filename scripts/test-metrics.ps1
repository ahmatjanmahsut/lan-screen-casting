# LanScreen perf sampling: GPU VideoEncode util / bandwidth / fps on both sides
param(
  [int]$Seconds = 8,
  [string]$Label = "test"
)

$log = "$env:APPDATA\LanScreen\logs\lanscreen.log"
$adb = "C:\Users\ahmatjan\android-platform-tools\adb.exe"
$tv = "192.168.100.178:5555"

$gpuSamples = @()
try {
  $samples = Get-Counter '\GPU Engine(*engtype_VideoEncode)\Utilization Percentage' -SampleInterval 1 -MaxSamples $Seconds -ErrorAction Stop
  foreach ($s in $samples) {
    $sum = ($s.CounterSamples | Measure-Object -Property CookedValue -Sum).Sum
    $gpuSamples += [double]$sum
  }
} catch { }

function ParseTx([string]$line) {
  if (-not $line) { return $null }
  $m = [regex]::Match($line, 'frames=(\d+).*bytes=(\d+).*fps=(\d+).*kbps=(\d+).*keyframe=(\d+)')
  if (-not $m.Success) { return $null }
  return @{ frames=[int]$m.Groups[1].Value; bytes=[long]$m.Groups[2].Value; key=[int]$m.Groups[5].Value }
}
function ParseRx([string]$line) {
  if (-not $line) { return $null }
  $m = [regex]::Match($line, 'pkts=(\d+).*bytes=(\d+).*decryptFail=(\d+).*frames=(\d+)')
  if (-not $m.Success) { return $null }
  return @{ pkts=[int]$m.Groups[1].Value; bytes=[long]$m.Groups[2].Value; fail=[int]$m.Groups[3].Value; frames=[int]$m.Groups[4].Value }
}

$before = Get-Content $log -Tail 600 -Encoding Default | Select-String 'lsc.tx: frames=' | Select-Object -Last 1
& $adb -s $tv logcat -d 2>$null | Out-File -Encoding utf8 "$env:TEMP\tv_rx.log"
$rxLines = Get-Content "$env:TEMP\tv_rx.log" -Encoding utf8 | Select-String 'lsc.rx: pkts='
$r0 = $rxLines | Select-Object -Last 1

Start-Sleep -Seconds $Seconds

$after = Get-Content $log -Tail 600 -Encoding Default | Select-String 'lsc.tx: frames=' | Select-Object -Last 1
& $adb -s $tv logcat -d 2>$null | Out-File -Encoding utf8 "$env:TEMP\tv_rx2.log"
$rxLines2 = Get-Content "$env:TEMP\tv_rx2.log" -Encoding utf8 | Select-String 'lsc.rx: pkts='
$r1 = $rxLines2 | Select-Object -Last 1

$gpuAvg = if ($gpuSamples.Count -gt 0) { [math]::Round(($gpuSamples | Measure-Object -Average).Average,1) } else { -1 }

"===== $Label ====="
"GPU_VideoEncode_util_pct: $gpuAvg"
$t0 = ParseTx $before; $t1 = ParseTx $after
if ($t0 -and $t1) {
  $df = $t1.frames - $t0.frames; $db = $t1.bytes - $t0.bytes
  $mbps = [math]::Round($db*8/1e6/$Seconds,2)
  $fps = [math]::Round($df/$Seconds,1)
  "server_frames_delta: $df"
  "server_mbps: $mbps"
  "server_fps: $fps"
  "server_keyframe_total_after: $($t1.key)"
}
$x0 = ParseRx $r0; $x1 = ParseRx $r1
if ($x0 -and $x1) {
  "tv_rx_pkts_delta: $($x1.pkts - $x0.pkts)"
  "tv_rx_frames_delta: $($x1.frames - $x0.frames)"
  "tv_decrypt_fail_total: $($x1.fail)"
}
