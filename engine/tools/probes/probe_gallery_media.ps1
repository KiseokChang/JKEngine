# probe_gallery_media.ps1 - gallery end-to-end render check (spec
# 2026-11-28-media-index-gallery-v1, task 10). ASCII-only PS5.1, UTF-8 BOM,
# poll-only (no fixed settle sleeps).
#
# What it proves: the gallery renders the server media index through its
# query/thumbnail path (v1 is fed by the index; it does not walk folders).
#   1. a registered source with 5 known solid-color PNGs (3 different local
#      days) is listed by the index (files created through the watcher path).
#   2. agentctl launch_app gallery creates a 720x560 surface (spec section 13.1),
#      cross-checked with the freshly spawned client pid or its title.
#   3. the rendered gallery window contains at least 3 of the 5 probe colors,
#      i.e. timeline cells + thumbnails actually drew.
#   4. the colored cells sit on at least 2 date rows (captured_at grouping).
#   5. the surface is not a black/empty frame (non-black coverage > 5%).
# A crop of the gallery surface and a full server-window shot are saved.
#
# Isolation: same contract as probe_media_index.ps1 - settings.json and
# media_index.json are backed up/restored, USERPROFILE is pointed at an empty
# temp home for the server spawn, permissions.json is never touched.
$ErrorActionPreference = "Continue"
$script:fail = 0
$script:skip = 0
$script:qid = 0

function Check([string]$name, [bool]$ok, [string]$detail) {
    if ($ok) { Write-Host ("PASS: " + $name + " -- " + $detail) }
    else { $script:fail++; Write-Host ("FAIL: " + $name + " -- " + $detail) }
}
function Skip([string]$name, [string]$why) {
    $script:skip++
    Write-Host ("SKIP: " + $name + " -- " + $why)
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

$settingsBak = Join-Path $env:TEMP ("gal10_settings_" + $stamp + ".json")
$snapBak = Join-Path $env:TEMP ("gal10_snapshot_" + $stamp + ".json")
$uiLogBak = Join-Path $env:TEMP ("gal10_uistall_" + $stamp + ".log")
$hadSettings = Test-Path $settingsPath
if ($hadSettings) { Copy-Item $settingsPath $settingsBak -Force }
$hadSnap = Test-Path $snapPath
if ($hadSnap) { Copy-Item $snapPath $snapBak -Force }
$hadUiLog = Test-Path $uiLogPath
if ($hadUiLog) { Copy-Item $uiLogPath $uiLogBak -Force }

$tmpHome = Join-Path $env:TEMP ("gal10_home_" + $stamp)
$srcDir = Join-Path $env:TEMP ("gal10_src_" + $stamp)
New-Item -ItemType Directory -Force -Path $tmpHome, $srcDir | Out-Null
$srcNorm = ($srcDir -replace '\\', '/')

function Invoke-Agentctl([string]$json) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $exe
    $psi.Arguments = 'agentctl "' + ($json -replace '"', '\"') + '"'
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true
    # Engine stdout is UTF-8 (Korean surface titles included). Force UTF-8:
    # the PS5.1 default OEM decode can eat adjacent JSON bytes.
    $psi.StandardOutputEncoding = New-Object System.Text.UTF8Encoding($false)
    $psi.StandardErrorEncoding = New-Object System.Text.UTF8Encoding($false)
    $p = [System.Diagnostics.Process]::Start($psi)
    # Async reads + explicit timeout (ReadToEnd can block forever); stderr drained.
    $outTask = $p.StandardOutput.ReadToEndAsync()
    $errTask = $p.StandardError.ReadToEndAsync()
    if (-not $p.WaitForExit(15000)) {
        try { $p.Kill() } catch {}
        try { $p.WaitForExit(2000) | Out-Null } catch {}
        return "<agentctl-timeout>"
    }
    $out = $outTask.Result
    $err = $errTask.Result
    if ($out -eq $null) { $out = "" }
    if ($err -ne $null) { [void]$err.Length }  # drained
    return ($out -replace '(?m)^\[theme\][^\r\n]*[\r\n]*', '')
}
function Get-JkPids {
    $out = @()
    foreach ($p in @(Get-Process jkdesktop -ErrorAction SilentlyContinue)) {
        try { $out += $p.Id } catch {}
    }
    return $out
}

Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public class GalPeek {
    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool PeekNamedPipe(IntPtr hPipe, byte[] buf,
        int bufSize, out int read, out int avail, out int left);
}
"@
Add-Type -AssemblyName System.Drawing

$script:pipe = $null
function Pipe-Avail([System.IO.Pipes.NamedPipeClientStream]$s) {
    $read = 0; $avail = 0; $left = 0
    try {
        $h = $s.SafePipeHandle.DangerousGetHandle()
        if (-not [GalPeek]::PeekNamedPipe($h, $null, 0, [ref]$read,
                [ref]$avail, [ref]$left)) { return -1 }
    } catch { return -1 }
    return $avail
}
function SendMsg([System.IO.Pipes.NamedPipeClientStream]$s, [int]$type, [byte[]]$payload) {
    $hdr = New-Object byte[] 12
    [BitConverter]::GetBytes([uint32]0x4A4B0001).CopyTo($hdr, 0)
    [BitConverter]::GetBytes([uint32]$type).CopyTo($hdr, 4)
    [BitConverter]::GetBytes([uint32]$payload.Length).CopyTo($hdr, 8)
    $s.Write($hdr, 0, 12)
    if ($payload.Length -gt 0) { $s.Write($payload, 0, $payload.Length) }
    $s.Flush()
}
function New-ControlPipe {
    $p = New-Object System.IO.Pipes.NamedPipeClientStream(".", "JKWindowServerPipe",
        [System.IO.Pipes.PipeDirection]::InOut)
    $p.Connect(5000)
    $hello = New-Object byte[] 8
    [BitConverter]::GetBytes([uint32]2).CopyTo($hello, 0)
    [BitConverter]::GetBytes([uint32]$PID).CopyTo($hello, 4)
    SendMsg $p 1 $hello
    $sub = New-Object byte[] 4
    [BitConverter]::GetBytes([uint32]0).CopyTo($sub, 0)
    SendMsg $p 19 $sub
    return $p
}
function Read-Frame([System.IO.Pipes.NamedPipeClientStream]$s, [int]$timeoutMs) {
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    while ((Pipe-Avail $s) -lt 12) {
        if ($sw.ElapsedMilliseconds -gt $timeoutMs) { return $null }
        if ($s.IsConnected -eq $false) { return $null }
        Start-Sleep -Milliseconds 10
    }
    $hdr = New-Object byte[] 12
    if ($s.Read($hdr, 0, 12) -ne 12) { return $null }
    $type = [int][BitConverter]::ToUInt32($hdr, 4)
    $len = [int][BitConverter]::ToUInt32($hdr, 8)
    if ($len -lt 0 -or $len -gt (8 * 1024 * 1024)) { return $null }
    $sw2 = [System.Diagnostics.Stopwatch]::StartNew()
    while ((Pipe-Avail $s) -lt $len) {
        if ($sw2.ElapsedMilliseconds -gt $timeoutMs) { return $null }
        if ($s.IsConnected -eq $false) { return $null }
        Start-Sleep -Milliseconds 5
    }
    $pl = New-Object byte[] $len
    $off = 0
    while ($off -lt $len) {
        $a = Pipe-Avail $s
        if ($a -le 0) { return $null }
        $n = [Math]::Min($a, $len - $off)
        $r = $s.Read($pl, $off, $n)
        if ($r -le 0) { return $null }
        $off += $r
    }
    return @{ type = $type; payload = $pl }
}
function Invoke-MediaMutate([string]$json, [int]$timeoutMs) {
    $script:qid++
    $rid = $script:qid
    $body = [Text.Encoding]::UTF8.GetBytes($json)
    $payload = New-Object byte[] (8 + $body.Length)
    [BitConverter]::GetBytes([uint32]$rid).CopyTo($payload, 0)
    [BitConverter]::GetBytes([uint32]$body.Length).CopyTo($payload, 4)
    [Array]::Copy($body, 0, $payload, 8, $body.Length)
    SendMsg $script:pipe 30 $payload
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    while ($sw.ElapsedMilliseconds -le $timeoutMs) {
        $f = Read-Frame $script:pipe 150
        if ($f -eq $null) { continue }
        if ($f.type -ne 27) { continue }
        $pl = $f.payload
        if ($pl.Length -lt 12) { continue }
        $qid = [uint32][BitConverter]::ToUInt32($pl, 0)
        if ($qid -ne $rid) { continue }
        $ok = [BitConverter]::ToUInt32($pl, 4)
        $jlen = [int][BitConverter]::ToUInt32($pl, 8)
        $json2 = ""
        if ($jlen -gt 0 -and (12 + $jlen) -le $pl.Length) {
            $json2 = [Text.Encoding]::UTF8.GetString($pl, 12, $jlen)
        }
        return @{ ok = $ok; json = $json2 }
    }
    return $null
}
function Invoke-MediaQuery([string]$json, [int]$timeoutMs) {
    $script:qid++
    $qid = $script:qid
    $body = [Text.Encoding]::UTF8.GetBytes($json)
    $payload = New-Object byte[] (8 + $body.Length)
    [BitConverter]::GetBytes([uint32]$qid).CopyTo($payload, 0)
    [BitConverter]::GetBytes([uint32]$body.Length).CopyTo($payload, 4)
    [Array]::Copy($body, 0, $payload, 8, $body.Length)
    SendMsg $script:pipe 26 $payload
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    while ($sw.ElapsedMilliseconds -le $timeoutMs) {
        $f = Read-Frame $script:pipe 150
        if ($f -eq $null) { continue }
        if ($f.type -ne 27) { continue }
        $pl = $f.payload
        if ($pl.Length -lt 12) { continue }
        $q = [uint32][BitConverter]::ToUInt32($pl, 0)
        if ($q -ne $qid) { continue }
        $ok = [BitConverter]::ToUInt32($pl, 4)
        $jlen = [int][BitConverter]::ToUInt32($pl, 8)
        $json2 = ""
        if ($jlen -gt 0 -and (12 + $jlen) -le $pl.Length) {
            $json2 = [Text.Encoding]::UTF8.GetString($pl, 12, $jlen)
        }
        return @{ ok = $ok; json = $json2 }
    }
    return $null
}
function Get-IndexItems {
    $all = @()
    $cursor = [uint64]0
    $pages = 0
    do {
        $q = '{"include_trashed":false,"limit":500,"cursor":"' + $cursor + '"}'
        $r = Invoke-MediaQuery $q 5000
        if ($r -eq $null -or $r.ok -eq 0) { return $null }
        try { $o = $r.json | ConvertFrom-Json } catch { return $null }
        foreach ($it in $o.items) { $all += $it }
        $cursor = [uint64]$o.next_cursor
        $pages++
    } while ($cursor -ne 0 -and $pages -lt 30)
    return $all
}
function Wait-ScanSettled([string]$prefix, [int]$timeoutMs) {
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    while ($sw.ElapsedMilliseconds -le $timeoutMs) {
        $r = Invoke-MediaQuery '{"include_sources":true,"limit":1}' 5000
        if ($r -ne $null -and $r.ok -ne 0) {
            try { $o = $r.json | ConvertFrom-Json } catch { $o = $null }
            if ($o -ne $null -and -not $o.scanning) {
                $row = $null
                foreach ($s in $o.sources) {
                    if ((($s.path -replace '\\', '/')) -eq $prefix) { $row = $s }
                }
                if ($row -ne $null -and [int64]$row.last_scan -gt 0) { return $true }
            }
        }
        Start-Sleep -Milliseconds 100
    }
    return $false
}
function Wait-ItemsUnder([string]$prefix, [int]$want, [int]$timeoutMs) {
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    while ($sw.ElapsedMilliseconds -le $timeoutMs) {
        $all = Get-IndexItems
        if ($all -ne $null) {
            $n = 0
            foreach ($it in $all) {
                if ((($it.path -replace '\\', '/')).StartsWith($prefix,
                        [System.StringComparison]::OrdinalIgnoreCase)) { $n++ }
            }
            if ($n -ge $want) { return @{ ok = $true; items = $all; count = $n } }
        }
        Start-Sleep -Milliseconds 50
    }
    return @{ ok = $false; items = $null; count = 0 }
}
function New-ColorPng([string]$path, [int]$r, [int]$g, [int]$b, [int]$daysAgo) {
    $bmp = New-Object System.Drawing.Bitmap 64, 64
    $gr = [System.Drawing.Graphics]::FromImage($bmp)
    $gr.Clear([System.Drawing.Color]::FromArgb(255, $r, $g, $b))
    $gr.Dispose()
    $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    # daysAgo < 0 = future date. The probe fixture must sort ABOVE the real
    # state/screenshots that the server indexes (that folder grows across
    # sessions); a negative offset is deterministic without hiding user data.
    if ($daysAgo -ne 0) {
        $when = (Get-Date).AddDays(-$daysAgo)
        try {
            $fi = Get-Item $path
            $fi.CreationTime = $when
            $fi.LastWriteTime = $when
        } catch {}
    }
}

# --- screen capture (probe_app_tools_highlight idiom) -----------------------
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public class GalWin {
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint flags);
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
    public struct RECT { public int L, T, R, B; }
    public struct POINT { public int X, Y; }
}
"@
# PS5.1 is DPI-unaware by default: GetClientRect/ClientToScreen then report
# virtualized pixels while CopyFromScreen uses physical pixels, so the crop
# lands left/above the window (measured on this 120% rig: 720x560 crop started
# ~110 px off). The highlight probe calls this first - same fix here.
[GalWin]::SetProcessDPIAware() | Out-Null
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
    [GalWin]::SetWindowPos($script:srvHwnd, [IntPtr](-1), 0, 0, 0, 0, 0x0003) | Out-Null
    $cr = New-Object GalWin+RECT
    [GalWin]::GetClientRect($script:srvHwnd, [ref]$cr) | Out-Null
    $pt = New-Object GalWin+POINT
    $pt.X = 0; $pt.Y = 0
    [GalWin]::ClientToScreen($script:srvHwnd, [ref]$pt) | Out-Null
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
# Returns @{ families = @{name=count}; centroids = @{name=y}; nonBlack = ratio }
function Analyze-Bitmap($bmp) {
    $rect = New-Object System.Drawing.Rectangle 0, 0, $bmp.Width, $bmp.Height
    $bd = $bmp.LockBits($rect, [System.Drawing.Imaging.ImageLockMode]::ReadOnly,
        [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $bytes = New-Object byte[] ($bd.Stride * $bd.Height)
    [System.Runtime.InteropServices.Marshal]::Copy($bd.Scan0, $bytes, 0, $bytes.Length)
    $bmp.UnlockBits($bd)
    # Distinctive off-primary colors: the user's state/screenshots are also
    # colorful (approval test-pattern captures), so pure RGB primaries would
    # let those tiles satisfy the check. These five ranges do not overlap the
    # primary/cyan bars.
    $fam = @{ teal = 0; crimson = 0; violet = 0; ochre = 0; azure = 0 }
    $ysum = @{ teal = 0.0; crimson = 0.0; violet = 0.0; ochre = 0.0; azure = 0.0 }
    $total = 0
    $nonBlack = 0
    for ($y = 0; $y -lt $bmp.Height; $y += 2) {
        $row = $y * $bd.Stride
        for ($x = 0; $x -lt $bmp.Width; $x += 2) {
            $i = $row + $x * 4
            $b = $bytes[$i]; $g = $bytes[$i + 1]; $r = $bytes[$i + 2]
            $total++
            if (($r + $g + $b) -gt 45) { $nonBlack++ }
            if ($r -lt 60 -and $g -ge 175 -and $g -le 225 -and $b -ge 125 -and $b -le 175) {
                $fam.teal++; $ysum.teal += $y
            } elseif ($r -ge 175 -and $r -le 225 -and $g -lt 50 -and $b -ge 65 -and $b -le 115) {
                $fam.crimson++; $ysum.crimson += $y
            } elseif ($r -ge 70 -and $r -le 115 -and $g -lt 50 -and $b -ge 175 -and $b -le 225) {
                $fam.violet++; $ysum.violet += $y
            } elseif ($r -ge 175 -and $r -le 225 -and $g -ge 125 -and $g -le 175 -and $b -lt 50) {
                $fam.ochre++; $ysum.ochre += $y
            } elseif ($r -lt 50 -and $g -ge 70 -and $g -le 115 -and $b -ge 175 -and $b -le 225) {
                $fam.azure++; $ysum.azure += $y
            }
        }
    }
    $cent = @{}
    foreach ($k in @("teal", "crimson", "violet", "ochre", "azure")) {
        if ($fam[$k] -gt 0) { $cent[$k] = $ysum[$k] / $fam[$k] } else { $cent[$k] = -1 }
    }
    $ratio = 0.0
    if ($total -gt 0) { $ratio = $nonBlack / [double]$total }
    return @{ families = $fam; centroids = $cent; nonBlack = $ratio }
}

# --- lifecycle --------------------------------------------------------------
Add-Type -AssemblyName System.Drawing -ErrorAction SilentlyContinue
$script:serverProc = $null
$script:startedServer = $false
$script:prePids = @()
$script:ourExtraPids = @()
$script:oldProfile = $env:USERPROFILE

function Cleanup {
    if ($script:pipe -ne $null) { try { $script:pipe.Close() } catch {} ; $script:pipe = $null }
    foreach ($id in $script:ourExtraPids) {
        try { Stop-Process -Id $id -Force -ErrorAction Stop } catch {}
    }
    if ($script:serverProc -ne $null -and $script:startedServer) {
        try { $script:serverProc.Kill() } catch {}
        try { $script:serverProc.WaitForExit(5000) | Out-Null } catch {}
    }
    # WaitForExit above is the restore boundary - no fixed sleep.
    if ($hadSettings) { Copy-Item $settingsBak $settingsPath -Force -ErrorAction SilentlyContinue }
    else { Remove-Item $settingsPath -Force -ErrorAction SilentlyContinue }
    if ($hadSnap) { Copy-Item $snapBak $snapPath -Force -ErrorAction SilentlyContinue }
    else { Remove-Item $snapPath -Force -ErrorAction SilentlyContinue }
    if ($hadUiLog) { Copy-Item $uiLogBak $uiLogPath -Force -ErrorAction SilentlyContinue }
    else { Remove-Item $uiLogPath -Force -ErrorAction SilentlyContinue }
    Remove-Item $settingsBak, $snapBak, $uiLogBak -Force -ErrorAction SilentlyContinue
    if ($script:oldProfile -ne $null) { $env:USERPROFILE = $script:oldProfile }
    Remove-Item $tmpHome, $srcDir -Recurse -Force -ErrorAction SilentlyContinue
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
    while ($swUp.ElapsedMilliseconds -lt 15000) {
        $ping = Invoke-Agentctl '{"tool":"ping","args":{}}'
        if ($ping -match '"ok"\s*:\s*true') { $up = $true; break }
        Start-Sleep -Milliseconds 200
    }
    Check "setup-server-up" $up "wait 15s"
    if (-not $up) { throw "server did not come up" }
    $script:pipe = New-ControlPipe

    # --- register the (empty) source first, then create the PNGs ----------
    # Creating files BEFORE add_source races the scanner's 500 ms pending
    # window (is_pending items are excluded from the default query until a
    # retry pass): that produced a flaky count=0 in an earlier run. Create
    # them after the watcher root exists; the debounce/pending retry then
    # settles them deterministically.
    $add = Invoke-MediaMutate ('{"op":"add_source","path":"' + $srcNorm + '"}') 5000
    $addDetail = "reply=<timeout>"
    if ($add -ne $null) { $addDetail = "reply=" + $add.json }
    Check "setup-add-source" ($add -ne $null -and $add.ok -ne 0) $addDetail
    # First full scan reads every PNG's metadata; Defender on-access + a growing
    # state/screenshots can push it past 20s (docs/119 §8.6 measured 2.5-3.0s on
    # a quiet pass, 20s+ on a cold/Defender pass). Bound 60s and report elapsed
    # so a slow environment is visible, not silently retried.
    $swSettle = [System.Diagnostics.Stopwatch]::StartNew()
    $settled = Wait-ScanSettled $srcNorm 60000
    Check "setup-source-settled" $settled `
        ("initial full scan + src last_scan (elapsed=" + $swSettle.ElapsedMilliseconds +
         "ms, bound 60s)")
    # violet/ochre are stamped one day in the FUTURE so they always sort above
    # the real state/screenshots (which are dated "today" and grow over time);
    # the date-rows check must not depend on how many user screenshots exist.
    # Far-future mtimes are indexed but never "pending forever" (scanner
    # pending window is roughly [-5s, 500ms)).
    New-ColorPng (Join-Path $srcDir "teal.png") 16 200 150 0
    New-ColorPng (Join-Path $srcDir "crimson.png") 200 16 90 0
    New-ColorPng (Join-Path $srcDir "violet.png") 90 16 200 -1
    New-ColorPng (Join-Path $srcDir "ochre.png") 200 150 16 -1
    New-ColorPng (Join-Path $srcDir "azure.png") 16 90 200 2
    $wi = Wait-ItemsUnder $srcNorm 5 15000
    Check "1-index-has-5" $wi.ok ("count=" + $wi.count + " (bounded 15s, watcher path)")

    # Distinct captured_at days in the index drive the expected row count.
    $days = @{}
    if ($wi.items -ne $null) {
        foreach ($it in $wi.items) {
            if ((($it.path -replace '\\', '/')).StartsWith($srcNorm,
                    [System.StringComparison]::OrdinalIgnoreCase)) {
                $t = [int64]$it.captured_at
                $d = [DateTimeOffset]::FromUnixTimeSeconds($t).ToLocalTime().Date
                $days[$d.ToString("yyyy-MM-dd")] = $true
            }
        }
    }
    $dayCount = $days.Count

    # --- launch gallery and wait for the 720x560 surface -------------------
    $launchPidsBefore = Get-JkPids
    Invoke-Agentctl '{"tool":"launch_app","args":{"app":"gallery"}}' | Out-Null
    $galTitle = [string][char]0xAC24 + [string][char]0xB7EC + [string][char]0xB9AC
    $gx = 0; $gy = 0; $gw = 0; $gh = 0
    $galleryPid = 0
    $galleryUp = $false
    $swG = [System.Diagnostics.Stopwatch]::StartNew()
    while ($swG.ElapsedMilliseconds -lt 15000) {
        $lw = Invoke-Agentctl '{"tool":"list_windows","args":{}}'
        # stdout is forced to UTF-8 in Invoke-Agentctl, so the Korean title is
        # intact. Identify the surface by size AND a second key (the freshly
        # spawned client pid, or the title) - never by size alone.
        $launchNewPids = @(Get-JkPids | Where-Object {
            -not ($launchPidsBefore -contains $_) -and $_ -ne $script:serverProc.Id })
        $ms = [regex]::Matches($lw, '"pid":(\d+),"x":(-?\d+),"y":(-?\d+),"w":(\d+),"h":(\d+)')
        foreach ($m in $ms) {
            $wpid = [int]$m.Groups[1].Value
            $w = [int]$m.Groups[4].Value; $h = [int]$m.Groups[5].Value
            $titleMatch = ($lw.Contains('"title":"' + $galTitle + '"'))
            if ($w -eq 720 -and $h -eq 560 -and
                (($launchNewPids -contains $wpid) -or $titleMatch)) {
                $gx = [int]$m.Groups[2].Value; $gy = [int]$m.Groups[3].Value
                $gw = $w; $gh = $h
                $galleryPid = $wpid
                $galleryUp = $true
                break
            }
        }
        if ($galleryUp) { break }
        Start-Sleep -Milliseconds 200
    }
    Check "2-gallery-720x560" $galleryUp `
        ("rect=" + $gx + "," + $gy + " " + $gw + "x" + $gh + " pid=" + $galleryPid + " (pid/title cross-check)")
    $nowPids = Get-JkPids
    foreach ($id in $nowPids) {
        if (-not ($script:prePids -contains $id) -and $id -ne $script:serverProc.Id) {
            $script:ourExtraPids += $id
        }
    }

    # --- poll capture until the probe colors render ------------------------
    $analysis = $null
    $cropPath = Join-Path $shotDir ("gallery_media_" + $stamp + ".png")
    $fullPath = Join-Path $shotDir ("gallery_desktop_" + $stamp + ".png")
    $swCap = [System.Diagnostics.Stopwatch]::StartNew()
    while ($swCap.ElapsedMilliseconds -lt 12000) {
        if (-not (Find-ServerWindow)) { Start-Sleep -Milliseconds 200; continue }
        $bmp = Capture-Region $gx $gy $gw $gh $cropPath
        if ($bmp -ne $null) {
            $analysis = Analyze-Bitmap $bmp
            $bmp.Dispose()
            $hits = 0
            foreach ($k in @("teal", "crimson", "violet", "ochre", "azure")) {
                if ($analysis.families[$k] -ge 50) { $hits++ }
            }
            if ($hits -ge 3) { break }
        }
        Start-Sleep -Milliseconds 200
    }
    # Full desktop shot for the as-built description (same moment).
    if (Find-ServerWindow) {
        $cr = New-Object GalWin+RECT
        [GalWin]::GetClientRect($script:srvHwnd, [ref]$cr) | Out-Null
        # Capture-Region takes LOGICAL units and multiplies by scale; the
        # client rect is physical here, so divide back out (1.0-scale bug:
        # passing physical sizes produced a 1.25x oversized shot).
        $cwLogical = [int][math]::Round(($cr.R - $cr.L) / $script:scale)
        $chLogical = [int][math]::Round(($cr.B - $cr.T) / $script:scale)
        $full = Capture-Region 0 0 $cwLogical $chLogical $fullPath
        if ($full -ne $null) { $full.Dispose() }
    }
    if ($analysis -ne $null) {
        $hits = 0
        $summ = @()
        foreach ($k in @("teal", "crimson", "violet", "ochre", "azure")) {
            $c = $analysis.families[$k]
            if ($c -ge 50) { $hits++ }
            $summ += ($k + "=" + $c)
        }
        Check "3-thumbs-colored" ($hits -ge 3) ("families >=50px: " + $hits + " [" + ($summ -join ",") + "]")
        # Date rows: colored-cell y centroids must spread when the index has
        # at least 2 distinct captured days. Single-day data -> SKIP.
        if ($dayCount -ge 2) {
            $minY = 1e9; $maxY = -1e9; $nRows = 0
            foreach ($k in @("teal", "crimson", "violet", "ochre", "azure")) {
                if ($analysis.families[$k] -ge 50) {
                    $nRows++
                    $cy = $analysis.centroids[$k]
                    if ($cy -lt $minY) { $minY = $cy }
                    if ($cy -gt $maxY) { $maxY = $cy }
                }
            }
            $spread = $maxY - $minY
            $rowDetail = "index_days=" + $dayCount + " color_y_spread=" + [int]$spread + "px (want >60)"
            Check "4-date-rows" ($spread -gt 60.0) $rowDetail
        } else {
            Skip "4-date-rows" ("index reported " + $dayCount + " captured day(s); row grouping not separable")
        }
        Check "5-surface-not-empty" ($analysis.nonBlack -gt 0.05) `
            ("non_black_ratio=" + [math]::Round($analysis.nonBlack * 100, 1) + "% (want >5%)")
    } else {
        Check "3-thumbs-colored" $false "no capture (server window not found or empty)"
    }
    Write-Host ("evidence: " + $cropPath)
    Write-Host ("evidence: " + $fullPath)

    $rm = Invoke-MediaMutate ('{"op":"remove_source","path":"' + $srcNorm + '"}') 5000
    $rmDetail = "reply=<timeout>"
    if ($rm -ne $null) { $rmDetail = "reply=" + $rm.json }
    Check "teardown-remove-source" ($rm -ne $null -and $rm.ok -ne 0) $rmDetail
} catch {
    Write-Host ("FAIL: exception -- " + $_.Exception.Message)
    Write-Host ("  at " + $_.ScriptStackTrace)
    $script:fail++
} finally {
    Cleanup
}

if ($script:fail -eq 0) {
    Write-Host ("RESULT: ALL PASS (skipped=" + $script:skip + ")")
    exit 0
} else {
    Write-Host ("RESULT: " + $script:fail + " FAILURE(S) (skipped=" + $script:skip + ")")
    exit 1
}
