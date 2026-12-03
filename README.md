# OpenWire

Plays your PC's audio on your phone over the local network. Windows server, Android app. No account, no ads, no telemetry.

![panel](docs/panel-running.png)

## What it does

- Captures whatever Windows is playing (WASAPI loopback), encodes it, sends it over UDP.
- The phone plays it. Several phones can listen at once, each on its own bitrate.
- Opus by default. If the phone's Opus decoder is broken, the app falls back to raw PCM on its own.
- Discovery is multicast. When a router blocks that, type the address from the panel into the app.

## Quick start

1. Run `openwire-gui.exe`. Allow it through the firewall on the Private profile, TCP and UDP, ports 47810-47811.
2. Press **Start**.
3. Install `OpenWire-1.7.apk` on the phone, open it, pick the server, **Connect**.

If no server shows up, the panel header prints the address to type in by hand.

## Delay

Typical delay, measured at the headphone jack on the PC. Numbers move a little with the audio device and the CPU:

| stage | ms |
|---|---|
| capture buffer | 22 |
| server send backlog | 10 |
| phone jitter buffer | 40-60 |
| AudioTrack buffer | 40 |

Around 120 ms total. Bluetooth adds 150-250 ms on top and no software can take that away. Wired headphones or the phone speaker are much lower.

The jitter buffer stays shallow by shaving a few samples off each frame (0.2-0.6%) when it is running deep, instead of dropping whole frames. Same effect on the queue, no click.

## Build the server

MinGW-w64 g++ 14.2, CMake 3.30, Opus 1.4 built from source.

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build-server.ps1
```

MSVC with vcpkg:

```bash
vcpkg install opus:x64-windows
cmake -B build -DCMAKE_TOOLCHAIN_FILE=C:/vcpkg/scripts/buildsystems/vcpkg.cmake
cmake --build build --config Release
```

## Build the app

JDK 17, Android SDK 35, Gradle 8.9.

```bash
cd android
gradle assembleRelease
adb install -r app/build/outputs/apk/release/app-release.apk
```

## Protocol

```
discovery  UDP 47811  "OWIRE1?"  ->  "OWIRE2 <name> <tcp> <rate> <ch> <udp> <codecs>"

handshake  24 bytes to <udp> or <tcp>
  0..4   "OWIRE"     5  version ('1' tcp, '2' udp)
  8..9   version      10 codec (0 opus, 1 pcm)   11 channels
  12..15 rate         16..19 bitrate            20..21 frame ms

data       12 byte header + payload, one datagram per frame
  0..3 seq   4..7 timestamp ms   8..9 length   10..11 flags
```

## Changes in 1.7

- Capture buffer cut from 60 ms to 20 ms. It was the biggest single delay on the PC.
- Send backlog capped at 4 frames instead of 5, so a capture burst cannot bank 100 ms.
- Jitter buffer capped and walked down to target. Before this it could only grow, so one stall set the delay for the whole session.
- Queue drains by resampling, not by dropping frames. Dropping was audible.
- 10 ms frames are not used. Halving the frame halves the buffer in milliseconds, and most Wi-Fi links cannot hold a window that shallow.
- Low-latency AudioTrack on wired and speaker output; the plain path stays on Bluetooth, where the fast track only causes underruns.
- Phone log line now reports `late`, `trim`, `hole`, `starve`, `pop` next to the counters, so a bad stream can be traced to one stage.

## Notes

- Closing the panel hides it to the tray. Double-click restores, right-click quits.
- Settings live in `%APPDATA%\OpenWire\settings.ini`.
- Server handles up to 16 clients, 5 s to complete the handshake.
- The app reconnects with backoff from 400 ms to 5 s.

Windows 10 or 11. Android 8 or newer.
