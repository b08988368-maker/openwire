// WASAPI loopback capture, 48 kHz stereo float, shared mode with format conversion.
// Captures whatever the default render endpoint is playing, including system sounds.
#pragma once

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// KSDATAFORMAT_SUBTYPE_IEEE_FLOAT as a local constant: MinGW only declares the
// symbol, and linking it needs ksguid.lib which MSVC pulls in implicitly.
static const GUID kSubtypeFloat = {
    0x00000003, 0x0000, 0x0010,
    {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}
};

// PKEY_Device_FriendlyName, spelled out. The SDK symbol needs INITGUID or a
// propsys import, and one GUID is not worth either.
static const PROPERTYKEY kEndpointName = {
    {0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14
};

class WasapiLoopback {
public:
    // Called on the capture thread with interleaved float frames.
    using Sink = std::function<void(const float*, UINT32)>;

    ~WasapiLoopback() { stop(); }

    // Returns false when the endpoint could not be opened. The capture thread
    // opens it, so this waits for the first attempt to report: without that the
    // caller cannot tell a working stream from a machine with no render device.
    bool start(Sink sink, UINT32 rate, UINT16 channels, UINT32 frameMs,
               const std::wstring& deviceId = std::wstring()) {
        // A previous run that exited on its own leaves a joinable thread behind,
        // and assigning a new std::thread over one calls std::terminate.
        if (thread_.joinable()) {
            running_ = false;
            thread_.join();
        }
        if (event_) { CloseHandle(event_); event_ = nullptr; }

        sink_ = std::move(sink);
        rate_ = rate;
        ch_ = channels;
        frameMs_ = frameMs;
        deviceId_ = deviceId;
        silence_.assign(static_cast<size_t>(rate / 1000 * frameMs) * channels, 0.0f);

        // Owned here, not by the capture thread: the retry loop reuses one event
        // for every attempt, so there is no window where stop() can signal a
        // handle the thread has already closed.
        event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event_) {
            std::fprintf(stderr, "capture: CreateEvent failed\n");
            return false;
        }

        {
            std::lock_guard lk(initMu_);
            initDone_ = false;
            initOk_ = false;
        }
        running_ = true;
        thread_ = std::thread([this] { run(); });

        // Capped so a wedged driver cannot hang the caller forever.
        std::unique_lock lk(initMu_);
        initCv_.wait_for(lk, std::chrono::seconds(5), [this] { return initDone_; });
        const bool ok = initOk_;
        lk.unlock();

        if (!ok) {
            stop();
            return false;
        }
        return true;
    }

    void stop() {
        running_.exchange(false);
        if (event_) SetEvent(event_);
        if (thread_.joinable()) thread_.join();
        if (event_) { CloseHandle(event_); event_ = nullptr; }
    }

private:
    void run();
    // One open-and-stream attempt. S_OK means the stream ended because stop()
    // was requested; anything else is the HRESULT that killed the attempt.
    HRESULT attempt(bool& streaming);
    // Tells start() how the first attempt went. Idempotent: the first report of
    // a run wins, so a stream that dies hours later cannot mask the answer.
    void reportInit(bool ok) {
        std::lock_guard lk(initMu_);
        if (initDone_) return;
        initOk_ = ok;
        initDone_ = true;
        initCv_.notify_all();
    }

    Sink sink_;
    UINT32 rate_ = 48000;
    UINT16 ch_ = 2;
    UINT32 frameMs_ = 20;
    std::wstring deviceId_;
    std::atomic<bool> running_{false};
    std::thread thread_;
    HANDLE event_ = nullptr;
    std::vector<float> silence_;

    std::mutex initMu_;
    std::condition_variable initCv_;
    bool initDone_ = false;
    bool initOk_ = false;
};

inline void WasapiLoopback::run() {
    // COM is per-thread, and every path out of this function has to undo it
    // exactly once. The old code returned early on seven failure paths and
    // leaked the apartment on each.
    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool coInit = SUCCEEDED(coHr);
    if (FAILED(coHr) && coHr != RPC_E_CHANGED_MODE) {
        std::fprintf(stderr, "capture: CoInitializeEx 0x%08lx\n", (unsigned long)coHr);
    }

    unsigned failures = 0;

    while (running_) {
        bool streaming = false;
        const HRESULT hr = attempt(streaming);

        // A stream that never opened has to answer start() immediately; a stream
        // that did open has already answered from inside attempt().
        if (!streaming) reportInit(false);
        if (!running_) break;

        // The endpoint was removed, disabled or changed, or the engine
        // invalidated the client. Rebuild the stream. Without this the thread
        // sat in a 50 ms wait for the rest of the process lifetime while the
        // front-end still reported a live server, and a re-plugged headset
        // never came back.
        if (streaming) failures = 0;
        ++failures;
        const DWORD waitMs = failures < 8 ? 250u : 2000u;
        std::fprintf(stderr, "capture: %s (0x%08lx); retry in %lu ms\n",
                     streaming ? "stream ended" : "endpoint open failed",
                     (unsigned long)hr, (unsigned long)waitMs);
        for (DWORD waited = 0; waited < waitMs && running_; waited += 50) {
            WaitForSingleObject(event_, 50);
        }
    }

    if (coInit) CoUninitialize();
}

inline HRESULT WasapiLoopback::attempt(bool& streaming) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IMMDeviceEnumerator> devEnum;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> capture;

    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                 IID_PPV_ARGS(&devEnum));
    if (FAILED(hr)) {
        std::fprintf(stderr, "capture: CoCreateInstance(MMDeviceEnumerator) failed\n");
        return hr;
    }
    if (deviceId_.empty()) {
        hr = devEnum->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    } else {
        hr = devEnum->GetDevice(deviceId_.c_str(), &device);
    }
    if (FAILED(hr)) {
        std::fprintf(stderr, "capture: render endpoint unavailable (0x%08lx)\n",
                     (unsigned long)hr);
        return hr;
    }
    // Which endpoint are we actually capturing? On a machine with virtual
    // devices and Bluetooth headsets the default is not always the speakers, and
    // capturing the wrong one explains "it sounds wrong" better than any meter.
    {
        ComPtr<IPropertyStore> store;
        if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &store))) {
            PROPVARIANT v;
            PropVariantInit(&v);
            if (SUCCEEDED(store->GetValue(kEndpointName, &v)) &&
                v.vt == VT_LPWSTR && v.pwszVal) {
                char narrow[256] = {0};
                WideCharToMultiByte(CP_UTF8, 0, v.pwszVal, -1, narrow, sizeof narrow - 1,
                                    nullptr, nullptr);
                std::fprintf(stderr, "capture: endpoint \"%s\"\n", narrow);
            }
            PropVariantClear(&v);
        }
    }

    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                          reinterpret_cast<void**>(client.GetAddressOf()));
    if (FAILED(hr)) {
        std::fprintf(stderr, "capture: IAudioClient activation failed\n");
        return hr;
    }

    // The mix format is what the endpoint actually runs at. AUTOCONVERTPCM is
    // documented for render streams; if the endpoint is not at the rate we asked
    // for, the samples arrive at the device rate and any code that assumes 48 kHz
    // loses or invents time. Print it instead of assuming.
    WAVEFORMATEX* mix = nullptr;
    if (SUCCEEDED(client->GetMixFormat(&mix)) && mix) {
        std::fprintf(stderr, "capture: device mix %lu Hz %u ch %u bits\n",
                     (unsigned long)mix->nSamplesPerSec, unsigned(mix->nChannels),
                     unsigned(mix->wBitsPerSample));
        CoTaskMemFree(mix);
    }
    REFERENCE_TIME defPeriod = 0, minPeriod = 0;
    if (SUCCEEDED(client->GetDevicePeriod(&defPeriod, &minPeriod))) {
        std::fprintf(stderr, "capture: device period %.2f ms (min %.2f ms)\n",
                     defPeriod / 10000.0, minPeriod / 10000.0);
    }

    WAVEFORMATEXTENSIBLE wf{};
    wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wf.Format.nChannels = ch_;
    wf.Format.nSamplesPerSec = rate_;
    wf.Format.wBitsPerSample = 32;
    wf.Format.nBlockAlign = static_cast<WORD>(ch_ * 4);
    wf.Format.nAvgBytesPerSec = rate_ * wf.Format.nBlockAlign;
    wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wf.Samples.wValidBitsPerSample = 32;
    wf.dwChannelMask = (ch_ == 2) ? (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT) : 0;
    wf.SubFormat = kSubtypeFloat;

    // Deeper than one frame on purpose. The audio engine discards audio when
    // this client is not serviced inside its buffer, and it does not tell you:
    // the pacer then fills the hole with silence, which is heard as a dropout.
    //
    // Two device periods at the 10 ms period this endpoint reports,
    // and it is the whole capture-side latency budget: everything banked here
    // is heard late. 60 ms was survivable but it is 60 ms of delay on every
    // word, measured as pend=50..70 ms in the status line.
    REFERENCE_TIME dur = static_cast<REFERENCE_TIME>(20) * 10000;  // 100 ns units
    // One device period, if the endpoint wants more than that: shared mode
    // rejects a duration that is not a whole number of periods.
    if (minPeriod > 0 && dur < minPeriod * 3) dur = minPeriod * 3;
    // No AUTOCONVERTPCM / SRC here. Those flags are documented for render
    // streams; on a loopback capture they are at best ignored. The endpoint mix
    // is already the format we ask for, so there is nothing to convert.
    //
    // AUDCLNT_STREAMOPTIONS_RAW was tried to bypass the endpoint APO and is
    // rejected for loopback (E_INVALIDARG): raw mode is a capture-stream option.
    // The APO chain therefore has to be turned off at the device, not here.
    const DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK |
                        AUDCLNT_STREAMFLAGS_EVENTCALLBACK;

    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, dur, 0, &wf.Format, nullptr);
    if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
        // Event-driven shared mode rejects a duration that is not a whole
        // number of device periods and hands back the size it will accept.
        // Without this the stream failed outright on such an endpoint.
        UINT32 aligned = 0;
        if (SUCCEEDED(client->GetBufferSize(&aligned)) && aligned > 0) {
            const REFERENCE_TIME alignedDur = static_cast<REFERENCE_TIME>(
                (10000.0 * 1000 * aligned / rate_) + 0.5);
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, alignedDur, 0,
                                    &wf.Format, nullptr);
        }
    }
    if (FAILED(hr)) {
        std::fprintf(stderr, "capture: Initialize 0x%08lx (device busy or format refused)\n",
                     (unsigned long)hr);
        return hr;
    }

    ResetEvent(event_);
    hr = client->SetEventHandle(event_);
    if (FAILED(hr)) {
        std::fprintf(stderr, "capture: SetEventHandle 0x%08lx\n", (unsigned long)hr);
        return hr;
    }
    hr = client->GetService(IID_PPV_ARGS(capture.GetAddressOf()));
    if (FAILED(hr)) {
        std::fprintf(stderr, "capture: IAudioCaptureClient unavailable\n");
        return hr;
    }
    hr = client->Start();
    if (FAILED(hr)) {
        std::fprintf(stderr, "capture: Start failed 0x%08lx\n", (unsigned long)hr);
        return hr;
    }

    UINT32 granted = 0;
    if (SUCCEEDED(client->GetBufferSize(&granted))) {
        std::fprintf(stderr, "capture: buffer %u frames (%.1f ms at %lu Hz)\n",
                     unsigned(granted), granted * 1000.0 / double(rate_),
                     (unsigned long)rate_);
    }

    // Audio-class priority for capture. Without it the pacer's 2 ms spin tail
    // and any desktop work can push this thread past the engine's buffer, and
    // the loss is silent.
    DWORD capTask = 0;
    HANDLE capMmcss = AvSetMmThreadCharacteristicsW(L"Audio", &capTask);
    if (!capMmcss) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);

    streaming = true;
    reportInit(true);
    HRESULT fail = S_OK;

    while (running_ && SUCCEEDED(fail)) {
        // A loopback stream raises no event at all while the endpoint is idle,
        // so this wait is only a wake-up. The output clock belongs to the pacer,
        // which pads silence when nothing arrives.
        const DWORD w = WaitForSingleObject(event_, 50);
        if (w == WAIT_FAILED) {
            fail = HRESULT_FROM_WIN32(GetLastError());
            break;
        }
        if (w != WAIT_OBJECT_0) continue;

        for (;;) {
            UINT32 packet = 0;
            hr = capture->GetNextPacketSize(&packet);
            if (FAILED(hr)) {
                // AUDCLNT_E_DEVICE_INVALIDATED lands here. Reporting it as a
                // failure is what sends run() back round to rebuild the stream.
                fail = hr;
                break;
            }
            if (packet == 0) break;

            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD status = 0;
            hr = capture->GetBuffer(&data, &frames, &status, nullptr, nullptr);
            if (FAILED(hr)) {
                fail = hr;
                break;
            }
            if (frames > 0) {
                if (status & AUDCLNT_BUFFERFLAGS_SILENT) {
                    // Emit in chunks: a device period can be longer than the
                    // silence buffer, and clamping to its length there silently
                    // threw away real time.
                    const UINT32 chunk = UINT32(silence_.size() / ch_);
                    UINT32 left = frames;
                    while (left > 0 && chunk > 0) {
                        const UINT32 n = std::min(left, chunk);
                        sink_(silence_.data(), n);
                        left -= n;
                    }
                } else {
                    sink_(reinterpret_cast<const float*>(data), frames);
                }
            }
            capture->ReleaseBuffer(frames);
        }
    }

    if (capMmcss) AvRevertMmThreadCharacteristics(capMmcss);
    client->Stop();
    return fail;
}
