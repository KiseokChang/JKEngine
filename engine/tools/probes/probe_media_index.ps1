# probe_media_index.ps1 - media index e2e (spec 2026-11-28-media-index-gallery-v1,
# task 10). ASCII-only PS5.1, UTF-8 BOM, poll-only (no fixed settle sleeps).
#
# Scenarios (raw named-pipe wire, control-only connection):
#   setup  server up (started here when absent) + add_source registers the
#          probe folder and include_sources reports it.
#   1      create 3 PNGs -> index returns all 3 within 2000 ms (polled).
#   2      rename one     -> same item id, path updated, old path gone.
#   3      delete one     -> item disappears after a clean pass.
#   4      copy 1000 small PNGs -> index converges, media.changed events are
#          coalesced (count observed), and uistall.log gains no [uistall] row
#          while the gallery client is subscribed/re-querying.
#   5      trash -> is_trashed=1 with expires_at-trashed_at = 30 days, then
#          restore -> trashed_at/expires_at reset to 0.
#
# Isolation: the probe owns the server. state/settings.json and
# state/media_index.json are backed up and restored in cleanup; settings.json
# is temporarily emptied so stale gallery.dirs cannot slow the first scan.
# USERPROFILE is pointed at an empty temp home for the server spawn only, so
# the default sources are state/screenshots + the probe's registered folder.
# The probe never writes permissions.json.
#
# Wire (JKWireProtocol.h): 12-byte header {magic 0x4A4B0001, type, length}.
# Hello type 1 = {protocolVersion=2, pid}. AgentEventSubscribe type 19 =
# {subscribe} (second message = control-only registration). MediaEventSubscribe
# type 28 = {subscribe}. MediaQuery type 26 = {queryId, jsonLen} + JSON.
# MediaMutate type 30 = {reqId, jsonLen} + JSON. MediaReply type 27 =
# {queryId, ok, jsonLen} + JSON. MediaEvent type 29 = {jsonLen} + JSON.
$ErrorActionPreference = "Continue"
$script:fail = 0
$script:skip = 0
$script:qid = 0
$script:eventCount = 0
$script:eventTexts = @()
$script:eventsTotal = 0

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
$stamp = [string]$PID

# --- backups (restored in cleanup) ------------------------------------------
$settingsBak = Join-Path $env:TEMP ("media10_settings_" + $stamp + ".json")
$snapBak = Join-Path $env:TEMP ("media10_snapshot_" + $stamp + ".json")
$uiLogBak = Join-Path $env:TEMP ("media10_uistall_" + $stamp + ".log")
$hadSettings = Test-Path $settingsPath
if ($hadSettings) { Copy-Item $settingsPath $settingsBak -Force }
$hadSnap = Test-Path $snapPath
if ($hadSnap) { Copy-Item $snapPath $snapBak -Force }
$hadUiLog = Test-Path $uiLogPath
if ($hadUiLog) { Copy-Item $uiLogPath $uiLogBak -Force }

# --- isolation dirs ---------------------------------------------------------
$tmpHome = Join-Path $env:TEMP ("media10_home_" + $stamp)
$srcDir = Join-Path $env:TEMP ("media10_src_" + $stamp)
$stageDir = Join-Path $env:TEMP ("media10_stage_" + $stamp)
New-Item -ItemType Directory -Force -Path $tmpHome, $srcDir, $stageDir | Out-Null
$srcNorm = ($srcDir -replace '\\', '/')

# --- agentctl (ProcessStartInfo idiom: PS5.1 argv re-parsing trap) ----------
function Invoke-Agentctl([string]$json) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $exe
    $psi.Arguments = 'agentctl "' + ($json -replace '"', '\"') + '"'
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.CreateNoWindow = $true
    $p = [System.Diagnostics.Process]::Start($psi)
    $out = $p.StandardOutput.ReadToEnd()
    $p.WaitForExit(15000) | Out-Null
    return ($out -replace '(?m)^\[theme\][^\r\n]*[\r\n]*', '')
}

# --- raw pipe client --------------------------------------------------------
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public class MediaPipePeek {
    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool PeekNamedPipe(IntPtr hPipe, byte[] buf,
        int bufSize, out int read, out int avail, out int left);
}
"@
$script:pipe = $null

function Pipe-Avail([System.IO.Pipes.NamedPipeClientStream]$s) {
    $read = 0; $avail = 0; $left = 0
    try {
        $h = $s.SafePipeHandle.DangerousGetHandle()
        if (-not [MediaPipePeek]::PeekNamedPipe($h, $null, 0, [ref]$read,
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
# Deadline-bounded frame read: poll availability, then a synchronous Read only
# when the bytes are already buffered (probe_app_tools idiom - ReadAsync+Wait
# is unusable on this rig). Returns @{type; payload=byte[]} or $null.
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
    if ($type -eq 29) {
        $script:eventCount++
        $script:eventsTotal++
        $jlen = 0
        if ($len -ge 4) { $jlen = [int][BitConverter]::ToUInt32($pl, 0) }
        if ($jlen -gt 0 -and (4 + $jlen) -le $len) {
            $script:eventTexts += [Text.Encoding]::UTF8.GetString($pl, 4, $jlen)
        }
    }
    return @{ type = $type; payload = $pl }
}
function Parse-MediaReply($frame) {
    $pl = $frame.payload
    if ($pl.Length -lt 12) { return $null }
    $qid = [uint32][BitConverter]::ToUInt32($pl, 0)
    $ok = [BitConverter]::ToUInt32($pl, 4)
    $jlen = [int][BitConverter]::ToUInt32($pl, 8)
    if ($jlen -lt 0 -or (12 + $jlen) -gt $pl.Length) { return $null }
    $json = ""
    if ($jlen -gt 0) { $json = [Text.Encoding]::UTF8.GetString($pl, 12, $jlen) }
    return @{ qid = $qid; ok = $ok; json = $json }
}
# Sends a MediaQuery (type 26) and returns @{ok; json} or $null on timeout.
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
        $r = Parse-MediaReply $f
        if ($r -ne $null -and $r.qid -eq $qid) { return $r }
    }
    return $null
}
# Sends a MediaMutate (type 30); reply is a MediaReply (type 27) with reqId.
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
        $r = Parse-MediaReply $f
        if ($r -ne $null -and $r.qid -eq $rid) { return $r }
    }
    return $null
}
function Get-AllItems([bool]$includeTrashed) {
    $all = @()
    $cursor = [uint64]0
    $pages = 0
    do {
        $tr = "false"
        if ($includeTrashed) { $tr = "true" }
        $q = '{"include_trashed":' + $tr +
             ',"include_sources":true,"limit":500,"cursor":"' + $cursor + '"}'
        $r = Invoke-MediaQuery $q 5000
        if ($r -eq $null -or $r.ok -eq 0) { return $null }
        try { $o = $r.json | ConvertFrom-Json } catch { return $null }
        foreach ($it in $o.items) { $all += $it }
        $cursor = [uint64]$o.next_cursor
        $pages++
    } while ($cursor -ne 0 -and $pages -lt 30)
    return $all
}
function Get-ItemsUnder([string]$prefix, [bool]$includeTrashed) {
    $all = Get-AllItems $includeTrashed
    if ($all -eq $null) { return $null }
    $out = @()
    foreach ($it in $all) {
        $p = ($it.path -replace '\\', '/')
        if ($p.StartsWith($prefix, [System.StringComparison]::OrdinalIgnoreCase)) {
            $out += $it
        }
    }
    return $out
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
function Wait-CountUnder([string]$prefix, [int]$want, [int]$timeoutMs) {
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    while ($sw.ElapsedMilliseconds -le $timeoutMs) {
        $items = Get-ItemsUnder $prefix $false
        if ($items -ne $null -and $items.Count -ge $want) {
            return @{ ok = $true; ms = $sw.ElapsedMilliseconds; items = $items }
        }
        Start-Sleep -Milliseconds 50
    }
    return @{ ok = $false; ms = $timeoutMs; items = (Get-ItemsUnder $prefix $false) }
}
function New-TestPng([string]$path, [int]$r, [int]$g, [int]$b) {
    Add-Type -AssemblyName System.Drawing -ErrorAction SilentlyContinue
    $bmp = New-Object System.Drawing.Bitmap 64, 64
    $gr = [System.Drawing.Graphics]::FromImage($bmp)
    $col = [System.Drawing.Color]::FromArgb(255, $r, $g, $b)
    $gr.Clear($col)
    $gr.Dispose()
    $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
}
function Get-JkPids { return @(Get-Process jkdesktop -ErrorAction SilentlyContinue | ForEach-Object { $_.Id }) }

# --- cleanup (always runs) --------------------------------------------------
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
    # Restore the runtime files only after the server has exited (it writes the
    # snapshot on Stop). Restore even when a backup did not exist -> delete.
    Start-Sleep -Milliseconds 200
    if ($hadSettings) { Copy-Item $settingsBak $settingsPath -Force -ErrorAction SilentlyContinue }
    else { Remove-Item $settingsPath -Force -ErrorAction SilentlyContinue }
    if ($hadSnap) { Copy-Item $snapBak $snapPath -Force -ErrorAction SilentlyContinue }
    else { Remove-Item $snapPath -Force -ErrorAction SilentlyContinue }
    if ($hadUiLog) { Copy-Item $uiLogBak $uiLogPath -Force -ErrorAction SilentlyContinue }
    else { Remove-Item $uiLogPath -Force -ErrorAction SilentlyContinue }
    Remove-Item $settingsBak, $snapBak, $uiLogBak -Force -ErrorAction SilentlyContinue
    if ($script:oldProfile -ne $null) { $env:USERPROFILE = $script:oldProfile }
    Remove-Item $tmpHome, $srcDir, $stageDir -Recurse -Force -ErrorAction SilentlyContinue
}

try {
    # --- setup: own the server ----------------------------------------------
    $script:prePids = Get-JkPids
    foreach ($id in $script:prePids) {
        try { Stop-Process -Id $id -Force -ErrorAction Stop } catch {}
    }
    $swKill = [System.Diagnostics.Stopwatch]::StartNew()
    while ($swKill.ElapsedMilliseconds -lt 3000) {
        $alive = @(Get-JkPids | Where-Object { $script:prePids -contains $_ })
        if ($alive.Count -eq 0) { break }
        Start-Sleep -Milliseconds 100
    }
    $ping = Invoke-Agentctl '{"tool":"ping","args":{}}'
    if ($ping -match '"ok"\s*:\s*true') {
        Check "setup-no-foreign-server" $false "an existing server still answers ping (elevated?); stop it and re-run"
        throw "foreign server"
    }

    # Clean settings for a deterministic first scan; restored in Cleanup.
    [IO.File]::WriteAllText($settingsPath, "{}", (New-Object System.Text.UTF8Encoding($false)))
    $env:USERPROFILE = $tmpHome
    $script:serverProc = Start-Process -FilePath $exe -ArgumentList "--server" `
        -WorkingDirectory $root -WindowStyle Hidden -PassThru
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
    $sub = New-Object byte[] 4
    [BitConverter]::GetBytes([uint32]1).CopyTo($sub, 0)
    SendMsg $script:pipe 28 $sub   # MediaEventSubscribe(1)

    # --- setup: register an empty source and wait for the initial full scan
    # to settle. The 2 s bound below is the incremental (watcher) path; the
    # first full pass over state/screenshots can exceed it on this rig
    # (Defender on-access + PNG meta reads) and would mask the incremental
    # result. Honest split: setup waits bounded, scenario 1 measures 2 s.
    $addReply = Invoke-MediaMutate ('{"op":"add_source","path":"' + $srcNorm + '"}') 5000
    $addDetail = "reply=<timeout>"
    if ($addReply -ne $null) { $addDetail = "reply=" + $addReply.json }
    Check "setup-add-source" ($addReply -ne $null -and $addReply.ok -ne 0) $addDetail
    $settled = Wait-ScanSettled $srcNorm 20000
    Check "setup-source-settled" $settled "initial full scan + src last_scan (bounded 20s)"

    # --- scenario 1: 3 pngs appear through the watcher within 2 s ---------
    New-TestPng (Join-Path $srcDir "a.png") 220 40 40
    New-TestPng (Join-Path $srcDir "b.png") 40 180 60
    New-TestPng (Join-Path $srcDir "c.png") 40 80 220
    $w1 = Wait-CountUnder $srcNorm 3 2000
    $w1Count = 0
    if ($w1.items) { $w1Count = $w1.items.Count }
    Check "1-create-3-in-2s" $w1.ok ("elapsed=" + $w1.ms + "ms count=" + $w1Count)
    $srcRow = $null
    $rq = Invoke-MediaQuery '{"include_sources":true,"limit":1}' 5000
    if ($rq -ne $null -and $rq.ok -ne 0) {
        try { $so = $rq.json | ConvertFrom-Json } catch { $so = $null }
        if ($so -ne $null -and $so.sources -ne $null) {
            foreach ($s in $so.sources) {
                if ((($s.path -replace '\\', '/')) -eq $srcNorm) { $srcRow = $s }
            }
        }
    }
    $srcRowDetail = "sources row=<missing>"
    if ($srcRow) { $srcRowDetail = "sources row=" + $srcRow.path }
    Check "1-source-registered" ($srcRow -ne $null -and $srcRow.user -eq $true) $srcRowDetail

    # --- scenario 2: rename keeps id ---------------------------------------
    $bId = $null
    if ($w1.items) { foreach ($it in $w1.items) { if ($it.path -like "*b.png") { $bId = $it.id } } }
    $newB = Join-Path $srcDir "b_renamed.png"
    Rename-Item (Join-Path $srcDir "b.png") "b_renamed.png" -ErrorAction SilentlyContinue
    $renOk = $false; $renMs = 0; $renId = $null
    $swRen = [System.Diagnostics.Stopwatch]::StartNew()
    while ($swRen.ElapsedMilliseconds -lt 2000) {
        $items = Get-ItemsUnder $srcNorm $false
        if ($items -ne $null) {
            $hit = $null; $old = $null
            foreach ($it in $items) {
                if (($it.path -replace '\\', '/') -eq ($newB -replace '\\', '/')) { $hit = $it }
                if (($it.path -replace '\\', '/') -eq (($srcDir + "/b.png") -replace '\\', '/')) { $old = $it }
            }
            if ($hit -ne $null -and $old -eq $null) { $renOk = $true; $renId = $hit.id; break }
        }
        Start-Sleep -Milliseconds 50
    }
    $renMs = $swRen.ElapsedMilliseconds
    Check "2-rename-same-id" ($renOk -and $bId -ne $null -and ([string]$renId) -eq ([string]$bId)) `
        (("old_id=" + $bId + " new_id=" + $renId + " elapsed=" + $renMs + "ms old_path_gone=" + $renOk))

    # --- scenario 3: delete disappears ------------------------------------
    $cId = $null
    $items2 = Get-ItemsUnder $srcNorm $false
    if ($items2) { foreach ($it in $items2) { if ($it.path -like "*c.png") { $cId = $it.id } } }
    Remove-Item (Join-Path $srcDir "c.png") -Force -ErrorAction SilentlyContinue
    $delOk = $false; $delMs = 0
    $swDel = [System.Diagnostics.Stopwatch]::StartNew()
    while ($swDel.ElapsedMilliseconds -lt 2000) {
        $items = Get-ItemsUnder $srcNorm $false
        $still = $false
        if ($items -ne $null) {
            foreach ($it in $items) { if (($it.path -replace '\\', '/') -like "*c.png") { $still = $true } }
        }
        if (-not $still) { $delOk = $true; break }
        Start-Sleep -Milliseconds 50
    }
    $delMs = $swDel.ElapsedMilliseconds
    Check "3-delete-gone" ($delOk -and $cId -ne $null) ("id=" + $cId + " elapsed=" + $delMs + "ms")

    # --- scenario 4: 1000 copies, coalescing, no UI stall -----------------
    $items3 = Get-ItemsUnder $srcNorm $false
    $baseCount = 0
    if ($items3) { $baseCount = $items3.Count }
    Invoke-Agentctl '{"tool":"launch_app","args":{"app":"gallery"}}' | Out-Null
    $galleryUp = $false
    $swG = [System.Diagnostics.Stopwatch]::StartNew()
    while ($swG.ElapsedMilliseconds -lt 15000) {
        $lw = Invoke-Agentctl '{"tool":"list_windows","args":{}}'
        # ASCII-safe identity: the gallery surface title is Korean ("gal-le-ri");
        # the meta size is the stable contract (720x560, spec section 13.1).
        if ($lw -match '"w":720,"h":560') { $galleryUp = $true; break }
        Start-Sleep -Milliseconds 200
    }
    Check "4-gallery-spawned" $galleryUp "agentctl launch_app gallery (720x560 surface)"
    $nowPids = Get-JkPids
    foreach ($id in $nowPids) {
        if (-not ($script:prePids -contains $id) -and $id -ne $script:serverProc.Id) {
            $script:ourExtraPids += $id
        }
    }
    # uistall baseline (the client appends [uistall] rows next to the exe).
    $uiBefore = 0
    if (Test-Path $uiLogPath) {
        $uiBefore = @(Get-Content $uiLogPath -ErrorAction SilentlyContinue).Count
    }
    # Drain any events queued before the copy so only copy-driven ones count.
    $drainUntil = [System.Diagnostics.Stopwatch]::StartNew()
    while ($drainUntil.ElapsedMilliseconds -lt 300) {
        $df = Read-Frame $script:pipe 20
        if ($df -eq $null -and (Pipe-Avail $script:pipe) -le 0) { break }
    }
    $script:eventCount = 0
    $script:eventTexts = @()

    # Stage 1000 files outside the source, then copy them in as a batch.
    for ($i = 0; $i -lt 1000; $i++) {
        $p = Join-Path $stageDir ("bulk_" + $i.ToString("0000") + ".png")
        $bytes = [Convert]::FromBase64String(
            "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhKmMIQAAAABJRU5ErkJggg==")
        [IO.File]::WriteAllBytes($p, $bytes)
    }
    $swCopy = [System.Diagnostics.Stopwatch]::StartNew()
    Get-ChildItem $stageDir -Filter *.png | Copy-Item -Destination $srcDir -Force
    $copyMs = $swCopy.ElapsedMilliseconds
    # Poll for convergence while recording when the first media.changed lands.
    $firstEventMs = -1
    $expected = $baseCount + 1000
    $conv = $false
    $swConv = [System.Diagnostics.Stopwatch]::StartNew()
    while ($swConv.ElapsedMilliseconds -lt 30000) {
        if ($firstEventMs -lt 0 -and $script:eventCount -gt 0) {
            $firstEventMs = $swConv.ElapsedMilliseconds
        }
        $items = Get-ItemsUnder $srcNorm $false
        if ($items -ne $null -and $items.Count -ge $expected) { $conv = $true; break }
        Start-Sleep -Milliseconds 100
    }
    # Settle: let the last debounce/coalesce window close (bounded).
    $swSettle = [System.Diagnostics.Stopwatch]::StartNew()
    $lastTotal = $script:eventsTotal
    while ($swSettle.ElapsedMilliseconds -lt 3000) {
        Read-Frame $script:pipe 50 | Out-Null
        if ($firstEventMs -lt 0 -and $script:eventCount -gt 0) {
            $firstEventMs = $swConv.ElapsedMilliseconds
        }
        if ($script:eventsTotal -eq $lastTotal -and
            $swSettle.ElapsedMilliseconds -gt 1500) { break }
        $lastTotal = $script:eventsTotal
    }
    $finalItems = Get-ItemsUnder $srcNorm $false
    $finalCount = 0
    if ($finalItems) { $finalCount = $finalItems.Count }
    Check "4-copy-converged" ($conv -and $finalCount -ge $expected) `
        ("expected>=" + $expected + " got=" + $finalCount + " copy=" + $copyMs + "ms")
    $coalesced = ($script:eventCount -gt 0 -and $script:eventCount -le 100)
    Check "4-event-coalesced" $coalesced `
        ("events=" + $script:eventCount + " first_event_after_copy=" + $firstEventMs + "ms for 1000 files")
    $oneBundle = ($firstEventMs -ge 0 -and $firstEventMs -le 2000)
    Check "4-first-event-in-2s" $oneBundle ("first_event_ms=" + $firstEventMs)
    $uiAfter = 0
    if (Test-Path $uiLogPath) {
        $uiAfter = @(Get-Content $uiLogPath -ErrorAction SilentlyContinue).Count
    }
    $uiDelta = $uiAfter - $uiBefore
    Check "4-ui-no-stall" ($uiDelta -eq 0) `
        ("uistall rows before=" + $uiBefore + " after=" + $uiAfter + " delta=" + $uiDelta)

    # --- scenario 5: trash 30 days + restore -------------------------------
    $aId = $null
    if ($finalItems) { foreach ($it in $finalItems) { if ($it.path -like "*/a.png") { $aId = $it.id } } }
    $trashReply = Invoke-MediaMutate ('{"op":"trash","ids":["' + $aId + '"]}') 5000
    Check "5-trash-op" ($trashReply -ne $null -and $trashReply.ok -ne 0) `
        $(if ($trashReply) { $trashReply.json } else { "<timeout>" })
    $tItems = Get-ItemsUnder $srcNorm $true
    $tRow = $null
    if ($tItems) { foreach ($it in $tItems) { if ([string]$it.id -eq [string]$aId) { $tRow = $it } } }
    $expDelta = 0
    if ($tRow -ne $null) { $expDelta = [int64]$tRow.expires_at - [int64]$tRow.trashed_at }
    Check "5-trash-30d" ($tRow -ne $null -and [int]$tRow.is_trashed -eq 1 -and
        $expDelta -eq 2592000) `
        ("is_trashed=" + $(if ($tRow) { $tRow.is_trashed } else { "?" }) +
         " expires_delta=" + $expDelta + "s (want 2592000)")
    $fileStill = Test-Path (Join-Path $srcDir "a.png")
    Check "5-trash-keeps-file" $fileStill "v1 trash is a logical state"

    $restoreReply = Invoke-MediaMutate ('{"op":"restore","ids":["' + $aId + '"]}') 5000
    $rItems = Get-ItemsUnder $srcNorm $true
    $rRow = $null
    if ($rItems) { foreach ($it in $rItems) { if ([string]$it.id -eq [string]$aId) { $rRow = $it } } }
    Check "5-restore-resets" ($restoreReply -ne $null -and $restoreReply.ok -ne 0 -and
        $rRow -ne $null -and [int]$rRow.is_trashed -eq 0 -and
        [int64]$rRow.trashed_at -eq 0 -and [int64]$rRow.expires_at -eq 0) `
        $(if ($rRow) { "is_trashed=" + $rRow.is_trashed + " trashed_at=" + $rRow.trashed_at + " expires_at=" + $rRow.expires_at } else { "<missing>" })

    # --- teardown mutate (exercises remove_source too) ---------------------
    $rmReply = Invoke-MediaMutate ('{"op":"remove_source","path":"' + $srcNorm + '"}') 5000
    Check "teardown-remove-source" ($rmReply -ne $null -and $rmReply.ok -ne 0) `
        $(if ($rmReply) { $rmReply.json } else { "<timeout>" })
} catch {
    Write-Host ("FAIL: exception -- " + $_.Exception.Message)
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
