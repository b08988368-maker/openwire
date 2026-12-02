# Holds one stream connection open so the panel has a real client to show.
param([int]$Port = 47810, [int]$Seconds = 40, [int]$Kbps = 256000)

$c = New-Object Net.Sockets.TcpClient
$c.NoDelay = $true
$c.Connect("127.0.0.1", $Port)
$s = $c.GetStream()

$hs = New-Object byte[] 24
[Text.Encoding]::ASCII.GetBytes("OWIRE1").CopyTo($hs, 0)
$hs[9] = 1                      # version
$hs[10] = 0                     # opus
$hs[11] = 2                     # channels
$hs[14] = 0xBB; $hs[15] = 0x80  # 48000
$rate = $Kbps
$hs[16] = [byte](($rate -shr 24) -band 0xFF)
$hs[17] = [byte](($rate -shr 16) -band 0xFF)
$hs[18] = [byte](($rate -shr 8) -band 0xFF)
$hs[19] = [byte]($rate -band 0xFF)
$hs[21] = 20
$s.Write($hs, 0, 24)
$s.Flush()

$ack = New-Object byte[] 16
$got = 0
while ($got -lt 16) {
    $r = $s.Read($ack, $got, 16 - $got)
    if ($r -le 0) { throw "closed during handshake" }
    $got += $r
}

$buf = New-Object byte[] 8192
$sw = [Diagnostics.Stopwatch]::StartNew()
$total = 0
while ($sw.Elapsed.TotalSeconds -lt $Seconds) {
    if ($s.DataAvailable) {
        $n = $s.Read($buf, 0, $buf.Length)
        if ($n -le 0) { break }
        $total += $n
    } else {
        Start-Sleep -Milliseconds 20
    }
}
"client done: $total bytes"
$c.Close()
