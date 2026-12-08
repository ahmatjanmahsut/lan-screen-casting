param([string]$Path, [string]$Needle)
$x = Get-Content -Raw -LiteralPath $Path
$m = [regex]::Matches($x, '<node[^>]*>')
$hit = 0
foreach ($n in $m) {
    $s = $n.Value
    if ($s -match [regex]::Escape($Needle)) {
        $hit++
        Write-Output ("MATCH " + $s)
    }
}
if ($hit -eq 0) { Write-Output "NO_MATCH for '$Needle'" } else { Write-Output "HITS=$hit" }
