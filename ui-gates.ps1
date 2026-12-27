$ErrorActionPreference = 'Stop'
# Daylight v3：根目录取脚本所在仓库根（不再硬编码旧机器路径）
$root = $PSScriptRoot
$res  = Join-Path $root 'android-tv-client\app\src\main\res'
$win  = Join-Path $root 'windows-client\src'
$man  = Join-Path $root 'android-tv-client\app\src\main\AndroidManifest.xml'
$gradle = Join-Path $root 'android-tv-client\app\build.gradle.kts'

function Show($id, $desc, $hits, $expect) {
    $n = @($hits).Count
    $verdict = if ($expect -eq 0) { if ($n -eq 0) { 'PASS' } else { 'FAIL' } } else { if ($n -eq $expect) { 'PASS' } else { 'FAIL' } }
    Write-Output ("[{0}] {1} -> hits={2} expect={3} => {4}" -f $id, $desc, $n, $expect, $verdict)
    @($hits) | Select-Object -First 5 | ForEach-Object { Write-Output ("      " + $_) }
}

# G1 raw color literals in Android res (semantic definition files exempt)
$g1 = @(Get-ChildItem $res -Recurse -Include *.xml | Where-Object { $_.FullName -notmatch '\\values(-night)?\\colors\.xml$' } |
        Select-String -Pattern '#[0-9A-Fa-f]{3,8}\b|rgba?\(' | ForEach-Object { "{0}:{1}: {2}" -f (Split-Path $_.Path -Leaf), $_.LineNumber, $_.Line.Trim() })
Show 'G1' 'raw color literals in res (excl. colors.xml)' $g1 0

# G2 raw dp/sp in layouts (0dp weight syntax exempt)
$g2 = @(Get-ChildItem (Join-Path $res 'layout') -Filter *.xml -ErrorAction SilentlyContinue |
        Select-String -Pattern '="\d+(\.\d+)?(dp|sp|dip)"' | Where-Object { $_.Line -notmatch '="(0dp|0dip)"' } |
        ForEach-Object { "{0}:{1}: {2}" -f (Split-Path $_.Path -Leaf), $_.LineNumber, $_.Line.Trim() })
Show 'G2' 'raw dp/sp in layout (0dp exempt)' $g2 0

# G3 banned purple literals / attributes / dynamic color
$purple = '#6200EE|#3700B3|#BB86FC|#CF6679|@color/purple_|colorPrimaryVariant|DynamicColors'
$g3 = @(Get-ChildItem $res -Recurse -Include *.xml | Select-String -Pattern $purple |
        ForEach-Object { "{0}:{1}: {2}" -f (Split-Path $_.Path -Leaf), $_.LineNumber, $_.Line.Trim() })
Show 'G3' 'banned purple literals/attrs/DynamicColors' $g3 0

function Hue([string]$hex) {
    $h = $hex.TrimStart('#'); $r=[Convert]::ToInt32($h.Substring(0,2),16)/255.0
    $g=[Convert]::ToInt32($h.Substring(2,2),16)/255.0; $b=[Convert]::ToInt32($h.Substring(4,2),16)/255.0
    $max=[Math]::Max($r,[Math]::Max($g,$b)); $min=[Math]::Min($r,[Math]::Min($g,$b)); $d=$max-$min
    if ($d -eq 0) { return 0 }
    $hue = if ($max -eq $r) { 60*((($g-$b)/$d) % 6) } elseif ($max -eq $g) { 60*((($b-$r)/$d)+2) } else { 60*((($r-$g)/$d)+4) }
    if ($hue -lt 0) { $hue += 360 }
    return [Math]::Round($hue,1)
}
$g3b = @(); $lightColors = Join-Path $res 'values\colors.xml'
if (Test-Path $lightColors) {
    foreach ($m in [regex]::Matches((Get-Content $lightColors -Raw), '#([0-9A-Fa-f]{6})')) {
        $hue = Hue ('#' + $m.Groups[1].Value)
        if ($hue -ge 260 -and $hue -le 320) { $g3b += ("colors.xml #{0} hue={1}" -f $m.Groups[1].Value, $hue) }
    }
}
Show 'G3b' 'hex in purple hue band 260-320' $g3b 0

# G4/G5 forbidden containers
$g4 = @(Get-ChildItem $res -Recurse -Include *.xml | Select-String -Pattern '<ListView|android\.widget\.ListView' |
        ForEach-Object { "{0}:{1}" -f (Split-Path $_.Path -Leaf), $_.LineNumber })
Show 'G4' 'ListView usage' $g4 0
$g5 = @(Get-ChildItem $res -Recurse -Include *.xml | Select-String -Pattern 'HorizontalScrollView' |
        ForEach-Object { "{0}:{1}" -f (Split-Path $_.Path -Leaf), $_.LineNumber })
Show 'G5' 'HorizontalScrollView usage' $g5 0

# G6 light/dark semantic key set equality (v3: 23 keys both)
$nightColors = Join-Path $res 'values-night\colors.xml'
if ((Test-Path $lightColors) -and (Test-Path $nightColors)) {
    $l = @([regex]::Matches((Get-Content $lightColors -Raw), '<color name="([^"]+)"') | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
    $d = @([regex]::Matches((Get-Content $nightColors -Raw), '<color name="([^"]+)"') | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
    $diff = @($l | Where-Object { $d -notcontains $_ }) + @($d | Where-Object { $l -notcontains $_ })
    Show 'G6' ("light/dark key diff (L={0} D={1}, expect equal sets)" -f $l.Count,$d.Count) $diff 0
} else {
    Write-Output '[G6] light/dark key set equality -> values-night\colors.xml MISSING => FAIL'
}

# G7 configChanges must appear exactly once (PlaybackActivity)
$g7 = @(Select-String -Path $man -Pattern 'configChanges' | ForEach-Object { "Manifest:{0}" -f $_.LineNumber })
Show 'G7' 'configChanges declarations' $g7 1

# G8 icon resources must match the allowlist (Daylight v3 set)
$allow = @('ic_device_tv','ic_device_phone','ic_device_tablet','ic_device_pc','ic_nav_devices','ic_nav_playback','ic_nav_settings',
           'ic_quality','ic_layout','ic_diagnostics','ic_scan','ic_scan_ring','ic_refresh','ic_back','ic_check','ic_close','ic_warn','ic_error',
           'ic_info','ic_delete','ic_copy','ic_power','ic_volume','ic_keyboard','ic_mouse','ic_more','ic_chevron_right','ic_cast_receiver',
           'ic_window_min','ic_window_max','ic_window_close','ic_empty_devices','ic_empty_search','ic_launcher','ic_launcher_bg','ic_launcher_fg','app_banner',
           'bg_button','bg_button_secondary','bg_button_danger','bg_card','bg_card_focused','bg_row_focused','bg_code_box','bg_glass','bg_glass_solid',
           'bg_block','bg_dialog','bg_osd','bg_avatar','bg_nav_bar','bg_nav_item','bg_rail_selected','bg_tab_selected',
           'bg_segment_active','bg_segment_idle','switch_track','switch_thumb','status_dot',
           'setting_row_separator','rail_right_separator','tab_top_separator')
$g8 = @(); Get-ChildItem (Join-Path $res 'drawable') -Filter *.xml -ErrorAction SilentlyContinue |
    ForEach-Object { if ($allow -notcontains $_.BaseName) { $g8 += $_.Name } }
Show 'G8' 'drawable not in icon allowlist' $g8 0

# G9 animation duration literal > 250ms (animation APIs only; Motion.kt exempt:
# it carries infinite-loop process indicators (scan spinner), not transitions —
# same exemption pattern as G11 for Theme.cpp)
$animPat = 'setDuration\(\s*(\d+)|android:duration="(\d+)"|Duration\s*=\s*(\d+)|duration\s*:\s*(\d+)'
$g9 = @()
Get-ChildItem $root -Recurse -Include *.kt,*.xml,*.cpp -ErrorAction SilentlyContinue |
    Where-Object { $_.FullName -notmatch '\\(build|vcpkg_installed|_dl|_run|_probe)\\' -and $_.Name -ne 'Motion.kt' } | ForEach-Object {
        $raw = Get-Content $_.FullName -Raw -ErrorAction SilentlyContinue
        if ($null -eq $raw) { return }
        foreach ($m in [regex]::Matches($raw, $animPat)) {
            foreach ($idx in 1..4) {
                if ($m.Groups[$idx].Success -and [int]$m.Groups[$idx].Value -gt 250) { $g9 += ("{0}: {1}" -f $_.Name, $m.Value) }
            }
        }
    }
Show 'G9' 'animation duration >250ms' $g9 0

# G10 TV layouts must not contain touch-only widgets
$g10 = @(); Get-ChildItem (Join-Path $res 'layout') -Filter *_tv.xml -ErrorAction SilentlyContinue |
    Select-String -Pattern '<SeekBar|<Slider|<ViewPager|<HorizontalScrollView' |
    ForEach-Object { "{0}:{1}" -f (Split-Path $_.Path -Leaf), $_.LineNumber }
Show 'G10' 'touch-only widgets in *_tv.xml' $g10 0

# G11 Windows raw color literals (Theme implementation exempt)
if (Test-Path $win) {
    $g11 = @(Get-ChildItem $win -Recurse -Include *.cpp,*.h | Where-Object { $_.Name -notmatch '^Theme\.(cpp|h)$' } |
            Select-String -Pattern '#[0-9A-Fa-f]{3,8}\b|rgba?\(' |
            ForEach-Object { "{0}:{1}: {2}" -f $_.Name, $_.LineNumber, $_.Line.Trim() })
    Show 'G11' 'raw color literals in Windows sources' $g11 0
} else {
    Write-Output '[G11] windows-client\src not present (out of scope for Android ask)'
}

# G12 layout form variants
$badDirs = @(Get-ChildItem $res -Directory | Where-Object { $_.Name -match '^layout-' } | ForEach-Object { $_.Name })
Show 'G12a' 'layout-* qualifier dirs' $badDirs 0
$missing = @()
foreach ($p in @('page_devices','page_pairing','page_playback','page_quality','page_settings','item_device')) {
    foreach ($f in @('compact','rail','tv')) {
        if (-not (Test-Path (Join-Path (Join-Path $res 'layout') ("{0}_{1}.xml" -f $p,$f)))) { $missing += ("{0}_{1}.xml" -f $p,$f) }
    }
}
Show 'G12b' 'missing <page>_<form>.xml variants' $missing 0

# G13 dimens buckets and tv_ prefix isolation
foreach ($d in @('values-w600dp','values-w840dp','values-television')) {
    $fp = Join-Path (Join-Path $res $d) 'dimens.xml'
    $state = 'MISSING'; if (Test-Path $fp) { $state = 'present' }
    Write-Output ("[G13a] {0}\dimens.xml -> {1}" -f $d, $state)
}
$badTvKeys = @()
foreach ($d in @('values-w600dp','values-w840dp')) {
    $fp = Join-Path (Join-Path $res $d) 'dimens.xml'
    if (Test-Path $fp) {
        foreach ($m in [regex]::Matches((Get-Content $fp -Raw), '<dimen name="(tv_[^"]+)"')) { $badTvKeys += ("{0}: {1}" -f $d, $m.Groups[1].Value) }
    }
}
Show 'G13b' 'tv_* keys inside size buckets' $badTvKeys 0

# G14 TV forces LIGHT mode (Daylight v3: TV no longer forced dark; exactly 1 MODE_NIGHT_NO,
# and no MODE_NIGHT_YES anywhere — phone/tablet still follow system via DayNight theme)
$g14 = @(Get-ChildItem $root -Recurse -Include *.kt -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -notmatch '\\(build|vcpkg_installed|_dl|_run|_probe)\\' } |
        Select-String -Pattern 'MODE_NIGHT_NO\b' | ForEach-Object { "{0}:{1}" -f $_.Name, $_.LineNumber })
Show 'G14' 'MODE_NIGHT_NO declarations (expect exactly 1)' $g14 1
$g14b = @(Get-ChildItem $root -Recurse -Include *.kt -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -notmatch '\\(build|vcpkg_installed|_dl|_run|_probe)\\' } |
        Select-String -Pattern 'MODE_NIGHT_YES' | ForEach-Object { "{0}:{1}" -f $_.Name, $_.LineNumber })
Show 'G14b' 'MODE_NIGHT_YES declarations (expect 0, v3 removed TV forced dark)' $g14b 0

# G15 press-scale ban
$g15 = @(Get-ChildItem $root -Recurse -Include *.kt,*.cpp,*.xml -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -notmatch '\\(build|vcpkg_installed|_dl|_run|_probe)\\' } |
        Select-String -Pattern 'setScale\(\s*0\.98|scaleX="0\.98"|scaleY="0\.98"' |
        ForEach-Object { "{0}:{1}" -f $_.Name, $_.LineNumber })
Show 'G15' 'press-scale 0.98 usage' $g15 0

# G16 required UI dependencies
$g16 = @()
if (Test-Path $gradle) {
    $txt = Get-Content $gradle -Raw
    foreach ($dep in @('com.google.android.material:material','androidx.recyclerview:recyclerview')) {
        if ($txt -notmatch [regex]::Escape($dep)) { $g16 += ("missing dependency: {0}" -f $dep) }
    }
}
Show 'G16' 'missing Gradle UI dependencies' $g16 0

# G17 unitless float dimens (tv_scale_*) must NOT be read via getDimension/getDimensionPixelSize
# (Resources.getDimension throws NotFoundException on TYPE_FLOAT — TV 1.3.0 launch-crash regression;
#  read them via Resources.getValue + TypedValue.float, see TvFocus.scaleOf)
$g17 = @(Get-ChildItem $root -Recurse -Include *.kt -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -notmatch '\\(build|vcpkg_installed|_dl|_run|_probe)\\' } |
        Select-String -Pattern 'getDimension(PixelSize)?\(\s*R\.dimen\.tv_scale' |
        ForEach-Object { "{0}:{1}" -f $_.Name, $_.LineNumber })
Show 'G17' 'getDimension on unitless tv_scale_* dimens' $g17 0

# X3 text with fixed dp height
$x3 = @()
Get-ChildItem (Join-Path $res 'layout') -Filter *.xml | ForEach-Object {
    $raw = Get-Content $_.FullName -Raw -Encoding UTF8
    foreach ($m in [regex]::Matches($raw, '<([A-Za-z][A-Za-z0-9\.]*)(\s[^>]*?)/?>')) {
        $tag = $m.Groups[1].Value; $attrs = $m.Groups[2].Value
        $h = [regex]::Match($attrs, 'android:layout_height\s*=\s*"(\d+)dp"')
        if ($attrs -match 'android:text\s*=' -and $h.Success -and [int]$h.Groups[1].Value -gt 0 -and
            $tag -notmatch '^(Button|MaterialButton|ImageButton|PillView|CheckBox|Switch|SwitchCompat)$') {
            $x3 += ("{0}: <{1}> text with fixed height {2}dp" -f $_.Name, $tag, $h.Groups[1].Value)
        }
    }
}
Show 'X3' 'text with fixed dp height' $x3 0

# X5 TV variant @dimen isolation
$tvDimens = Join-Path $res 'values-television\dimens.xml'
$tvKeys = @()
if (Test-Path $tvDimens) {
    $tvKeys = @([regex]::Matches((Get-Content $tvDimens -Raw), '<dimen name="(tv_[^"]+)"') | ForEach-Object { $_.Groups[1].Value })
}
$x5 = @()
Get-ChildItem (Join-Path $res 'layout') -Filter *_tv.xml | ForEach-Object {
    foreach ($m in [regex]::Matches((Get-Content $_.FullName -Raw), '@dimen/([a-z_0-9]+)')) {
        $k = $m.Groups[1].Value
        if ($k -notmatch '^tv_') { $x5 += ("PREFIX {0} @dimen/{1}" -f $_.Name, $k) }
        elseif ($tvKeys -notcontains $k) { $x5 += ("UNDEFINED {0} @dimen/{1}" -f $_.Name, $k) }
    }
}
Show 'X5' 'tv variant dimen isolation' $x5 0
