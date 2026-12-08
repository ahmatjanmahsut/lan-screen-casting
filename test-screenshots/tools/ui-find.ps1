param([string]$Path, [string]$Needle)
$x = [System.IO.File]::ReadAllText($Path, [System.Text.Encoding]::UTF8)
$m = [regex]::Matches($x, '<node[^>]*>')
$hit = 0
foreach ($n in $m) {
    if ($n.Value -like "*$Needle*") { $hit++; Write-Output $n.Value }
}
if ($hit -eq 0) { Write-Output "NO_MATCH for '$Needle'" } else { Write-Output "HITS=$hit" }
