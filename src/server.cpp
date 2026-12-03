#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#include <windows.h>
#include <mmsystem.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <opus/opus.h>
#include <wrl/client.h>

#include "server.h"
#include "wasapi_loopback.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

namespace {

constexpr uint16_t kDiscoveryPort = 47811;
constexpr char     kGroup[]       = "239.255.42.99";
constexpr uint32_t kRate          = 48000;
constexpr uint16_t kChannels      = 2;
constexpr uint32_t kFrameMs       = 20;
constexpr uint32_t kFrameSamples  = kRate * kFrameMs / 1000;
constexpr size_t   kMaxQueued     = 8;
constexpr size_t   kMaxClients    = 16;
constexpr uint32_t kMinKbps       = 6000;
constexpr uint32_t kKbpsStep      = 32000;
// A loopback endpoint delivers nothing while the desktop is idle, so the pacer
// cannot wait for captured data to appear before it starts sending.
constexpr int      kPrimeTicks    = 5;
constexpr uint16_t kUdpOffset     = 2;      // UDP stream lives on tcp port + 2

// MinGW ships mstcpip.h without this one; it is a plain WSAIOW code.
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

// Windows 10 1803. Older SDK headers do not declare it.
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
constexpr uint64_t kUdpTimeoutMs  = 6000;

// PKEY_Device_FriendlyName defined locally: MinGW declares the DEFINE_PROPERTYKEY
// symbol but does not export it, and MSVC gets it from uuid.lib.
const PROPERTYKEY kFriendlyName = {
    {0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}},
    14
};

uint64_t nowMs() { return GetTickCount64(); }

inline void put16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v >> 8); p[1] = uint8_t(v); }
inline void put32(uint8_t* p, uint32_t v) {
    p[0] = uint8_t(v >> 24); p[1] = uint8_t(v >> 16); p[2] = uint8_t(v >> 8); p[3] = uint8_t(v);
}
inline uint16_t get16(const uint8_t* p) { return uint16_t((p[0] << 8) | p[1]); }
inline uint32_t get32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

bool recvAll(SOCKET s, uint8_t* buf, int len) {
    while (len > 0) {
        const int n = recv(s, reinterpret_cast<char*>(buf), len, 0);
        if (n <= 0) return false;
        buf += n; len -= n;
    }
    return true;
}

bool sendAll(SOCKET s, const uint8_t* buf, int len) {
    while (len > 0) {
        const int n = send(s, reinterpret_cast<const char*>(buf), len, 0);
        if (n <= 0) return false;
        buf += n; len -= n;
    }
    return true;
}

struct Packet {
    uint32_t seq = 0;
    uint32_t ts = 0;
    std::vector<uint8_t> data;
};

// Tier key for the raw s16le stream. Bitrates never reach this value, so one
// integer keys both codec families.
constexpr uint32_t kPcmKey = 0xFFFFFFFFu;

struct Client {
    SOCKET s = INVALID_SOCKET;
    sockaddr_in addr{};
    bool udp = false;
    uint8_t codec = 0;          // 0 = opus, 1 = pcm s16le
    std::string ip;
    uint32_t kbps = 128000;
    uint64_t sinceMs = 0;
    std::atomic<uint64_t> lastSeen{0};
    std::atomic<uint64_t> packets{0};
    std::atomic<uint64_t> bytes{0};
    std::atomic<bool> alive{true};
    std::mutex m;
    std::condition_variable cv;
    std::deque<Packet> q;
};

}  // namespace

struct Server::Impl {
    std::atomic<bool> running{false};
    std::atomic<uint32_t> maxKbps{510000};

// Linear output gain applied before encoding. Cheap Bluetooth receivers and
// small TWS drivers run out of excursion long before the signal clips
// digitally: bass-heavy material at full scale turns the vocal to mud while
// tones and speech stay clean. Trimming here is the only lever that does not
// need a client rebuild.
std::atomic<float> outGain{1.0f};
    std::atomic<float> level{0.f};
    std::atomic<uint64_t> frames{0};
    std::atomic<uint64_t> bytesOut{0};
    std::atomic<uint64_t> startedAt{0};
    std::atomic<uint16_t> port{47810};

    std::string name = "openwire";
    std::wstring deviceId;

    LogFn logger;
    mutable std::mutex logMu;

    WasapiLoopback capture;
    std::thread discoveryThread;
    std::thread acceptThread;
    std::thread udpThread;
    // Written by the worker thread that owns each socket, read by the pacer and
    // by stop(): plain SOCKETs here are a data race on a 64-bit handle.
    std::atomic<SOCKET> listenSock{INVALID_SOCKET};
    std::atomic<SOCKET> discoSock{INVALID_SOCKET};
    std::atomic<SOCKET> udpSock{INVALID_SOCKET};
    std::atomic<uint16_t> udpPort{47812};
    uint64_t lastSweep = 0;

    // start() must not report success before the three sockets are bound. The
    // binds happen on worker threads, so the result is posted back here.
    std::mutex readyMu;
    std::condition_variable readyCv;
    int readyCount = 0;
    bool bindFailed = false;
    void reportBind(bool ok) {
        std::lock_guard lk(readyMu);
        if (!ok) bindFailed = true;
        ++readyCount;
        readyCv.notify_all();
    }

    // Client threads were detached, so stop() could return and ~Impl free this
    // object while a client loop was still reading `running`, `hubMu` and
    // `clients`. Own them, join them, and prune finished ones as they retire -
    // a joined-but-retained std::thread still holds a thread handle.
    struct ClientThread {
        std::thread t;
        std::atomic<bool> done{false};
    };
    std::mutex clientThreadsMu;
    std::vector<std::unique_ptr<ClientThread>> clientThreads;

    // Caller holds clientThreadsMu.
    void reapClientThreads() {
        for (auto it = clientThreads.begin(); it != clientThreads.end();) {
            if ((*it)->done.load()) {
                if ((*it)->t.joinable()) (*it)->t.join();
                it = clientThreads.erase(it);
            } else {
                ++it;
            }
        }
    }

    std::mutex hubMu;
    std::vector<std::shared_ptr<Client>> clients;

    std::mutex encMu;
    std::map<uint32_t, OpusEncoder*> encoders;

    // Capture only appends samples here. The pacer takes exactly one frame per
    // kFrameMs off the front of this buffer, and pads with silence when the
    // device handed over less than a full frame.
    //
    // Why: WASAPI delivers whatever the endpoint's period dictates, and a
    // loopback stream delivers nothing at all while nothing renders. Driving the
    // network clock from the device meant the send rate followed the device -
    // measured at 30 frames/s on a 48 kHz endpoint, so 40% of the audio never
    // existed and the phone heard it as permanent stutter.
    std::mutex pendMu;
    std::condition_variable pendCv;
    std::vector<float> pending;
    uint32_t seq = 0;
    std::atomic<uint64_t> capSamples{0};
    std::atomic<uint64_t> paddedSamples{0};

    struct OutItem {
        uint32_t key;
        uint32_t seq;
        uint32_t ts;
        std::vector<uint8_t> dg;
    };
    struct OutFrame {
        std::deque<OutItem> items;
    };
    std::thread senderThread;
    std::atomic<uint64_t> droppedFrames{0};
    std::atomic<uint64_t> pacerTicks{0};
    std::atomic<uint64_t> pacerLate{0};
    std::atomic<int64_t> pacerMaxLateUs{0};
    std::mutex paceMu;
    PaceWindow paceWin;
    int64_t paceLastUs = 0;

    void logLine(const std::string& s) {
        std::lock_guard lk(logMu);
        if (logger) logger(s);
    }

    // The bitrate arrives from the client. Each distinct value used to create a
    // permanent Opus encoder and a permanent entry in the per-frame encode loop,
    // so 40 clients asking for 40 rates meant 40 encodes every 20 ms. Pin the
    // ladder: at most a handful of live encoders regardless of what is asked for.
    static uint32_t quantizeKbps(uint32_t v, uint32_t cap) {
        const uint32_t hi = std::max<uint32_t>(kMinKbps, cap);
        v = std::clamp(v, uint32_t(kMinKbps), hi);
        const uint32_t q = ((v + kKbpsStep / 2) / kKbpsStep) * kKbpsStep;
        return std::clamp(q, uint32_t(kMinKbps), hi);
    }

    OpusEncoder* encoderFor(uint32_t kbps) {
        std::lock_guard lk(encMu);
        auto it = encoders.find(kbps);
        if (it != encoders.end()) return it->second;

        int err = OPUS_OK;
        OpusEncoder* e = opus_encoder_create(kRate, kChannels, OPUS_APPLICATION_AUDIO, &err);
        if (err != OPUS_OK || !e) {
            logLine("opus encoder failed for " + std::to_string(kbps));
            return nullptr;
        }
        opus_encoder_ctl(e, OPUS_SET_BITRATE(int(kbps)));
        opus_encoder_ctl(e, OPUS_SET_COMPLEXITY(10));
        opus_encoder_ctl(e, OPUS_SET_SIGNAL(OPUS_SIGNAL_MUSIC));
        // Constrained VBR spends bits where the music needs them and keeps the
        // average near the requested tier; CBR was leaving quality on the table.
        opus_encoder_ctl(e, OPUS_SET_VBR(1));
        opus_encoder_ctl(e, OPUS_SET_VBR_CONSTRAINT(1));
        opus_encoder_ctl(e, OPUS_SET_BANDWIDTH(OPUS_BANDWIDTH_FULLBAND));
        opus_encoder_ctl(e, OPUS_SET_LSB_DEPTH(24));
        // No in-band FEC: MediaCodec's Opus decoder never asks for the redundancy,
        // so those bits were paid for and thrown away.
        opus_encoder_ctl(e, OPUS_SET_INBAND_FEC(0));
        opus_encoder_ctl(e, OPUS_SET_PACKET_LOSS_PERC(0));
        encoders[kbps] = e;
        return e;
    }

    void freeEncoders() {
        std::lock_guard lk(encMu);
        for (auto& kv : encoders) opus_encoder_destroy(kv.second);
        encoders.clear();
    }

    std::vector<uint32_t> activeTiers() {
        std::lock_guard lk(hubMu);
        std::vector<uint32_t> t;
        for (auto& c : clients) if (c->alive) t.push_back(keyOf(*c));
        std::sort(t.begin(), t.end());
        t.erase(std::unique(t.begin(), t.end()), t.end());
        return t;
    }

    static uint32_t keyOf(const Client& c) { return c.codec == 1 ? kPcmKey : c.kbps; }

    // 12-byte header + payload, built once per frame and shared by every client
    // on that tier.
    static std::vector<uint8_t> buildDatagram(uint32_t seqNo, uint32_t ts,
                                              const uint8_t* p, int n) {
        std::vector<uint8_t> dg(size_t(n) + 12);
        put32(dg.data() + 0, seqNo);
        put32(dg.data() + 4, ts);
        put16(dg.data() + 8, uint16_t(n));
        put16(dg.data() + 10, 0);
        if (n > 0) std::memcpy(dg.data() + 12, p, size_t(n));
        return dg;
    }

    void deliver(const OutFrame& frame) {
        const uint64_t now = nowMs();
        std::lock_guard lk(hubMu);

        for (const auto& item : frame.items) {
            for (auto& c : clients) {
                if (!c->alive || keyOf(*c) != item.key) continue;

                if (c->udp) {
                    // Fire and forget: a full socket buffer means the link is
                    // gone, not that we should stall the pacer waiting on it.
                    sendto(udpSock, reinterpret_cast<const char*>(item.dg.data()),
                           int(item.dg.size()), 0,
                           reinterpret_cast<const sockaddr*>(&c->addr), sizeof c->addr);
                    c->packets.fetch_add(1);
                    c->bytes.fetch_add(uint64_t(item.dg.size()) - 12);
                    bytesOut.fetch_add(uint64_t(item.dg.size()) - 12);
                    continue;
                }

                {
                    std::lock_guard cl(c->m);
                    if (c->q.size() >= kMaxQueued) c->q.pop_front();
                    c->q.push_back(Packet{item.seq, item.ts,
                                          std::vector<uint8_t>(item.dg.begin() + 12,
                                                               item.dg.end())});
                }
                c->cv.notify_one();
            }
        }

        if (now - lastSweep > 1000) {
            lastSweep = now;
            sweepUdpLocked(now);
        }
    }

    void senderLoop() {
        using clock = std::chrono::steady_clock;
        const auto period = std::chrono::milliseconds(kFrameMs);
        auto next = clock::now();

        // A condition_variable sleep on Windows resolves to the system timer
        // quantum, 15.6 ms by default. A 20 ms tick then lands at 20 ms or 35 ms,
        // alternating, and the phone hears that as permanent stutter.
        HANDLE tick = CreateWaitableTimerExW(nullptr, nullptr,
                                             CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                             TIMER_ALL_ACCESS);
        if (!tick) {
            // Pre-1803 Windows: a 1 ms system timer is still far better than the
            // default quantum.
            timeBeginPeriod(1);
            std::fprintf(stderr, "pacer: no high-resolution timer, using 1 ms system timer\n");
        }

        // Pro Audio gives this thread a guaranteed slice ahead of normal work.
        // Without it the pacer competes with the audio engine and the desktop and
        // loses a millisecond here and there.
        DWORD mmTask = 0;
        HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &mmTask);

        // Sleep the bulk of the period, then spin the tail. Neither a condition
        // variable nor a high-resolution timer alone landed a 20 ms tick cleanly
        // on this machine; the spin is what makes 20 ms actually 20 ms.
        const auto spin = std::chrono::milliseconds(2);

        const size_t frameFloats = size_t(kFrameSamples) * kChannels;
        std::vector<float> frame(frameFloats);

        // Bound on what capture may bank. 60 ms of device buffer hands over at
        // most three frames at once, so five is headroom without holding a
        // quarter second of audio the listener would hear as delay.
        const size_t maxPending = frameFloats * 4;

        // Capture arrives in device periods (10 ms here) while the pacer ticks
        // every 20 ms, so at tick time `pending` can legitimately hold less than
        // one frame. Padding that gap with zeros punches a hole in the music and
        // is heard as crackle - measured at six holes per 7 s before this.
        // Banking two frames before the first send means the buffer can never
        // dip below one afterwards, at the cost of 40 ms once at start.
        bool primed = false;
        int primeTicks = 0;

        while (running) {
            auto now = clock::now();
            if (next - now > spin) {
                // Relative wait, absolute schedule: `next` is advanced by exactly
                // one period below, so a late wake shortens the next wait instead
                // of accumulating drift.
                auto remain = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                  (next - spin) - now).count();
                if (remain < 0) remain = 0;
                if (tick) {
                    LARGE_INTEGER due;
                    due.QuadPart = -LONGLONG(remain / 100);  // 100 ns units, negative = relative
                    if (due.QuadPart == 0) due.QuadPart = -1;
                    if (SetWaitableTimer(tick, &due, 0, nullptr, nullptr, FALSE)) {
                        WaitForSingleObject(tick, 50);
                    }
                } else {
                    std::this_thread::sleep_for(std::chrono::nanoseconds(remain));
                }
            }
            while (running && clock::now() < next) YieldProcessor();
            if (!running) break;

            // How late the tick actually fired. This is the one honest measure of
            // the send clock: a receiver on another machine measures its own GC.
            {
                const auto woke = clock::now();
                const auto lateUs = std::chrono::duration_cast<std::chrono::microseconds>(
                                        woke - next).count();
                pacerTicks.fetch_add(1);
                if (lateUs > 1000) pacerLate.fetch_add(1);
                if (lateUs > pacerMaxLateUs.load()) pacerMaxLateUs.store(lateUs);

                // Interval between sends, which is what the phone actually feels.
                const int64_t nowUs = std::chrono::duration_cast<std::chrono::microseconds>(
                                          woke.time_since_epoch()).count();
                std::lock_guard lk(paceMu);
                if (paceLastUs > 0) {
                    const int64_t gap = nowUs - paceLastUs;
                    if (paceWin.minGapUs == 0 || gap < paceWin.minGapUs) paceWin.minGapUs = gap;
                    if (gap > paceWin.maxGapUs) paceWin.maxGapUs = gap;
                    if (gap < 18000 || gap > 22000) paceWin.bad++;
                }
                paceLastUs = nowUs;
                paceWin.ticks++;
            }

            // Exactly one frame per tick, no matter what the device did. Short
            // capture is padded with silence, surplus is carried to the next
            // tick. This is the whole fix: the send clock is now the wall clock,
            // not the WASAPI period.
            bool sendThisTick = true;
            {
                std::lock_guard lk(pendMu);
                if (pending.size() > maxPending) {
                    const size_t drop = pending.size() - maxPending;
                    pending.erase(pending.begin(), pending.begin() + long(drop));
                    droppedFrames.fetch_add(drop / frameFloats);
                }
                if (!primed) {
                    // Open on time as well as on data. Waiting for two frames of
                    // captured audio meant the pacer never opened at all on an
                    // idle desktop, because a loopback endpoint delivers nothing
                    // while nothing renders.
                    if (pending.size() >= frameFloats * 2 || ++primeTicks >= kPrimeTicks) {
                        primed = true;
                    } else {
                        sendThisTick = false;
                    }
                }
                if (sendThisTick) {
                    const size_t have = std::min(pending.size(), frameFloats);
                    const float g = outGain.load(std::memory_order_relaxed);
                    if (g == 1.0f) {
                        std::copy(pending.begin(), pending.begin() + long(have), frame.begin());
                    } else {
                        // opus_encode_float wants [-1,1]; the PCM path clamped and
                        // this one did not, so a boost gain fed it out-of-range
                        // samples and the encoder produced garbage.
                        for (size_t i = 0; i < have; ++i) {
                            frame[i] = std::clamp(pending[i] * g, -1.f, 1.f);
                        }
                    }
                    if (have < frameFloats) {
                        // Hold the last sample rather than stepping to zero: a
                        // constant is a far gentler discontinuity than a jump,
                        // and it is what the phone's own concealment does.
                        if (have >= kChannels) {
                            for (size_t i = have; i < frameFloats; ++i) {
                                frame[i] = frame[have - kChannels + (i % kChannels)];
                            }
                        } else {
                            std::fill(frame.begin() + long(have), frame.end(), 0.f);
                        }
                        paddedSamples.fetch_add((frameFloats - have) / kChannels);
                    }
                    pending.erase(pending.begin(), pending.begin() + long(have));
                }
            }
            if (!sendThisTick) {
                // Nothing banked yet. The tick still has to advance or the
                // schedule collapses and the loop spins at full speed.
                next += period;
                continue;
            }

            const float* samples = frame.data();
            const uint32_t ts = uint32_t(nowMs());
            const uint32_t frameSeq = seq++;
            const auto tiers = activeTiers();

            OutFrame out;
            uint8_t opusBuf[4000];
            int16_t pcm[kFrameSamples * kChannels];

            for (uint32_t key : tiers) {
                if (key == kPcmKey) {
                    // Raw s16le: no codec, no decoder on the phone, no latency.
                    for (size_t i = 0; i < frameFloats; ++i) {
                        const float v = std::clamp(samples[i], -1.f, 1.f);
                        pcm[i] = int16_t(std::lrint(v * 32767.f));
                    }
                    const int n = int(frameFloats * sizeof(int16_t));
                    out.items.push_back(OutItem{
                        key, frameSeq, ts,
                        buildDatagram(frameSeq, ts,
                                      reinterpret_cast<const uint8_t*>(pcm), n)});
                    continue;
                }
                OpusEncoder* e = encoderFor(key);
                if (!e) continue;
                const int n = opus_encode_float(e, samples, int(kFrameSamples), opusBuf,
                                                int(sizeof opusBuf));
                if (n > 0) {
                    out.items.push_back(OutItem{
                        key, frameSeq, ts, buildDatagram(frameSeq, ts, opusBuf, n)});
                }
            }

            if (!out.items.empty()) {
                frames.fetch_add(1);
                deliver(out);
            }

            next += period;
            const auto after = clock::now();
            // `next += period` advances one period per loop, so a stall shorter
            // than the old 200 ms threshold fired a frame per iteration until the
            // schedule caught up: a 150 ms suspend produced ten datagrams in
            // 0.1 ms, which the phone heard as a jump. Resync on any overrun.
            if (after >= next) next = after;
        }

        if (tick) {
            CloseHandle(tick);
        } else {
            timeEndPeriod(1);
        }
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
    }

    // Caller holds hubMu.
    void sweepUdpLocked(uint64_t now) {
        for (auto it = clients.begin(); it != clients.end();) {
            auto& c = *it;
            if (c->udp && now - c->lastSeen.load() > kUdpTimeoutMs) {
                c->alive = false;
                logLine("client " + c->ip + " timed out");
                it = clients.erase(it);
            } else {
                ++it;
            }
        }
    }

    void onAudio(const float* in, UINT32 count) {
        if (count == 0) return;

        double sum = 0.0;
        for (UINT32 i = 0; i < count * kChannels; ++i) sum += double(in[i]) * in[i];
        const float rms = float(std::sqrt(sum / (count * kChannels)));
        level.store(std::min(1.f, rms * 3.f));

        capSamples.fetch_add(count);

        // Append only. Encoding and sending belong to the pacer: doing that work
        // here made the send cadence equal to the WASAPI period, and a loopback
        // stream delivers nothing at all while the endpoint is idle.
        //
        // The bound matters: capture keeps arriving even if the pacer has stalled,
        // and 48 kHz stereo is 384 KB/s of float. The pacer trims to five frames on
        // every tick, so it normally never gets near this.
        constexpr size_t kMaxPendingSamples = size_t(kFrameSamples) * kChannels * 10;
        std::lock_guard lk(pendMu);
        pending.insert(pending.end(), in, in + size_t(count) * kChannels);
        if (pending.size() > kMaxPendingSamples) {
            const size_t drop = pending.size() - kMaxPendingSamples;
            pending.erase(pending.begin(), pending.begin() + long(drop));
        }
    }

    void discoveryLoop() {
        const SOCKET s = socket(AF_INET, SOCK_DGRAM, 0);
        if (s == INVALID_SOCKET) { reportBind(true); return; }   // discovery is optional
        discoSock.store(s);

        BOOL yes = TRUE;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<char*>(&yes), sizeof yes);

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(kDiscoveryPort);
        addr.sin_addr.s_addr = INADDR_ANY;
        if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == SOCKET_ERROR) {
            logLine("discovery: port " + std::to_string(kDiscoveryPort) + " busy");
            closesocket(s);
            discoSock.store(INVALID_SOCKET);
            reportBind(true);
            return;
        }

        ip_mreq mreq{};
        mreq.imr_multiaddr.s_addr = inet_addr(kGroup);
        mreq.imr_interface.s_addr = INADDR_ANY;
        setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<char*>(&mreq), sizeof mreq);
        reportBind(true);

        char buf[256];
        while (running) {
            sockaddr_in from{};
            int fromLen = sizeof from;
            const int n = recvfrom(s, buf, int(sizeof buf) - 1, 0,
                                   reinterpret_cast<sockaddr*>(&from), &fromLen);
            if (n < 6) continue;
            if (std::memcmp(buf, "OWIRE1?", 6) != 0) continue;

            char reply[160];
            // snprintf returns the length it *would* have written, so passing it
            // straight to sendto over-reads the stack buffer whenever the server
            // name is long enough to overflow it.
            const int len = std::snprintf(reply, sizeof reply, "OWIRE2 %s %u %u %u %u 3\n",
                                          name.c_str(), unsigned(port.load()), kRate, kChannels,
                                          unsigned(udpPort.load()));
            if (len <= 0) continue;
            const int sendLen = len >= int(sizeof reply) ? int(sizeof reply) - 1 : len;
            sendto(s, reply, sendLen, 0, reinterpret_cast<sockaddr*>(&from), fromLen);
        }
    }

    void udpHandshake(const uint8_t* b, int n, const sockaddr_in& from) {
        if (n < 24) return;
        if (get16(b + 8) != 2) return;
        const uint8_t codec = b[10];
        if ((codec != 0 && codec != 1) || b[11] != kChannels) return;
        if (get32(b + 12) != kRate || get16(b + 20) != kFrameMs) return;

        const uint32_t kbps = codec ? 0 : quantizeKbps(get32(b + 16), maxKbps.load());

        uint8_t ack[16];
        std::memcpy(ack, "OWIRE2OK", 8);
        put32(ack + 8, kRate);
        put16(ack + 12, uint16_t(kFrameSamples));
        put16(ack + 14, kChannels);
        sendto(udpSock, reinterpret_cast<const char*>(ack), int(sizeof ack), 0,
               reinterpret_cast<const sockaddr*>(&from), sizeof from);

        char ip[64] = {0};
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);

        std::lock_guard lk(hubMu);
        for (auto& c : clients) {
            if (c->udp &&
                c->addr.sin_addr.s_addr == from.sin_addr.s_addr &&
                c->addr.sin_port == from.sin_port) {
                c->codec = codec;
                c->kbps = kbps;
                c->alive = true;
                c->lastSeen.store(nowMs());
                return;
            }
        }

        if (clients.size() >= kMaxClients) return;

        auto c = std::make_shared<Client>();
        c->udp = true;
        c->addr = from;
        c->ip = ip;
        c->codec = codec;
        c->kbps = kbps;
        c->sinceMs = nowMs();
        c->lastSeen.store(c->sinceMs);
        clients.push_back(c);
        logLine("client " + c->ip + " udp @" +
                (codec == 1 ? std::string("pcm") : std::to_string(kbps / 1000) + " kbps"));
    }

    void udpTouch(const sockaddr_in& from) {
        std::lock_guard lk(hubMu);
        for (auto& c : clients) {
            if (c->udp &&
                c->addr.sin_addr.s_addr == from.sin_addr.s_addr &&
                c->addr.sin_port == from.sin_port) {
                c->lastSeen.store(nowMs());
                return;
            }
        }
    }

    void udpLoop() {
        const SOCKET s = socket(AF_INET, SOCK_DGRAM, 0);
        if (s == INVALID_SOCKET) { reportBind(false); return; }
        udpSock.store(s);

        int rcv = 512 * 1024;
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<char*>(&rcv), sizeof rcv);

        // Windows raises WSAECONNRESET on UDP when an ICMP port-unreachable comes
        // back from a phone that walked away. Turn that off: it is not an error.
        DWORD bytes = 0;
        BOOL off = FALSE;
        WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof off, nullptr, 0, &bytes, nullptr, nullptr);

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(udpPort.load());
        addr.sin_addr.s_addr = INADDR_ANY;
        if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == SOCKET_ERROR) {
            logLine("udp: bind failed on port " + std::to_string(udpPort.load()));
            closesocket(s);
            udpSock.store(INVALID_SOCKET);
            reportBind(false);
            return;
        }
        logLine("udp stream on " + std::to_string(udpPort.load()));
        reportBind(true);

        uint8_t buf[1600];
        while (running) {
            sockaddr_in from{};
            int fromLen = sizeof from;
            const int n = recvfrom(s, reinterpret_cast<char*>(buf), int(sizeof buf), 0,
                                   reinterpret_cast<sockaddr*>(&from), &fromLen);
            if (n < 0) {
                // A persistent socket error would spin this loop at full speed.
                const int err = WSAGetLastError();
                if (err != WSAEWOULDBLOCK && err != WSAETIMEDOUT && running) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                continue;
            }
            if (n == 0) continue;

            if (n == 4 && std::memcmp(buf, "PING", 4) == 0) {
                udpTouch(from);
            } else if (n >= 24 && std::memcmp(buf, "OWIRE2", 6) == 0) {
                udpHandshake(buf, n, from);
            }
        }
    }

    void acceptLoop() {
        const SOCKET ls = socket(AF_INET, SOCK_STREAM, 0);
        if (ls == INVALID_SOCKET) { reportBind(false); return; }
        listenSock.store(ls);

        // No SO_REUSEADDR here: on Windows it lets a second process bind the same
        // port and silently steal every connection.
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port.load());
        addr.sin_addr.s_addr = INADDR_ANY;
        if (bind(ls, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == SOCKET_ERROR ||
            listen(ls, SOMAXCONN) == SOCKET_ERROR) {
            logLine("stream: bind failed on port " + std::to_string(port.load()));
            closesocket(ls);
            listenSock.store(INVALID_SOCKET);
            reportBind(false);
            return;
        }
        reportBind(true);

        while (running) {
            sockaddr_in from{};
            int fromLen = sizeof from;
            const SOCKET s = accept(ls, reinterpret_cast<sockaddr*>(&from), &fromLen);
            if (s == INVALID_SOCKET) {
                if (!running) break;
                continue;
            }

            char ip[64] = {0};
            inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);

            // Each accepted socket costs a handle and a thread. Without a cap a
            // remote peer can open connections until the process runs out.
            {
                std::lock_guard lk(hubMu);
                if (clients.size() >= kMaxClients) {
                    closesocket(s);
                    logLine(std::string("refused ") + ip + ": client limit reached");
                    continue;
                }
            }

            // The 24-byte handshake must arrive promptly: a peer that connects
            // and says nothing otherwise pins a thread and a socket forever.
            DWORD rcvTimeout = 5000;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO,
                       reinterpret_cast<char*>(&rcvTimeout), sizeof rcvTimeout);

            auto c = std::make_shared<Client>();
            c->s = s;
            c->ip = ip;
            c->sinceMs = nowMs();
            {
                std::lock_guard lk(clientThreadsMu);
                reapClientThreads();
                auto rec = std::make_unique<ClientThread>();
                ClientThread* raw = rec.get();
                rec->t = std::thread([this, c, raw] {
                    clientLoop(c);
                    raw->done.store(true);
                });
                clientThreads.push_back(std::move(rec));
            }
        }
    }

    void clientLoop(std::shared_ptr<Client> c) {
        uint8_t hs[24];
                // Magic is "OWIRE1" for v1 clients and "OWIRE2" for v2: only the prefix is
        // fixed, the version digit is checked below.
        if (!recvAll(c->s, hs, int(sizeof hs)) || std::memcmp(hs, "OWIRE", 5) != 0) {
            closesocket(c->s);
            return;
        }

        const uint16_t version = get16(hs + 8);
        const uint8_t codec = hs[10];
        const uint8_t chans = hs[11];
        const uint32_t rate = get32(hs + 12);
        uint32_t kbps = get32(hs + 16);
        const uint16_t frameMs = get16(hs + 20);

        // v1 = TCP-only clients, v2 = the UDP-capable client falling back to TCP.
        if ((version != 1 && version != 2) || (codec != 0 && codec != 1) ||
            chans != kChannels || rate != kRate || frameMs != kFrameMs) {
            closesocket(c->s);
            return;
        }

        kbps = codec ? 0 : quantizeKbps(kbps, maxKbps.load());
        c->codec = codec;
        c->kbps = kbps;

        uint8_t ack[16];
        std::memcpy(ack, version == 2 ? "OWIRE2OK" : "OWIRE1OK", 8);
        put32(ack + 8, kRate);
        put16(ack + 12, uint16_t(kFrameSamples));
        put16(ack + 14, kChannels);
        if (!sendAll(c->s, ack, int(sizeof ack))) {
            closesocket(c->s);
            return;
        }

        BOOL nodelay = TRUE;
        setsockopt(c->s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<char*>(&nodelay), sizeof nodelay);
        int sndbuf = 256 * 1024;
        setsockopt(c->s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<char*>(&sndbuf), sizeof sndbuf);

        {
            std::lock_guard lk(hubMu);
            clients.push_back(c);
        }
        logLine("client " + c->ip + " @" +
                (codec == 1 ? std::string("pcm") : std::to_string(kbps / 1000) + " kbps"));

        while (c->alive && running) {
            Packet p;
            {
                std::unique_lock lk(c->m);
                c->cv.wait_for(lk, std::chrono::milliseconds(500),
                               [&] { return !c->q.empty() || !c->alive; });
                if (c->q.empty()) {
                    if (!c->alive) break;
                    // Liveness must not depend on audio flowing. With a silent
                    // capture there is never a send to fail on, so a client that
                    // disconnects would keep its entry, thread and socket until
                    // the next packet - in practice for the rest of the session.
                    // Poll the socket: 0 means FIN, <0 means reset.
                    fd_set rd;
                    FD_ZERO(&rd);
                    FD_SET(c->s, &rd);
                    timeval tv{0, 0};
                    const int ready = select(0, &rd, nullptr, nullptr, &tv);
                    if (ready < 0) break;
                    if (ready > 0) {
                        char scratch[256];
                        const int n = recv(c->s, scratch, int(sizeof scratch), 0);
                        if (n <= 0) break;
                    }
                    continue;
                }
                p = std::move(c->q.front());
                c->q.pop_front();
            }

            uint8_t hdr[12];
            put32(hdr + 0, p.seq);
            put32(hdr + 4, p.ts);
            put16(hdr + 8, uint16_t(p.data.size()));
            put16(hdr + 10, 0);

            if (!sendAll(c->s, hdr, int(sizeof hdr)) ||
                !sendAll(c->s, p.data.data(), int(p.data.size()))) {
                break;
            }
            c->packets.fetch_add(1);
            c->bytes.fetch_add(p.data.size());
            bytesOut.fetch_add(p.data.size());
        }

        c->alive = false;
        {
            std::lock_guard lk(hubMu);
            clients.erase(std::remove_if(clients.begin(), clients.end(),
                                         [&](const auto& p) { return p.get() == c.get(); }),
                          clients.end());
        }
        shutdown(c->s, SD_BOTH);
        closesocket(c->s);
        logLine("client " + c->ip + " gone");
    }

    void shutdownClients() {
        std::lock_guard lk(hubMu);
        for (auto& c : clients) {
            c->alive = false;
            shutdown(c->s, SD_BOTH);
            c->cv.notify_all();
        }
        clients.clear();
    }
};

Server::Server() : impl_(std::make_unique<Impl>()) {
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
}

Server::~Server() {
    stop();
    WSACleanup();
}

std::vector<AudioDevice> Server::audioDevices() {
    std::vector<AudioDevice> out;

    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool uninit = SUCCEEDED(hr);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return out;

    using Microsoft::WRL::ComPtr;
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                   IID_PPV_ARGS(&enumerator)))) {
        ComPtr<IMMDeviceCollection> collection;
        if (SUCCEEDED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &collection))) {
            UINT count = 0;
            collection->GetCount(&count);
            for (UINT i = 0; i < count; ++i) {
                ComPtr<IMMDevice> device;
                if (FAILED(collection->Item(i, &device))) continue;

                LPWSTR id = nullptr;
                if (FAILED(device->GetId(&id))) continue;

                std::wstring name = L"Audio device";
                ComPtr<IPropertyStore> store;
                if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &store))) {
                    PROPVARIANT v;
                    PropVariantInit(&v);
                    if (SUCCEEDED(store->GetValue(kFriendlyName, &v)) &&
                        v.vt == VT_LPWSTR) {
                        name = v.pwszVal;
                    }
                    PropVariantClear(&v);
                }

                out.push_back(AudioDevice{id, name});
                CoTaskMemFree(id);
            }
        }
    }

    if (uninit) CoUninitialize();
    return out;
}

bool Server::start(uint16_t port, const std::string& name, const std::wstring& deviceId) {
    if (impl_->running.exchange(true)) return false;

    impl_->port.store(port);
    impl_->name = name.empty() ? "openwire" : name;
    impl_->deviceId = deviceId;
    impl_->startedAt.store(nowMs());
    impl_->frames.store(0);
    impl_->bytesOut.store(0);
    impl_->seq = 0;
    {
        std::lock_guard lk(impl_->pendMu);
        impl_->pending.clear();
    }
    impl_->droppedFrames.store(0);
    impl_->capSamples.store(0);
    impl_->paddedSamples.store(0);
    impl_->pacerTicks.store(0);
    impl_->pacerLate.store(0);
    impl_->pacerMaxLateUs.store(0);

    if (!impl_->capture.start(
            [this](const float* f, UINT32 n) { impl_->onAudio(f, n); },
            kRate, kChannels, kFrameMs, deviceId)) {
        impl_->running.store(false);
        impl_->logLine("capture failed to start");
        return false;
    }

    {
        std::lock_guard lk(impl_->readyMu);
        impl_->readyCount = 0;
        impl_->bindFailed = false;
    }

    impl_->udpPort.store(uint16_t(port + kUdpOffset));
    impl_->discoveryThread = std::thread([this] { impl_->discoveryLoop(); });
    impl_->acceptThread = std::thread([this] { impl_->acceptLoop(); });
    impl_->udpThread = std::thread([this] { impl_->udpLoop(); });
    impl_->senderThread = std::thread([this] { impl_->senderLoop(); });

    // Do not claim to be listening until the sockets actually are. The binds run
    // on the worker threads, so a port conflict used to surface as "listening"
    // followed by two bind-failed lines and a dead server that reported healthy.
    {
        std::unique_lock lk(impl_->readyMu);
        impl_->readyCv.wait_for(lk, std::chrono::seconds(2),
                                [&] { return impl_->readyCount >= 3; });
        const bool failed = impl_->bindFailed;
        lk.unlock();
        if (failed) {
            impl_->logLine("port " + std::to_string(port) + " is already in use");
            stop();
            return false;
        }
    }

    impl_->logLine("listening on " + std::to_string(port) + " as \"" + impl_->name + "\"");
    return true;
}

void Server::stop() {
    if (!impl_->running.exchange(false)) return;

    impl_->capture.stop();
    impl_->level.store(0.f);

    // Stop the pacer before the sockets go away: it is the only thread still
    // holding a reference to udpSock.
    impl_->pendCv.notify_all();
    if (impl_->senderThread.joinable()) impl_->senderThread.join();

    if (impl_->listenSock != INVALID_SOCKET) {
        closesocket(impl_->listenSock.exchange(INVALID_SOCKET));
    }
    if (impl_->discoSock != INVALID_SOCKET) {
        closesocket(impl_->discoSock.exchange(INVALID_SOCKET));
    }
    if (impl_->udpSock != INVALID_SOCKET) {
        closesocket(impl_->udpSock.exchange(INVALID_SOCKET));
    }

    impl_->shutdownClients();

    if (impl_->discoveryThread.joinable()) impl_->discoveryThread.join();
    if (impl_->acceptThread.joinable()) impl_->acceptThread.join();
    if (impl_->udpThread.joinable()) impl_->udpThread.join();

    // Client threads hold a shared_ptr to their Client and touch this object, so
    // they have to be joined before the destructor can free it. shutdownClients()
    // above sets alive=false and shuts the sockets down, which unwedges a send.
    {
        std::lock_guard lk(impl_->clientThreadsMu);
        impl_->reapClientThreads();
        for (auto& ct : impl_->clientThreads) {
            if (ct->t.joinable()) ct->t.join();
        }
        impl_->clientThreads.clear();
    }

    impl_->freeEncoders();
    impl_->logLine("stopped");
}

bool Server::running() const { return impl_->running.load(); }

void Server::setMaxKbps(uint32_t kbps) { impl_->maxKbps.store(kbps); }
void Server::setOutputGain(float gain) { impl_->outGain.store(gain); }
uint32_t Server::maxKbps() const { return impl_->maxKbps.load(); }

void Server::setLogger(LogFn fn) {
    std::lock_guard lk(impl_->logMu);
    impl_->logger = std::move(fn);
}

void Server::log(const std::string& line) const { impl_->logLine(line); }

ServerStats Server::stats() const {
    ServerStats s;
    s.running = impl_->running.load();
    s.frames = impl_->frames.load();
    s.bytesOut = impl_->bytesOut.load();
    s.maxKbps = impl_->maxKbps.load();
    s.level = impl_->level.load();
    s.uptimeMs = s.running ? nowMs() - impl_->startedAt.load() : 0;
    s.udpPort = impl_->udpPort.load();
    s.capSamples = impl_->capSamples.load();
    s.paddedSamples = impl_->paddedSamples.load();
    s.droppedFrames = impl_->droppedFrames.load();
    {
        std::lock_guard lk(impl_->pendMu);
        s.pendingMs = uint32_t(impl_->pending.size() / (size_t(kChannels) * 48));
    }
    s.pacerTicks = impl_->pacerTicks.load();
    s.pacerLate = impl_->pacerLate.load();
    s.pacerMaxLateUs = impl_->pacerMaxLateUs.load();
    {
        std::lock_guard lk(impl_->hubMu);
        s.clients = uint32_t(impl_->clients.size());
    }
    return s;
}

PaceWindow Server::takePaceWindow() {
    std::lock_guard lk(impl_->paceMu);
    PaceWindow w = impl_->paceWin;
    impl_->paceWin = PaceWindow{};
    impl_->paceLastUs = 0;
    return w;
}

std::vector<ClientSnapshot> Server::clients() const {
    std::vector<ClientSnapshot> out;
    std::lock_guard lk(impl_->hubMu);
    out.reserve(impl_->clients.size());
    for (auto& c : impl_->clients) {
        ClientSnapshot s;
        s.ip = c->ip;
        s.codec = c->codec;
        s.kbps = c->kbps;
        s.packets = c->packets.load();
        s.bytes = c->bytes.load();
        s.sinceMs = c->sinceMs;
        out.push_back(s);
    }
    return out;
}

float Server::level() const { return impl_->level.load(); }
