// Audio render driver: emulates the console's XAudio render client.
//
// The title registers a callback with XAudioRegisterRenderDriverClient. The console
// calls it once per audio frame (256 samples at 48 kHz, ~5.33 ms); the title mixes and
// hands back 6 channels x 256 big-endian floats via XAudioSubmitRenderDriverFrame.
// Here a guest-context system thread calls the callback whenever the host output queue
// runs low, and a WASAPI thread plays the queue (downmixed 5.1 -> stereo).
#include "../kernel/kernel.h"
#include "../kernel/threads.h"
#include "../memory.h"

#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <timeapi.h>

#include <algorithm>
#include <cmath>
#include <atomic>
#include <mutex>
#include <vector>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "winmm.lib")

using namespace smr;

namespace
{
    constexpr uint32_t kSampleRate = 48000;
    constexpr uint32_t kFrameSamples = 256;
    constexpr uint32_t kChannels = 6;              // FL FR FC LFE BL BR
    constexpr uint32_t kTargetQueuedFrames = 6;    // ~32 ms of buffered audio

    std::atomic<uint32_t> g_callback{ 0 }, g_callbackArg{ 0 };
    // The driver calls the callback with a pointer to a word holding the context, not the
    // context itself (the callback's first instruction dereferences it).
    std::atomic<uint32_t> g_wrappedArg{ 0 };
    std::atomic<bool> g_registered{ false };

    // Stereo float queue between the guest mixer and WASAPI.
    std::mutex g_queueLock;
    std::vector<float> g_queue;        // interleaved L/R
    size_t g_queueRead = 0;
    std::atomic<uint64_t> g_framesSubmitted{ 0 }, g_underruns{ 0 };
    std::atomic<float> g_peak{ 0 }; // loudest output sample since the last report
    std::atomic<bool> g_deviceOpen{ false };

    size_t QueuedStereoFrames()
    {
        std::lock_guard l(g_queueLock);
        return (g_queue.size() - g_queueRead) / 2;
    }

    // -------------------------------------------------------------- WASAPI output
    void WasapiThread()
    {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        IMMDeviceEnumerator* enumerator = nullptr;
        IMMDevice* device = nullptr;
        IAudioClient* client = nullptr;
        IAudioRenderClient* render = nullptr;
        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);

        auto fail = [&](const char* what, HRESULT hr) {
            Log("[audio] WASAPI %s failed (0x%08lX); continuing without sound", what, hr);
        };
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                      reinterpret_cast<void**>(&enumerator));
        if (FAILED(hr)) { fail("device enumerator", hr); return; }
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
        if (FAILED(hr)) { fail("default endpoint", hr); return; }
        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
        if (FAILED(hr)) { fail("activate", hr); return; }

        WAVEFORMATEX fmt{};
        fmt.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        fmt.nChannels = 2;
        fmt.nSamplesPerSec = kSampleRate;
        fmt.wBitsPerSample = 32;
        fmt.nBlockAlign = 8;
        fmt.nAvgBytesPerSec = kSampleRate * 8;
        const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 400000 /* 40 ms */, 0, &fmt, nullptr);
        if (FAILED(hr)) { fail("initialize", hr); return; }
        client->SetEventHandle(event);
        hr = client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&render));
        if (FAILED(hr)) { fail("render client", hr); return; }
        UINT32 bufferFrames = 0;
        client->GetBufferSize(&bufferFrames);
        client->Start();
        g_deviceOpen = true;
        Log("[audio] WASAPI output: 48 kHz stereo float, %u-frame buffer", bufferFrames);

        for (;;)
        {
            WaitForSingleObject(event, 50);
            if (g_shutdown)
                break;
            UINT32 padding = 0;
            if (FAILED(client->GetCurrentPadding(&padding)))
                continue;
            const UINT32 want = bufferFrames - padding;
            if (!want)
                continue;
            BYTE* out = nullptr;
            if (FAILED(render->GetBuffer(want, &out)))
                continue;
            float* dst = reinterpret_cast<float*>(out);
            size_t got = 0;
            {
                std::lock_guard l(g_queueLock);
                const size_t avail = (g_queue.size() - g_queueRead) / 2;
                got = std::min<size_t>(avail, want);
                memcpy(dst, g_queue.data() + g_queueRead, got * 2 * sizeof(float));
                g_queueRead += got * 2;
                if (g_queueRead > 1 << 16)
                {
                    g_queue.erase(g_queue.begin(), g_queue.begin() + g_queueRead);
                    g_queueRead = 0;
                }
            }
            if (got < want)
            {
                memset(dst + got * 2, 0, (want - got) * 2 * sizeof(float));
                if (g_registered)
                    g_underruns++;
            }
            render->ReleaseBuffer(want, 0);
        }
        client->Stop();
    }

    // -------------------------------------------------------------- guest callback driver
    void DriverThread(GuestThread& self)
    {
        timeBeginPeriod(1);
        using clock = std::chrono::steady_clock;
        const auto period = std::chrono::microseconds(1000000 * kFrameSamples / kSampleRate);
        clock::time_point next{};
        auto lastReport = clock::now();

        for (;;)
        {
            if (g_shutdown)
                return;
            const uint32_t cb = g_callback.load();
            if (!cb)
            {
                Sleep(5);
                next = {};
                continue;
            }
            if (next == clock::time_point{})
            {
                // The hardware first asks for audio after its initial buffers have played out
                // (tens of milliseconds); titles finish constructing their mixer in that window.
                Sleep(64);
                next = clock::now();
            }

            bool due;
            if (g_deviceOpen)
                due = QueuedStereoFrames() < kTargetQueuedFrames * kFrameSamples; // device-paced
            else
                due = clock::now() >= next;                                        // timer-paced
            if (!due)
            {
                Sleep(1);
                continue;
            }
            next += period;
            if (next < clock::now() - std::chrono::milliseconds(100))
                next = clock::now();

            PPCContext& ctx = *self.ctx;
            ctx.r1.u64 = self.stackBase + self.stackSize - 0x100;
            ctx.r3.u64 = g_wrappedArg.load();
            GuestCall(ctx, cb);

            if (clock::now() - lastReport >= std::chrono::seconds(5))
            {
                Log("[audio] %llu frames submitted, %llu underruns, %zu frames queued, peak %.3f",
                    (unsigned long long)g_framesSubmitted.load(), (unsigned long long)g_underruns.load(),
                    QueuedStereoFrames() / kFrameSamples, g_peak.exchange(0));
                lastReport = clock::now();
            }
        }
    }

    void StartAudio()
    {
        static std::once_flag once;
        std::call_once(once, [] {
            if (!getenv("SMR_HEADLESS") && !getenv("SMR_NO_AUDIO"))
                std::thread(WasapiThread).detach();
            CreateSystemThread("audio driver", DriverThread);
        });
    }
}

// ================================================================ imports
SMR_IMPORT(XAudioRegisterRenderDriverClient)
{
    // (PXAUDIO_CALLBACK { routine, context }, PDWORD DriverHandle)
    const uint32_t cb = Arg32(ctx, 0);
    g_callback = Ld32(cb);
    g_callbackArg = Ld32(cb + 4);
    if (!g_wrappedArg)
        g_wrappedArg = AllocKernelObject(4);
    St32(g_wrappedArg, g_callbackArg);
    g_registered = true;
    St32(Arg32(ctx, 1), 0x41550000);
    Log("[audio] render client registered: callback %08X context %08X", g_callback.load(), g_callbackArg.load());
    StartAudio();
    Ret(ctx, 0);
}

SMR_IMPORT(XAudioUnregisterRenderDriverClient)
{
    g_callback = 0;
    g_registered = false;
    Ret(ctx, 0);
}

SMR_IMPORT(XAudioSubmitRenderDriverFrame)
{
    // (DWORD DriverHandle, float* Samples): 6 channels x 256 samples, channel-major, big-endian
    const uint32_t samples = Arg32(ctx, 1);
    g_framesSubmitted++;
    if (!samples)
    {
        Ret(ctx, 0);
        return;
    }
    float frame[kFrameSamples * 2];
    auto ch = [&](uint32_t c, uint32_t i) {
        uint32_t v = Ld32(samples + (c * kFrameSamples + i) * 4);
        float f;
        memcpy(&f, &v, 4);
        return f;
    };
    constexpr float k = 0.70710678f;
    float peak = 0;
    for (uint32_t i = 0; i < kFrameSamples; i++)
    {
        const float c = ch(2, i) * k;
        float l = ch(0, i) + c + ch(4, i) * k;
        float r = ch(1, i) + c + ch(5, i) * k;
        frame[i * 2 + 0] = std::clamp(l, -1.0f, 1.0f);
        frame[i * 2 + 1] = std::clamp(r, -1.0f, 1.0f);
        peak = std::max({ peak, std::fabs(frame[i * 2]), std::fabs(frame[i * 2 + 1]) });
    }
    if (peak > g_peak.load())
        g_peak = peak;
    // SMR_AUDIO_DUMP=<file.wav>: writes the first 60 s of output (diagnostic).
    static FILE* dump = [] {
        const char* p = getenv("SMR_AUDIO_DUMP");
        FILE* f = p ? fopen(p, "wb") : nullptr;
        if (f)
        {
            const uint32_t bytes = kSampleRate * 60 * 8;
            const uint32_t hdr[] = { 0x46464952, 36 + bytes, 0x45564157, 0x20746D66, 16, 0x00020003, kSampleRate,
                                     kSampleRate * 8, 0x00200008, 0x61746164, bytes };
            fwrite(hdr, sizeof(hdr), 1, f);
        }
        return f;
    }();
    static uint32_t dumped = 0;
    if (dump && dumped < kSampleRate * 60)
    {
        fwrite(frame, sizeof(frame), 1, dump);
        dumped += kFrameSamples;
        if (dumped >= kSampleRate * 60)
            fclose(dump);
    }
    if (g_deviceOpen)
    {
        std::lock_guard l(g_queueLock);
        g_queue.insert(g_queue.end(), frame, frame + kFrameSamples * 2);
    }
    Ret(ctx, 0);
}
