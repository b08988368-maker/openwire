// Headless front-end. Same core as the GUI, no window.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "server.h"

int main(int argc, char** argv) {
    uint16_t port = 47810;
    std::string name = "openwire";
    uint32_t cap = 510000;
    float gainDb = 0.0f;

    for (int i = 1; i < argc; ++i) {
        if ((!std::strcmp(argv[i], "-p") || !std::strcmp(argv[i], "--port")) && i + 1 < argc) {
            port = uint16_t(std::atoi(argv[++i]));
        } else if ((!std::strcmp(argv[i], "-n") || !std::strcmp(argv[i], "--name")) && i + 1 < argc) {
            name = argv[++i];
        } else if ((!std::strcmp(argv[i], "-b") || !std::strcmp(argv[i], "--max-kbps")) && i + 1 < argc) {
            cap = uint32_t(std::atoi(argv[++i])) * 1000u;
        } else if ((!std::strcmp(argv[i], "-g") || !std::strcmp(argv[i], "--gain-db")) && i + 1 < argc) {
            gainDb = float(std::atof(argv[++i]));
        } else if (!std::strcmp(argv[i], "-h") || !std::strcmp(argv[i], "--help")) {
            std::printf("usage: openwire [-p port] [-n name] [-b max-kbps] [-g gain-db]\n");
            return 0;
        }
    }

    Server server;
    server.setMaxKbps(cap);
    server.setOutputGain(std::pow(10.0f, gainDb / 20.0f));
    server.setLogger([](const std::string& line) {
        std::printf("%s\n", line.c_str());
        std::fflush(stdout);
    });

    if (!server.start(port, name, std::wstring())) {
        std::fprintf(stderr, "failed to start\n");
        return 1;
    }

    std::printf("ready. ctrl-c to stop.\n");
    uint64_t lastCap = 0;
    for (;;) {
        Sleep(5000);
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
}
