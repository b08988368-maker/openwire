# repo root, resolved from this script's location
$repo = Split-Path $PSScriptRoot -Parent
# Connects N clients at different tiers and measures the real payload rate each
# one receives, to prove the server encodes per tier instead of one stream fan-out.
$ErrorActionPreference = "Stop"

$root = "$repo"
$exe = "$root\build\openwire.exe"
$log = Join-Path $env:TEMP "ow-tier.log"

function Measure-Client([int]$port, [int]$kbps, [int]$seconds) {
    $c = New-Object Net.Sockets.TcpClient
    $c.NoDelay = $true
    $c.Connect("127.0.0.1", $port)
    $s = $c.GetStream()

    $hs = New-Object byte[] 24
    [Text.Encoding]::ASCII.GetBytes("OWIRE1").CopyTo($hs, 0)
    $hs[9] = 1; $hs[10] = 0; $hs[11] = 2
    $hs[14] = 0xBB; $hs[15] = 0x80
    $hs[16] = [byte](($kbps -shr 24) -band 0xFF)
    $hs[17] = [byte](($kbps -shr 16) -band 0xFF)
    $hs[18] = [byte](($kbps -shr 8) -band 0xFF)
    $hs[19] = [byte]($kbps -band 0xFF)
    $hs[21] = 20
    $s.Write($hs, 0, 24)
    $s.Flush()

    $ack = New-Object byte[] 16
    $got = 0
    while ($got -lt 16) { $got += $s.Read($ack, $got, 16 - $got) }

    $buf = New-Object byte[] 65536
    $payload = 0
    $frames = 0
    $sw = [Diagnostics.Stopwatch]::StartNew()
    while ($sw.Elapsed.TotalSeconds -lt $seconds) {
        if ($s.DataAvailable) {
            $n = $s.Read($buf, 0, $buf.Length)
            if ($n -le 0) { break }
            $payload += $n
            $frames += [math]::Floor($n / 12)
        } else {
            Start-Sleep -Milliseconds 10
        }
    }
    $elapsed = $sw.Elapsed.TotalSeconds
    $c.Close()

    [pscustomobject]@{
        Requested = $kbps
        Frames    = $frames
        Payload   = $payload
        Seconds   = [math]::Round($elapsed, 2)
        Measured  = [math]::Round(($payload * 8) / $elapsed / 1000, 1)
    }
}

$p = Start-Process $exe -ArgumentList "-p", "47810", "-n", "bench" -PassThru `
        -RedirectStandardOutput $log -RedirectStandardError "$log.err"
Start-Sleep -Seconds 2

try {
    # Staggered start so the second connection does not perturb the first sample.
    $a = Start-Job -ScriptBlock ${function:Measure-Client} -ArgumentList 47810, 256000, 6
    Start-Sleep -Milliseconds 700
    $b = Start-Job -ScriptBlock ${function:Measure-Client} -ArgumentList 47810, 64000, 5

    $ra = Receive-Job $a -Wait -AutoRemoveJob
    $rb = Receive-Job $b -Wait -AutoRemoveJob

    $ra, $rb | Format-Table -AutoSize
    "ratio 256k/64k = " + [math]::Round($ra.Measured / $rb.Measured, 2)
}
finally {
    if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force }
    "--- server log ---"
    Get-Content $log -ErrorAction SilentlyContinue | Select-Object -Last 5
}
