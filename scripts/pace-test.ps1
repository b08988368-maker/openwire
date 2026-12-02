# Measures the arrival cadence of the UDP stream to the microsecond.
# udp-test.ps1 polls with Start-Sleep 2ms, which quantises arrivals and hides
# burst patterns. This uses a spin on socket availability instead.
#   -Codec 0  opus   -Codec 1  raw s16le
param([int]$Codec = 0)
# repo root, resolved from this script's location
$repo = Split-Path $PSScriptRoot -Parent

$ErrorActionPreference = "Stop"

Add-Type @"
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Net;
using System.Net.Sockets;
using System.Text;

public class Pace {
    public static string Run(int codec, int port, int seconds) {
        var ep = new IPEndPoint(IPAddress.Loopback, port);
        var s = new UdpClient();
        s.Client.ReceiveTimeout = 3000;

        var hs = new byte[24];
        Encoding.ASCII.GetBytes("OWIRE2").CopyTo(hs, 0);
        hs[9] = 2;
        hs[10] = (byte)codec;
        hs[11] = 2;
        hs[14] = 0xBB; hs[15] = 0x80;
        int kbps = 256000;
        hs[16] = (byte)((kbps >> 24) & 0xFF);
        hs[17] = (byte)((kbps >> 16) & 0xFF);
        hs[18] = (byte)((kbps >> 8) & 0xFF);
        hs[19] = (byte)(kbps & 0xFF);
        hs[21] = 20;
        s.Send(hs, hs.Length, ep);

        var from = new IPEndPoint(IPAddress.Any, 0);
        s.Receive(ref from);

        var marks = new List<double>(600);
        var ping = Encoding.ASCII.GetBytes("PING");
        var buf = new byte[9000];
        var sock = s.Client;
        var sw = Stopwatch.StartNew();
        double nextPing = 0;

        while (sw.Elapsed.TotalSeconds < seconds) {
            if (sw.Elapsed.TotalSeconds >= nextPing) {
                s.Send(ping, 4, ep);
                nextPing += 2.0;
            }
            if (sock.Available <= 0) { System.Threading.Thread.SpinWait(150); continue; }
            sock.Receive(buf);
            marks.Add(sw.Elapsed.TotalMilliseconds);
        }
        s.Close();

        var sb = new StringBuilder();
        int frames = marks.Count;
        sb.AppendLine("datagrams : " + frames + " in " + seconds + "s");

        double sum = 0, sum2 = 0, min = 1e9, max = 0;
        int burst = 0, hole = 0;
        for (int i = 1; i < frames; i++) {
            double d = marks[i] - marks[i - 1];
            sum += d; sum2 += d * d;
            if (d < min) min = d;
            if (d > max) max = d;
            if (d < 10.0) burst++;
            if (d > 30.0) hole++;
        }
        int n = frames - 1;
        if (n > 0) {
            double mean = sum / n;
            double var = Math.Max(0, (sum2 / n) - (mean * mean));
            sb.AppendLine("interval  : mean " + mean.ToString("F2") + " ms  sd " +
                          Math.Sqrt(var).ToString("F2") + " ms");
            sb.AppendLine("range     : min " + min.ToString("F2") + " ms   max " +
                          max.ToString("F2") + " ms");
            sb.AppendLine("bursts    : " + burst + " fast (<10ms)   " + hole +
                          " stalls (>30ms)");
        }
        return sb.ToString();
    }
}
"@

$repo = "$repo"
$log = Join-Path $env:TEMP "ow-pace.log"

Get-Process openwire* -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Milliseconds 500

$wav = "C:\Windows\Media\Alarm01.wav"
if (-not (Test-Path $wav)) { $wav = (Get-ChildItem "C:\Windows\Media\*.wav" | Select-Object -First 1).FullName }
$player = New-Object Media.SoundPlayer $wav
$player.PlayLooping()

$p = Start-Process "$repo\build\openwire.exe" -ArgumentList "-p", "47810", "-n", "bench" -PassThru `
        -RedirectStandardOutput $log -RedirectStandardError "$log.err"
Start-Sleep -Seconds 3

try {
    "codec " + $(if ($Codec -eq 1) { "pcm (raw s16le)" } else { "opus 256" })
    [Pace]::Run($Codec, 47812, 5)
}
finally {
    $player.Stop()
    if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force }
}
