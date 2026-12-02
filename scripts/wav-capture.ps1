# Captures the UDP stream to a WAV and measures the waveform, so "it sounds
# wrong" becomes numbers: peak, RMS, clipped samples, and the largest
# sample-to-sample jump (a discontinuity detector).
#
#   -Codec 0  opus   -Codec 1  raw s16le
param(
    [int]$Codec = 1,
    [int]$Seconds = 3,
    [int]$Port = 47812,
    [string]$Out = "$env:TEMP\ow-capture.wav"
)
$ErrorActionPreference = "Stop"

Add-Type @"
using System;
using System.Collections.Generic;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Text;

public class Cap {
    public static string Run(int codec, int seconds, int port, string outPath) {
        var ep = new IPEndPoint(IPAddress.Loopback, port);
        var s = new UdpClient();
        // Short timeout so the keepalive below runs on schedule. The server
        // drops a UDP client it has not heard from in 6 s, which is why every
        // capture used to stop dead at six seconds.
        s.Client.ReceiveTimeout = 500;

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

        var pcm = new MemoryStream(seconds * 192000 + 65536);
        var frames = 0;
        var badLen = 0;
        var gaps = 0;
        long lastSeq = -1;
        var stop = DateTime.UtcNow.AddSeconds(seconds);
        var ping = Encoding.ASCII.GetBytes("PING");
        var nextPing = DateTime.UtcNow;
        while (DateTime.UtcNow < stop) {
            if (DateTime.UtcNow >= nextPing) {
                try { s.Send(ping, ping.Length, ep); } catch { }
                nextPing = DateTime.UtcNow.AddSeconds(2);
            }
            byte[] dg;
            try { dg = s.Receive(ref from); } catch (SocketException) { continue; }
            if (dg.Length < 12) continue;
            // Header is big-endian: seq(4) ts(4) len(2) flags(2).
            int len = (dg[8] << 8) | dg[9];
            if (len <= 0 || 12 + len > dg.Length) { badLen++; continue; }
            long seq = (uint)((dg[0] << 24) | (dg[1] << 16) | (dg[2] << 8) | dg[3]);
            if (lastSeq >= 0 && seq != lastSeq + 1) gaps++;
            lastSeq = seq;
            pcm.Write(dg, 12, len);
            frames++;
        }
        s.Close();

        var data = pcm.ToArray();

        // 16-bit stereo analysis.
        long n = data.Length / 2;
        double sumSq = 0;
        int peak = 0, clipped = 0, maxDelta = 0, prev = 0, zeros = 0;
        int runZero = 0, maxZeroRun = 0;
        for (long i = 0; i < n; i++) {
            int v = (short)(data[i * 2] | (data[i * 2 + 1] << 8));
            int a = Math.Abs(v);
            if (a > peak) peak = a;
            if (a >= 32760) clipped++;
            if (v == 0) { zeros++; runZero++; if (runZero > maxZeroRun) maxZeroRun = runZero; }
            else runZero = 0;
            sumSq += (double)v * v;
            if (i > 0) { int d = Math.Abs(v - prev); if (d > maxDelta) maxDelta = d; }
            prev = v;
        }
        double rms = n > 0 ? Math.Sqrt(sumSq / n) : 0;

        // 44-byte WAV header, 48 kHz stereo 16-bit.
        using (var fs = new FileStream(outPath, FileMode.Create, FileAccess.Write)) {
            var bw = new BinaryWriter(fs);
            int byteRate = 48000 * 4;
            bw.Write(Encoding.ASCII.GetBytes("RIFF"));
            bw.Write(36 + data.Length);
            bw.Write(Encoding.ASCII.GetBytes("WAVEfmt "));
            bw.Write(16); bw.Write((short)1); bw.Write((short)2);
            bw.Write(48000); bw.Write(byteRate);
            bw.Write((short)4); bw.Write((short)16);
            bw.Write(Encoding.ASCII.GetBytes("data"));
            bw.Write(data.Length);
            bw.Write(data);
            bw.Close();
        }

        return string.Format(
            "frames   : {0}  ({1:F1} /s)\n" +
            "samples  : {2}\n" +
            "duration : {3:F2} s of audio\n" +
            "peak     : {4}  ({5:F1} dBFS)\n" +
            "rms      : {6:F0}  ({7:F1} dBFS)\n" +
            "clipped  : {8}\n" +
            "maxDelta : {9}   <- a clean 440 Hz tone steps about 460\n" +
            "zeros    : {10}  (longest run {11})\n" +
            "seq gaps : {12}\n" +
            "bad len  : {13}\n" +
            "wav      : {14}",
            frames, frames / (double)seconds, n, n / 96000.0,
            peak, peak > 0 ? 20 * Math.Log10(peak / 32768.0) : -99,
            rms, rms > 0 ? 20 * Math.Log10(rms / 32768.0) : -99,
            clipped, maxDelta, zeros, maxZeroRun, gaps, badLen, outPath);
    }
}
"@

[Cap]::Run($Codec, $Seconds, $Port, $Out)
