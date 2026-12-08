param([string]$Path)
$x = [System.IO.File]::ReadAllText($Path, [System.Text.Encoding]::UTF8)
$m = [regex]::Matches($x, '<node[^>]*>')
foreach ($n in $m) {
    $s = $n.Value
    $t = [regex]::Match($s, 'text="([^"]*)"').Groups[1].Value
    $b = [regex]::Match($s, 'bounds="([^"]*)"').Groups[1].Value
    $r = [regex]::Match($s, 'resource-id="([^"]*)"').Groups[1].Value
    $c = [regex]::Match($s, 'clickable="([^"]*)"').Groups[1].Value
    if ($t -ne "" -or $r -ne "") {
        Write-Output ("TEXT='" + $t + "' ID='" + $r + "' CLICK=" + $c + " BOUNDS=" + $b)
    }
}
