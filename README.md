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
3. Install `OpenWire-2.0.apk` on the phone, open it, pick the server, **Connect**.

If no server shows up, the panel header prints the address to type in by hand.

## Delay

Typical delay, measured at the headphone jack on the PC. Numbers move a little with the audio device and the CPU:

| stage | ms |
|---|---|
| capture buffer | 22 |
| server send backlog | 10 |
| phone jitter buffer | 40-80 |
| AudioTrack buffer | 40 |

Around 110-150 ms total. Bluetooth adds 150-250 ms on top and no software can take that away. Wired headphones or the phone speaker are much lower.

Nothing is cut out of a frame once playback has started. Trimming a few bytes off each frame to drain the queue splices the waveform 50 times a second, which is heard as a buzz; dropping whole frames is heard as a skip. The queue is set when the stream opens and left alone. A frame that never arrives is filled by repeating the previous one, because a silence hole is more audible than a repeat.

## Modes

| mode | queue | track buffer | use |
|---|---|---|---|
| Music | 60 ms | 40 ms | music; the queue may grow if the link is lossy |
| Video | 40 ms | 40 ms | video; the queue may grow |
| Game | 40 ms, pinned | 40 ms | games, lowest delay; music can crackle because the queue never grows |

The mode is read when the stream opens, so set it before pressing Connect.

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

## Changes in 2.0

- Three presets: Music, Video, Game. They only move the queue depth; the audio path is identical in all three.
- The queue no longer trims or shaves during playback. Both were audible on music: a shave is a splice at the frame boundary, a trim is a skip.
- A starved frame repeats the previous one instead of writing silence, so a short Wi-Fi stall is a repeat and not a hole.
- The UDP receive thread runs at audio priority. A late socket read was the reason the queue had to sit 80 ms deep.
- The AudioTrack buffer has a floor of two frames. One frame underruns on a Bluetooth route and the stream breaks up.
- The panel groups MODE, CODEC and QUALITY in one card with a single live summary line.

## Notes

- Closing the panel hides it to the tray. Double-click restores, right-click quits.
- Settings live in `%APPDATA%\OpenWire\settings.ini`.
- Server handles up to 16 clients, 5 s to complete the handshake.
- The app reconnects with backoff from 400 ms to 5 s.

Windows 10 or 11. Android 8 or newer.
