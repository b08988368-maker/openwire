# Verifies the UDP stream: handshake, ack, datagram continuity, bitrate, jitter.
#   -Codec 0  opus (default)   -Codec 1  raw s16le
param([int]$Codec = 0)
# repo root, resolved from this script's location
$repo = Split-Path $PSScriptRoot -Parent

$ErrorActionPreference = "Stop"

$exe = "$repo\build\openwire.exe"
$log = Join-Path $env:TEMP "ow-udp.log"
$tcpPort = 47810
$udpPort = $tcpPort + 2

function U16([byte[]]$b, [int]$o) { return ([int]$b[$o] * 256) + [int]$b[$o + 1] }
function U32([byte[]]$b, [int]$o) {
    return ([int64]$b[$o] * 16777216) + ([int64]$b[$o + 1] * 65536) +
           ([int64]$b[$o + 2] * 256) + [int64]$b[$o + 3]
}

# Real audio so the measurement is not Opus DTX on silence.
$wav = "C:\Windows\Media\Alarm01.wav"
if (-not (Test-Path $wav)) { $wav = (Get-ChildItem "C:\Windows\Media\*.wav" | Select-Object -First 1).FullName }
$player = New-Object Media.SoundPlayer $wav
$player.PlayLooping()

$p = Start-Process $exe -ArgumentList "-p", "$tcpPort", "-n", "bench" -PassThru `
        -RedirectStandardOutput $log -RedirectStandardError "$log.err"
Start-Sleep -Seconds 3

try {
    # ---- discovery must now advertise the udp port
    $d = New-Object Net.Sockets.UdpClient
    $d.Client.ReceiveTimeout = 2000
    $q = [Text.Encoding]::ASCII.GetBytes("OWIRE1?")
    [void]$d.Send($q, $q.Length, (New-Object Net.IPEndPoint([Net.IPAddress]::Loopback, 47811)))
    $remote = New-Object Net.IPEndPoint([Net.IPAddress]::Any, 0)
    "discovery: " + [Text.Encoding]::ASCII.GetString($d.Receive([ref]$remote)).Trim()
    $d.Close()

    # ---- udp handshake
    $u = New-Object Net.Sockets.UdpClient
    $u.Client.ReceiveTimeout = 2000
    $ep = New-Object Net.IPEndPoint([Net.IPAddress]::Loopback, $udpPort)

    $kbps = 256000
    $hs = New-Object byte[] 24
    [Text.Encoding]::ASCII.GetBytes("OWIRE2").CopyTo($hs, 0)
    $hs[9] = 2
    $hs[10] = [byte]$Codec
    $hs[11] = 2
    $hs[14] = 0xBB; $hs[15] = 0x80
    $hs[16] = [byte](($kbps -shr 24) -band 0xFF)
    $hs[17] = [byte](($kbps -shr 16) -band 0xFF)
    $hs[18] = [byte](($kbps -shr 8) -band 0xFF)
    $hs[19] = [byte]($kbps -band 0xFF)
    $hs[21] = 20
    [void]$u.Send($hs, $hs.Length, $ep)

    $from = New-Object Net.IPEndPoint([Net.IPAddress]::Any, 0)
    $ack = $u.Receive([ref]$from)
    "ack: " + [Text.Encoding]::ASCII.GetString($ack, 0, 8) +
        "  rate=" + (U32 $ack 8) + "  samples=" + (U16 $ack 12) + "  ch=" + (U16 $ack 14)

    # ---- collect
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $lastSeq = -1
    $count = 0
    $payload = 0
    $gaps = 0
    $dups = 0
    $sizes = @()
    $arrivals = New-Object System.Collections.Generic.List[double]
    $ping = [Text.Encoding]::ASCII.GetBytes("PING")
    $nextPing = 0.0

    while ($sw.Elapsed.TotalSeconds -lt 5) {
        if ($sw.Elapsed.TotalSeconds -ge $nextPing) {
            [void]$u.Send($ping, 4, $ep)
            $nextPing += 2.0
        }
        if ($u.Available -le 0) { Start-Sleep -Milliseconds 2; continue }
        $pkt = $u.Receive([ref]$from)
        if ($pkt.Length -lt 12) { continue }

        $seq = U32 $pkt 0
        $len = U16 $pkt 8
        $arrivals.Add($sw.Elapsed.TotalMilliseconds)

        if ($lastSeq -ge 0) {
            $delta = $seq - $lastSeq
            if ($delta -eq 0) { $dups++ }
            elseif ($delta -gt 1) { $gaps += ($delta - 1) }
        }
        $lastSeq = $seq
        $count++
        $payload += $len
        if ($sizes.Count -lt 8) { $sizes += $len }
    }
    $elapsed = $sw.Elapsed.TotalSeconds
    $u.Close()

    # RFC3550-style interarrival jitter
    $jit = 0.0
    for ($i = 1; $i -lt $arrivals.Count; $i++) {
        $diff = [math]::Abs(($arrivals[$i] - $arrivals[$i - 1]) - 20.0)
        $jit += ($diff - $jit) / 16.0
    }

    "datagrams : $count in $([math]::Round($elapsed,2))s"
    "bitrate   : $([math]::Round(($payload * 8) / $elapsed / 1000, 1)) kbps  (codec $(if($Codec -eq 1){"pcm"}else{"opus $($kbps/1000)"}))"
    "loss      : $gaps missing, $dups duplicates, last seq $lastSeq"
    "jitter    : $([math]::Round($jit,2)) ms (deviation from 20 ms cadence)"
    "sizes     : $($sizes -join ', ')"
}
finally {
    $player.Stop()
    if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force }
    "--- server log ---"
    Get-Content $log -ErrorAction SilentlyContinue | Select-Object -First 6
}
