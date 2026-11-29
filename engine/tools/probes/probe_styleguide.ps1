# probe_styleguide.ps1 - UI Kit surface probe (docs/120).
#
# What it proves: the design-system specimen app actually launches and paints
# its component contract on the current theme.
#   1. an isolated server comes up,
#   2. agentctl launch_app styleguide creates a 1000x700 surface (pid/title
#      cross-check - never size alone),
#   3. the frame is not black/empty (> 5% non-black),
#   4. the accent token is painted (selectionBg swatches + accent buttons),
#   5. the surface carries real color variety (distinct colors >= 24) rather
#      than a single flat fill,
#   6. a crop + a full desktop shot are saved for the as-built record.
#
# Isolation: state/settings.json, state/media_index.json and uistall.log are
# backed up and restored. USERPROFILE is pointed at an empty temp home for the
# server spawn (drops default Pictures/Videos sources), then restored.
# ASCII-only for PS 5.1. Poll-only; no fixed settle sleeps.
$ErrorActionPreference = "Continue"
$script:fail = 0
$script:skip = 0

function Check([string]$name, [bool]$ok, [string]$detail) {
    if ($ok) { Write-Host ("PASS: " + $name + " -- " + $detail) }
    else { $script:fail++; Write-Host ("FAIL: " + $name + " -- " + $detail) }
}

$exe = "I:\progwork\JKENGINE\engine\build\jkdesktop.exe"
$root = Split-Path $exe
$stateDir = Join-Path $root "state"
$settingsPath = Join-Path $stateDir "settings.json"
$snapPath = Join-Path $stateDir "media_index.json"
$uiLogPath = Join-Path $root "uistall.log"
$shotDir = "I:\progwork\JKENGINE\.superpowers\sdd\2026-11-28-media-index-gallery-v1\shots"
New-Item -ItemType Directory -Force -Path $shotDir | Out-Null
$stamp = [string]$PID

$settingsBak = Join-Path $env:TEMP ("sg_settings_" + $stamp + ".json")
$snapBak = Join-Path $env:TEMP ("sg_snapshot_" + $stamp + ".json")
$uiLogBak = Join-Path $env:TEMP ("sg_uistall_" + $stamp + ".log")
$hadSettings = Test-Path $settingsPath
if ($hadSettings) { Copy-Item $settingsPath $settingsBak -Force }
$hadSnap = Test-Path $snapPath
if ($hadSnap) { Copy-Item $snapPath $snapBak -Force }
$hadUiLog = Test-Path $uiLogPath
if ($hadUiLog) { Copy-Item $uiLogPath $uiLogBak -Force }

$tmpHome = Join-Path $env:TEMP ("sg_home_" + $stamp)
New-Item -ItemType Directory -Force -Path $tmpHome | Out-Null

function Invoke-Agentctl([string]$json) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $exe
    $psi.Arguments = 'agentctl "' + ($json -replace '"', '\"') + '"'
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true
    $psi.StandardOutputEncoding = New-Object System.Text.UTF8Encoding($false)
    $psi.StandardErrorEncoding = New-Object System.Text.UTF8Encoding($false)
    $p = [System.Diagnostics.Process]::Start($psi)
    $outTask = $p.StandardOutput.ReadToEndAsync()
    $errTask = $p.StandardError.ReadToEndAsync()
    if (-not $p.WaitForExit(15000)) {
        try { $p.Kill() } catch {}
        try { $p.WaitForExit(2000) | Out-Null } catch {}
        return "<agentctl-timeout>"
    }
    $out = $outTask.Result
    if ($out -eq $null) { $out = "" }
    $err = $errTask.Result
    if ($err -ne $null) { [void]$err.Length }  # drain stderr
    return ($out -replace '(?m)^\[theme\][^\r\n]*[\r\n]*', '')
}
function Get-JkPids {
    $out = @()
    foreach ($p in @(Get-Process jkdesktop -ErrorAction SilentlyContinue)) {
        try { $out += $p.Id } catch {}
    }
    return $out
}

Add-Type -AssemblyName System.Drawing
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public class SgWin {
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint flags);
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
    [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
    [DllImport("user32.dll")] public static extern void mouse_event(uint f, uint dx, uint dy, int data, UIntPtr extra);
    public struct RECT { public int L, T, R, B; }
    public struct POINT { public int X, Y; }
}
"@
# PS5.1 is DPI-unaware by default - GetClientRect/ClientToScreen then report
# virtualized pixels while CopyFromScreen uses physical pixels (120% rig).
[SgWin]::SetProcessDPIAware() | Out-Null
$script:srvHwnd = [IntPtr]::Zero
$script:scale = 1.0
$script:ox = 0.0
$script:oy = 0.0

function Find-ServerWindow {
    if ($script:serverProc -eq $null) { return $false }
    $script:serverProc.Refresh()
    $h = $script:serverProc.MainWindowHandle
    if ($h -eq 0) { return $false }
    $script:srvHwnd = [IntPtr]$h
    [SgWin]::SetWindowPos($script:srvHwnd, [IntPtr](-1), 0, 0, 0, 0, 0x0003) | Out-Null
    $cr = New-Object SgWin+RECT
    [SgWin]::GetClientRect($script:srvHwnd, [ref]$cr) | Out-Null
    $pt = New-Object SgWin+POINT
    $pt.X = 0; $pt.Y = 0
    [SgWin]::ClientToScreen($script:srvHwnd, [ref]$pt) | Out-Null
    $cw = $cr.R - $cr.L
    if ($cw -le 0) { return $false }
    $script:scale = $cw / 1280.0
    $script:ox = $pt.X
    $script:oy = $pt.Y
    return $true
}
function Capture-Region([int]$x, [int]$y, [int]$w, [int]$h, [string]$path) {
    if ($w -lt 8 -or $h -lt 8) { return $null }
    $sx = [int][math]::Round($script:ox + $x * $script:scale)
    $sy = [int][math]::Round($script:oy + $y * $script:scale)
    $pw = [int][math]::Round($w * $script:scale)
    $ph = [int][math]::Round($h * $script:scale)
    $bmp = New-Object System.Drawing.Bitmap $pw, $ph
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen($sx, $sy, 0, 0, (New-Object System.Drawing.Size $pw, $ph))
    $g.Dispose()
    $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Png) | Out-Null
    return $bmp
}
# Measured stats: non-black ratio, accent-token pixels (selectionBg family:
# #0078D4 for dark/light, navy for classic), and a coarse distinct-color count.
function Analyze-Bitmap($bmp) {
    $rect = New-Object System.Drawing.Rectangle 0, 0, $bmp.Width, $bmp.Height
    $bd = $bmp.LockBits($rect, [System.Drawing.Imaging.ImageLockMode]::ReadOnly,
        [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $bytes = New-Object byte[] ($bd.Stride * $bd.Height)
    [System.Runtime.InteropServices.Marshal]::Copy($bd.Scan0, $bytes, 0, $bytes.Length)
    $bmp.UnlockBits($bd)
    $nonBlack = 0
    $total = 0
    $accent = 0
    $colors = @{}
    for ($y = 0; $y -lt $bmp.Height; $y += 2) {
        $row = $y * $bd.Stride
        for ($x = 0; $x -lt $bmp.Width; $x += 2) {
            $i = $row + $x * 4
            $b = $bytes[$i]; $g = $bytes[$i + 1]; $r = $bytes[$i + 2]
            $total++
            if ($r -gt 12 -or $g -gt 12 -or $b -gt 12) { $nonBlack++ }
            # #0078D4 (0,120,212) and navy (0,0,128) accent families.
            if ($b -ge 110 -and $r -le 40 -and $g -le 140) { $accent++ }
            $key = (($r -shr 5) -shl 10) -bor (($g -shr 5) -shl 5) -bor ($b -shr 5)
            $colors[$key] = 1
        }
    }
    $ratio = 0.0
    if ($total -gt 0) { $ratio = $nonBlack / $total }
    return @{ nonBlack = $ratio; accent = $accent; colors = $colors.Count }
}

# --- lifecycle --------------------------------------------------------------
$script:serverProc = $null
$script:startedServer = $false
$script:prePids = @()
$script:ourExtraPids = @()
$script:oldProfile = $env:USERPROFILE

function Cleanup {
    foreach ($id in $script:ourExtraPids) {
        try { Stop-Process -Id $id -Force -ErrorAction Stop } catch {}
    }
    if ($script:serverProc -ne $null -and $script:startedServer) {
        try { $script:serverProc.Kill() } catch {}
        try { $script:serverProc.WaitForExit(5000) | Out-Null } catch {}
    }
    if ($hadSettings) { Copy-Item $settingsBak $settingsPath -Force -ErrorAction SilentlyContinue }
    else { Remove-Item $settingsPath -Force -ErrorAction SilentlyContinue }
    if ($hadSnap) { Copy-Item $snapBak $snapPath -Force -ErrorAction SilentlyContinue }
    else { Remove-Item $snapPath -Force -ErrorAction SilentlyContinue }
    if ($hadUiLog) { Copy-Item $uiLogBak $uiLogPath -Force -ErrorAction SilentlyContinue }
    else { Remove-Item $uiLogPath -Force -ErrorAction SilentlyContinue }
    Remove-Item $settingsBak, $snapBak, $uiLogBak -Force -ErrorAction SilentlyContinue
    if ($script:oldProfile -ne $null) { $env:USERPROFILE = $script:oldProfile }
    Remove-Item $tmpHome -Recurse -Force -ErrorAction SilentlyContinue
}

try {
    $script:prePids = @(Get-Process jkdesktop -ErrorAction SilentlyContinue | ForEach-Object { $_.Id })
    foreach ($id in $script:prePids) {
        try { Stop-Process -Id $id -Force -ErrorAction Stop } catch {}
    }
    $swKill = [System.Diagnostics.Stopwatch]::StartNew()
    while ($swKill.ElapsedMilliseconds -lt 3000) {
        $alive = @(Get-Process jkdesktop -ErrorAction SilentlyContinue |
            ForEach-Object { $_.Id } | Where-Object { $script:prePids -contains $_ })
        if ($alive.Count -eq 0) { break }
        Start-Sleep -Milliseconds 100
    }
    $ping = Invoke-Agentctl '{"tool":"ping","args":{}}'
    if ($ping -match '"ok"\s*:\s*true') {
        Check "setup-no-foreign-server" $false "an existing server answers ping; stop it and re-run"
        throw "foreign server"
    }
    [IO.File]::WriteAllText($settingsPath, "{}", (New-Object System.Text.UTF8Encoding($false)))
    $env:USERPROFILE = $tmpHome
    $script:serverProc = Start-Process -FilePath $exe -ArgumentList "--server" `
        -WorkingDirectory $root -PassThru
    $script:startedServer = $true
    $env:USERPROFILE = $script:oldProfile
    $up = $false
    $swUp = [System.Diagnostics.Stopwatch]::StartNew()
    while ($swUp.ElapsedMilliseconds -lt 20000) {
        $ping = Invoke-Agentctl '{"tool":"ping","args":{}}'
        if ($ping -match '"ok"\s*:\s*true') { $up = $true; break }
        Start-Sleep -Milliseconds 200
    }
    Check "setup-server-up" $up "wait 20s"
    if (-not $up) { throw "server did not come up" }

    # --- launch the UI Kit and wait for the 1000x700 surface ----------------
    $launchPidsBefore = Get-JkPids
    Invoke-Agentctl '{"tool":"launch_app","args":{"app":"styleguide"}}' | Out-Null
    # "UI " + U+D0A4 + U+D2B8 = "UI 키트" (ASCII-only source; same idiom as the
    # gallery probe's Korean title construction).
    $sgTitle = "UI " + [string][char]0xD0A4 + [string][char]0xD2B8
    $gx = 0; $gy = 0; $gw = 0; $gh = 0
    $sgPid = 0
    $sgUp = $false
    $swG = [System.Diagnostics.Stopwatch]::StartNew()
    while ($swG.ElapsedMilliseconds -lt 20000) {
        $lw = Invoke-Agentctl '{"tool":"list_windows","args":{}}'
        $launchNewPids = @(Get-JkPids | Where-Object {
            -not ($launchPidsBefore -contains $_) -and $_ -ne $script:serverProc.Id })
        $ms = [regex]::Matches($lw, '"pid":(\d+),"x":(-?\d+),"y":(-?\d+),"w":(\d+),"h":(\d+)')
        foreach ($m in $ms) {
            $wpid = [int]$m.Groups[1].Value
            $w = [int]$m.Groups[4].Value; $h = [int]$m.Groups[5].Value
            $titleMatch = ($lw.Contains('"title":"' + $sgTitle + '"'))
            if ($w -eq 1000 -and $h -eq 660 -and
                (($launchNewPids -contains $wpid) -or $titleMatch)) {
                $gx = [int]$m.Groups[2].Value; $gy = [int]$m.Groups[3].Value
                $gw = $w; $gh = $h
                $sgPid = $wpid
                $sgUp = $true
                break
            }
        }
        if ($sgUp) { break }
        Start-Sleep -Milliseconds 200
    }
    Check "1-styleguide-1000x660" $sgUp `
        ("rect=" + $gx + "," + $gy + " " + $gw + "x" + $gh + " pid=" + $sgPid + " (pid/title cross-check)")
    foreach ($id in @(Get-JkPids)) {
        if (-not ($script:prePids -contains $id) -and $id -ne $script:serverProc.Id) {
            $script:ourExtraPids += $id
        }
    }

    # --- poll capture until the accent token is painted --------------------
    $analysis = $null
    $cropPath = Join-Path $shotDir ("styleguide_" + $stamp + ".png")
    $fullPath = Join-Path $shotDir ("styleguide_desktop_" + $stamp + ".png")
    $swCap = [System.Diagnostics.Stopwatch]::StartNew()
    while ($swCap.ElapsedMilliseconds -lt 15000) {
        if (-not (Find-ServerWindow)) { Start-Sleep -Milliseconds 200; continue }
        $bmp = Capture-Region $gx $gy $gw $gh $cropPath
        if ($bmp -ne $null) {
            $analysis = Analyze-Bitmap $bmp
            $bmp.Dispose()
            if ($analysis.accent -ge 200 -and $analysis.colors -ge 24) { break }
        }
        Start-Sleep -Milliseconds 250
    }
    if (Find-ServerWindow) {
        $cr = New-Object SgWin+RECT
        [SgWin]::GetClientRect($script:srvHwnd, [ref]$cr) | Out-Null
        $cwLogical = [int][math]::Round(($cr.R - $cr.L) / $script:scale)
        $chLogical = [int][math]::Round(($cr.B - $cr.T) / $script:scale)
        $full = Capture-Region 0 0 $cwLogical $chLogical $fullPath
        if ($full -ne $null) { $full.Dispose() }
    }
    if ($analysis -eq $null) {
        Check "2-render-nonblack" $false "no frame captured"
        Check "3-accent-token" $false "no frame captured"
    } else {
        Check "2-render-nonblack" ($analysis.nonBlack -gt 0.05) `
            ("non-black=" + [math]::Round($analysis.nonBlack * 100, 1) + "% (crop " + $cropPath + ")")
        Check "3-accent-token" ($analysis.accent -ge 200) `
            ("accent px=" + $analysis.accent + " (selectionBg swatches + accent buttons)")
        Check "4-color-variety" ($analysis.colors -ge 24) `
            ("distinct colors=" + $analysis.colors + " (>=24)")
    }

    # --- scrolled capture ---------------------------------------------------
    # The kit's lower half (empty state, banners, chrome/taskbar/cell mocks,
    # contrast audit, rules) sits below the fold. Focus the surface, wheel
    # down, capture again. The accent-pixel count must DROP (top swatches
    # scrolled out) - an identical frame would mean the wheel never landed.
    if ($sgUp -and (Find-ServerWindow)) {
        $cx = [int][math]::Round($script:ox + ($gx + $gw / 2.0) * $script:scale)
        $cy = [int][math]::Round($script:oy + ($gy + $gh / 2.0) * $script:scale)
        [SgWin]::SetCursorPos($cx, $cy) | Out-Null
        [SgWin]::mouse_event(0x0002, 0, 0, 0, [UIntPtr]::Zero)  # left down
        Start-Sleep -Milliseconds 90
        [SgWin]::mouse_event(0x0004, 0, 0, 0, [UIntPtr]::Zero)  # left up
        Start-Sleep -Milliseconds 150
        for ($i = 0; $i -lt 10; $i++) {
            [SgWin]::mouse_event(0x0800, 0, 0, -120, [UIntPtr]::Zero)
            Start-Sleep -Milliseconds 60
        }
        $scrollPath = Join-Path $shotDir ("styleguide_scrolled_" + $stamp + ".png")
        $bmp2 = Capture-Region $gx $gy $gw $gh $scrollPath
        if ($bmp2 -ne $null) {
            $a2 = Analyze-Bitmap $bmp2
            $bmp2.Dispose()
            $delta = 0
            if ($analysis -ne $null) { $delta = [math]::Abs($a2.accent - $analysis.accent) }
            Check "5-scrolled-frame" ($a2.nonBlack -gt 0.05 -and $delta -gt 100) `
                ("non-black=" + [math]::Round($a2.nonBlack * 100, 1) + "% accent px=" + $a2.accent +
                 " (top=" + $analysis.accent + ", delta=" + $delta + ", " + $scrollPath + ")")
        } else {
            Check "5-scrolled-frame" $false "no scrolled frame captured"
        }
    } else {
        Check "5-scrolled-frame" $false "surface lost before scroll capture"
    }
    Write-Host ("crop=" + $cropPath)
    Write-Host ("desktop=" + $fullPath)
}
finally {
    Cleanup
}

Write-Host ("RESULT: " + $script:fail + " failure(s), " + $script:skip + " skip(s)")
if ($script:fail -gt 0) { exit 1 }
exit 0
