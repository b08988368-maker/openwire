// Headless front-end. Same core as the GUI, no window.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "server.h"

namespace {

std::atomic<bool> g_run{true};

BOOL WINAPI CtrlHandler(DWORD type) {
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT || type == CTRL_CLOSE_EVENT) {
        g_run = false;
        return TRUE;
    }
    return FALSE;
}

// Whole-string integer parse. Returns false on junk, on a trailing suffix, or
// outside [lo, hi] - the old code called atoi and silently bound 4464 for
// "-p 70000" because the value was truncated through a uint16_t cast.
bool ParseInt(const char* s, long lo, long hi, long& out) {
    if (!s || !*s) return false;
    char* end = nullptr;
    errno = 0;
    const long v = std::strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0') return false;
    if (v < lo || v > hi) return false;
    out = v;
    return true;
}

// The panels has no gain control, so this is console-only. Reject non-finite
// input: a NaN gain multiplied into every sample turns the stream into digital
// silence with no diagnostic anywhere.
bool ParseGain(const char* s, float& out) {
    if (!s || !*s) return false;
    char* end = nullptr;
    errno = 0;
    const double v = std::strtod(s, &end);
    if (errno != 0 || end == s || *end != '\0' || !std::isfinite(v)) return false;
    if (v < -60.0 || v > 24.0) return false;
    out = float(v);
    return true;
}

int Usage(const char* why) {
    if (why) std::fprintf(stderr, "openwire: %s\n", why);
    std::fprintf(stderr,
                 "usage: openwire [-p port] [-n name] [-b max-kbps] [-g gain-db]\n"
                 "  -p, --port     1024..65535   (default 47810)\n"
                 "  -n, --name     discovery name (default openwire)\n"
                 "  -b, --max-kbps 6..2000       (default 510)\n"
                 "  -g, --gain-db  -60..24 dB    (default 0)\n"
                 "  -h, --help\n");
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    uint16_t port = 47810;
    std::string name = "openwire";
    uint32_t cap = 510000;
    float gainDb = 0.0f;

    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        const bool hasValue = (i + 1 < argc);
        long v = 0;

        if (!std::strcmp(a, "-p") || !std::strcmp(a, "--port")) {
            if (!hasValue) return Usage("-p needs a value");
            if (!ParseInt(argv[++i], 1024, 65535, v)) return Usage("port must be 1024..65535");
            port = uint16_t(v);
        } else if (!std::strcmp(a, "-n") || !std::strcmp(a, "--name")) {
            if (!hasValue) return Usage("-n needs a value");
            name = argv[++i];
            if (name.empty()) return Usage("name must not be empty");
        } else if (!std::strcmp(a, "-b") || !std::strcmp(a, "--max-kbps")) {
            if (!hasValue) return Usage("-b needs a value");
            if (!ParseInt(argv[++i], 6, 2000, v)) return Usage("max-kbps must be 6..2000");
            cap = uint32_t(v) * 1000u;
        } else if (!std::strcmp(a, "-g") || !std::strcmp(a, "--gain-db")) {
            if (!hasValue) return Usage("-g needs a value");
            if (!ParseGain(argv[++i], gainDb)) return Usage("gain-db must be a finite number in -60..24");
        } else if (!std::strcmp(a, "-h") || !std::strcmp(a, "--help")) {
            Usage(nullptr);
            return 0;
        } else {
            return Usage("unknown argument");
        }
    }

    SetConsoleCtrlHandler(CtrlHandler, TRUE);

    Server server;
    server.setMaxKbps(cap);
    server.setOutputGain(std::pow(10.0f, gainDb / 20.0f));
    server.setLogger([](const std::string& line) {
        std::printf("%s\n", line.c_str());
        std::fflush(stdout);
    });

    if (!server.start(port, name, std::wstring())) {
        std::fprintf(stderr, "failed to start on port %u\n", unsigned(port));
        return 1;
    }

    std::printf("ready. ctrl-c to stop.\n");
    std::fflush(stdout);
    uint64_t lastCap = 0;
    int ticks = 0;
    while (g_run) {
        Sleep(500);
        if (!g_run) break;
        if (++ticks < 10) continue;
        ticks = 0;

        const auto s = server.stats();
        // cap is what the device actually delivered, pad is silence the pacer
        // had to insert, drop is audio capture outran the pacer with. A healthy
        // stream is cap=48000/s (both channels), pad and drop flat.
        const uint64_t capNow = s.capSamples;
        const double capPerSec = double(capNow - lastCap) / 5.0;
        lastCap = capNow;
        const auto pace = server.takePaceWindow();
        std::printf("[%llus] clients=%u frames=%llu out=%.1f MB cap=%.0f/s pad=%llu drop=%llu pend=%ums "
                    "gap=%.2f..%.2fms bad=%llu/%llu\n",
                    (unsigned long long)(s.uptimeMs / 1000),
                    s.clients,
                    (unsigned long long)s.frames,
                    double(s.bytesOut) / (1024.0 * 1024.0),
                    capPerSec,
                    (unsigned long long)s.paddedSamples,
                    (unsigned long long)s.droppedFrames,
                    (unsigned)s.pendingMs,
                    double(pace.minGapUs) / 1000.0,
                    double(pace.maxGapUs) / 1000.0,
                    (unsigned long long)pace.bad,
                    (unsigned long long)pace.ticks);
        std::fflush(stdout);
    }

    server.stop();
    return 0;
}
