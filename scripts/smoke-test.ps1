# repo root, resolved from this script's location
$repo = Split-Path $PSScriptRoot -Parent
# End-to-end smoke test for openwire.exe: discovery, handshake, Opus frames.
$ErrorActionPreference = "Stop"
$exe = "$repo\build\openwire.exe"
$log = Join-Path $env:TEMP "openwire-smoke.log"
$p = Start-Process $exe -ArgumentList "-p","47810","-n","bench" -PassThru `
        -RedirectStandardOutput $log -RedirectStandardError "$log.err"
Start-Sleep -Seconds 3

function U16([byte[]]$b, [int]$o) { return ([int]$b[$o] * 256) + [int]$b[$o + 1] }
function U32([byte[]]$b, [int]$o) {
    return ([int64]$b[$o] * 16777216) + ([int64]$b[$o + 1] * 65536) +
           ([int64]$b[$o + 2] * 256) + [int64]$b[$o + 3]
}
function Read-Exact($stream, [int]$n) {
    $buf = New-Object byte[] $n
    $got = 0
    while ($got -lt $n) {
        $r = $stream.Read($buf, $got, $n - $got)
        if ($r -le 0) { throw "socket closed after $got/$n bytes" }
        $got += $r
    }
    return ,$buf
}

try {
    "alive: " + (-not $p.HasExited)
    "tcp listen: " + ((Get-NetTCPConnection -OwningProcess $p.Id -State Listen -ErrorAction SilentlyContinue |
                       Select-Object -ExpandProperty LocalPort) -join ',')
    "udp bound:  " + ((Get-NetUDPEndpoint -OwningProcess $p.Id -ErrorAction SilentlyContinue |
                       Select-Object -ExpandProperty LocalPort) -join ',')

    $u = New-Object Net.Sockets.UdpClient
    $u.Client.ReceiveTimeout = 2000
    $q = [Text.Encoding]::ASCII.GetBytes("OWIRE1?")
    [void]$u.Send($q, $q.Length, (New-Object Net.IPEndPoint([Net.IPAddress]::Loopback, 47811)))
    $remote = New-Object Net.IPEndPoint([Net.IPAddress]::Any, 0)
    "discovery: " + [Text.Encoding]::ASCII.GetString($u.Receive([ref]$remote)).Trim()
    $u.Close()

    $c = New-Object Net.Sockets.TcpClient
    $c.NoDelay = $true
    $c.Connect("127.0.0.1", 47810)
    $s = $c.GetStream()

    $hs = New-Object byte[] 24
    [Text.Encoding]::ASCII.GetBytes("OWIRE1").CopyTo($hs, 0)
    $hs[9] = 1
    $hs[10] = 0
    $hs[11] = 2
    $hs[15] = 0x80
    $hs[14] = 0xBB
    $hs[17] = 1
    $hs[18] = 0xF4
    $hs[21] = 20
    $s.Write($hs, 0, 24)
    $s.Flush()

    $ack = Read-Exact $s 16
    "ack: " + [Text.Encoding]::ASCII.GetString($ack, 0, 8) +
        "  rate=" + (U32 $ack 8) +
        "  samples=" + (U16 $ack 12) +
        "  ch=" + (U16 $ack 14)

    $frames = 0
    $bytes = 0
    $first = $null
    $sw = [Diagnostics.Stopwatch]::StartNew()
    while ($frames -lt 25 -and $sw.Elapsed.TotalSeconds -lt 6) {
        $h = Read-Exact $s 12
        $seq = U32 $h 0
        $len = U16 $h 8
        if ($len -le 0 -or $len -gt 4000) { throw "bad frame length $len" }
        $payload = Read-Exact $s $len
        if ($null -eq $first) { $first = [BitConverter]::ToString($payload[0..7]) }
        $frames++
        $bytes += $len
    }
    $elapsed = $sw.Elapsed.TotalSeconds
    $s.Close(); $c.Close()

    "frames=$frames bytes=$bytes in $([math]::Round($elapsed,2))s  -> $([math]::Round($frames/$elapsed,1)) pkt/s"
    "first payload bytes: $first"
}
finally {
    if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force }
    "--- server log ---"
    Get-Content $log -ErrorAction SilentlyContinue | Select-Object -First 8
    $err = Get-Content "$log.err" -ErrorAction SilentlyContinue
    if ($err) { "stderr: " + ($err | Select-Object -First 3) }
}
