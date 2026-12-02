# repo root, resolved from this script's location
$repo = Split-Path $PSScriptRoot -Parent
# Launches the control panel, starts the server through the UI, attaches real
# clients, plays audio so the meter has signal, and captures the window.
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName System.Windows.Forms

Add-Type @"
using System;
using System.Runtime.InteropServices;
public class W {
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
}
"@

[W]::SetProcessDPIAware() | Out-Null

$root = "$repo"
$exe = "$root\build\openwire-gui.exe"
$out = "$root\docs"
New-Item -ItemType Directory -Force $out | Out-Null

Get-Process openwire-gui -ErrorAction SilentlyContinue | Stop-Process -Force
Get-Process powershell -ErrorAction SilentlyContinue |
    Where-Object { $_.Id -ne $PID -and $_.MainWindowTitle -eq "" } |
    Where-Object { $_.Path -and $_.StartTime -gt (Get-Date).AddMinutes(-5) } |
    ForEach-Object { $_.Id } | Out-Null
Start-Sleep -Milliseconds 400

$p = Start-Process $exe -PassThru
for ($i = 0; $i -lt 60 -and $p.MainWindowHandle -eq 0; $i++) {
    Start-Sleep -Milliseconds 150
    $p.Refresh()
}
$h = $p.MainWindowHandle
if ($h -eq 0) { throw "no window handle" }
"window: $h"

$wav = "C:\Windows\Media\Alarm01.wav"
if (-not (Test-Path $wav)) { $wav = (Get-ChildItem "C:\Windows\Media\*.wav" | Select-Object -First 1).FullName }
$player = New-Object Media.SoundPlayer $wav
$player.PlayLooping()
"audio: $(Split-Path $wav -Leaf)"

function Click-Client([int]$x, [int]$y) {
    $lp = [IntPtr](($y -shl 16) -bor ($x -band 0xFFFF))
    [W]::PostMessage($h, 0x0201, [IntPtr]1, $lp) | Out-Null
    Start-Sleep -Milliseconds 60
    [W]::PostMessage($h, 0x0202, [IntPtr]0, $lp) | Out-Null
}

# Start server through the UI button.
Click-Client 246 405
Start-Sleep -Milliseconds 1500

$listen = Get-NetTCPConnection -OwningProcess $p.Id -State Listen -ErrorAction SilentlyContinue |
          Select-Object -ExpandProperty LocalPort
"listening: $($listen -join ',')"
if (-not $listen) { throw "server did not start from the UI click" }

# Two real clients at different tiers.
$c1 = Start-Process powershell -ArgumentList "-NoProfile","-ExecutionPolicy","Bypass","-File","`"$root\scripts\client-hold.ps1`"","-Port","47810","-Kbps","256000","-Seconds","45" -PassThru -WindowStyle Hidden
Start-Sleep -Milliseconds 900
$c2 = Start-Process powershell -ArgumentList "-NoProfile","-ExecutionPolicy","Bypass","-File","`"$root\scripts\client-hold.ps1`"","-Port","47810","-Kbps","128000","-Seconds","45" -PassThru -WindowStyle Hidden
Start-Sleep -Seconds 5

$conns = Get-NetTCPConnection -LocalPort 47810 -State Established -ErrorAction SilentlyContinue
"established: $(($conns | Measure-Object).Count)"
if (-not $conns) { throw "clients never connected" }

function Grab([string]$file) {
    $r = New-Object W+RECT
    [W]::GetWindowRect($h, [ref]$r) | Out-Null
    $w = $r.R - $r.L; $ht = $r.B - $r.T
    $bmp = New-Object System.Drawing.Bitmap $w, $ht
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $hdc = $g.GetHdc()
    $ok = [W]::PrintWindow($h, $hdc, 2)
    $g.ReleaseHdc($hdc)
    $g.Dispose()
    if (-not $ok) {
        $bmp.Dispose()
        $bmp = New-Object System.Drawing.Bitmap $w, $ht
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        $g.CopyFromScreen($r.L, $r.T, 0, 0, (New-Object System.Drawing.Size $w, $ht))
        $g.Dispose()
    }
    $bmp.Save($file, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    "$file  $w x $ht"
}

Start-Sleep -Seconds 3
Grab "$out\panel-running.png"

# Stop state.
Click-Client 246 405
Start-Sleep -Milliseconds 1200
Grab "$out\panel-stopped.png"

Stop-Process -Id $c1.Id -Force -ErrorAction SilentlyContinue
Stop-Process -Id $c2.Id -Force -ErrorAction SilentlyContinue
$player.Stop()
Get-Process openwire-gui -ErrorAction SilentlyContinue | Stop-Process -Force
"done"
