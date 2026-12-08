param([string]$Path)
$x = Get-Content -Raw -LiteralPath $Path
$m = [regex]::Matches($x, '(?:text|content-desc)="([^"]+)"')
$seen = @{}
foreach ($i in $m) {
    $v = $i.Groups[1].Value
    if (-not $seen.ContainsKey($v)) { $seen[$v] = 1 }
}
foreach ($k in $seen.Keys) { Write-Output $k }
