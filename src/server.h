// Server core shared by the console front-end and the Windows control panel.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct AudioDevice {
    std::wstring id;
    std::wstring name;
};

struct ClientSnapshot {
    std::string ip;
    uint8_t codec = 0;          // 0 = opus, 1 = pcm s16le
    uint32_t kbps = 0;
    uint64_t packets = 0;
    uint64_t bytes = 0;
    uint64_t sinceMs = 0;
};

/** Inter-send timing over one reporting window. */
struct PaceWindow {
    uint64_t ticks = 0;
    /** Gaps outside 18..22 ms: a burst or a stall the phone has to absorb. */
    uint64_t bad = 0;
    int64_t minGapUs = 0;
    int64_t maxGapUs = 0;
};

struct ServerStats {
    bool running = false;
    uint32_t clients = 0;
    uint64_t frames = 0;
    uint64_t bytesOut = 0;
    uint32_t maxKbps = 510000;
    uint16_t udpPort = 0;
    uint64_t uptimeMs = 0;
    float level = 0.f;
    /** Samples the capture device has handed over, both channels interleaved. */
    uint64_t capSamples = 0;
    /** Samples of silence the pacer inserted because capture ran short. */
    uint64_t paddedSamples = 0;
    /** Frames the pacer discarded because capture outran it. */
    uint64_t droppedFrames = 0;
    /** Audio banked and not yet sent, in milliseconds. This is pure latency. */
    uint32_t pendingMs = 0;
    /** Pacer ticks fired, and how many fired more than 1 ms late. */
    uint64_t pacerTicks = 0;
    uint64_t pacerLate = 0;
    /** Worst single tick lateness in microseconds. */
    int64_t pacerMaxLateUs = 0;
};

class Server {
public:
    using LogFn = std::function<void(const std::string&)>;

    Server();
    ~Server();

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    static std::vector<AudioDevice> audioDevices();

    bool start(uint16_t port, const std::string& name, const std::wstring& deviceId);
    void stop();
    bool running() const;

    void setMaxKbps(uint32_t kbps);
    uint32_t maxKbps() const;

    /** Linear gain applied to outgoing samples. 1.0 = unity. */
    void setOutputGain(float gain);

    void setLogger(LogFn fn);
    void log(const std::string& line) const;

    ServerStats stats() const;
    /** Takes the inter-send timing window and resets it. */
    PaceWindow takePaceWindow();
    std::vector<ClientSnapshot> clients() const;
    float level() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
