// The Xbox 360 GPU, emulated by Xenia's Direct3D 12 backend (xenia-canary).
//
// Xenia's GraphicsSystem owns the GPU register block (MMIO at 0x7FC80000), its own
// PM4 command processor, EDRAM/render-target emulation, texture cache and presenter.
// This file creates it against small shim kernel/CPU objects, routes the title's Vd*
// kernel calls to it, and delivers its interrupts to the title on a guest thread.
#include "xenia_bridge.h"
#include "../kernel/kernel.h"
#include "../kernel/threads.h"
#include "../memory.h"
#include "../settings.h"

#include "xenia/cpu/processor.h"
#include "xenia/emulator.h"
#include "xenia/gpu/d3d12/d3d12_graphics_system.h"
#include "xenia/gpu/xenos.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/memory.h"
#include "xenia/base/cvar.h"
#include "xenia/ui/graphics_provider.h"
#include "xenia/ui/immediate_drawer.h"
#include "xenia/ui/presenter.h"

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "third_party/stb/stb_image_write.h"

using namespace smr;

// Xenia options set from smr_settings.toml before the graphics system starts.
DECLARE_int32(draw_resolution_scale_x);
DECLARE_int32(draw_resolution_scale_y);
DECLARE_int32(anisotropic_override);
DECLARE_bool(present_letterbox);
DECLARE_bool(fps_overlay);
DECLARE_uint64(framerate_limit);

namespace
{
    std::unique_ptr<xe::cpu::Processor> g_processor;
    std::unique_ptr<xe::Emulator> g_emulator;
    std::unique_ptr<xe::kernel::KernelState> g_kernelState;
    std::unique_ptr<xe::gpu::d3d12::D3D12GraphicsSystem> g_graphics;

    // ---------------------------------------------------------------- interrupts
    struct Interrupt { uint32_t callback, data, source, cpu; };
    std::mutex g_irqLock;
    std::condition_variable g_irqCv;
    std::deque<Interrupt> g_irqs;

    void InterruptThread(GuestThread& self)
    {
        for (;;)
        {
            Interrupt irq;
            {
                std::unique_lock l(g_irqLock);
                g_irqCv.wait(l, [] { return !g_irqs.empty() || g_shutdown.load(); });
                if (g_shutdown)
                    return;
                irq = g_irqs.front();
                g_irqs.pop_front();
            }
            if (!irq.callback)
                continue;
            PPCContext& ctx = *self.ctx;
            ctx.r1.u64 = self.stackBase + self.stackSize - 0x100;
            ctx.r3.u64 = irq.source;   // 0 = vblank, 1 = command processor
            ctx.r4.u64 = irq.data;
            St8(self.pcr + 0x10C, uint8_t(irq.cpu));
            GuestCall(ctx, irq.callback);
        }
    }

    // ---------------------------------------------------------------- frame capture (tests)
    void CaptureThread(uint32_t delaySeconds)
    {
        std::this_thread::sleep_for(std::chrono::seconds(delaySeconds));
        xe::ui::Presenter* presenter = g_graphics ? g_graphics->presenter() : nullptr;
        xe::ui::RawImage image;
        if (!presenter || !presenter->CaptureGuestOutput(image) || !image.width)
        {
            Log("[gpu] frame capture failed (nothing presented yet?)");
            return;
        }
        // R8G8B8X8 -> force alpha opaque for the PNG.
        for (size_t y = 0; y < image.height; y++)
            for (size_t x = 0; x < image.width; x++)
                image.data[y * image.stride + x * 4 + 3] = 0xFF;
        const std::string path = WritableDirectory() + "\\capture.png";
        stbi_write_png(path.c_str(), int(image.width), int(image.height), 4, image.data.data(), int(image.stride));
        Log("[gpu] captured %ux%u frame to %s", image.width, image.height, path.c_str());
    }
}

// Called by Xenia's GraphicsSystem (vblank from its frame limiter, CP interrupts).
void xe::kernel::KernelState::EmulateCPInterruptDPC(uint32_t interrupt_callback, uint32_t interrupt_callback_data,
                                                    uint32_t source, uint32_t cpu)
{
    std::lock_guard l(g_irqLock);
    g_irqs.push_back({ interrupt_callback, interrupt_callback_data, source, cpu });
    g_irqCv.notify_one();
}

namespace smr::patches
{
    void SetMaxFrameRate(uint32_t fps);
}

namespace smr::gpu
{
    bool Initialize(xe::ui::WindowedAppContext* appContext)
    {
        const Settings& s = g_settings;
        const int32_t scale = int32_t(EffectiveRenderScale());
        cvars::draw_resolution_scale_x = scale;
        cvars::draw_resolution_scale_y = scale;
        // 0 = leave the game's own filtering; otherwise 1x..16x -> Xenia's 1..5.
        cvars::anisotropic_override = s.anisotropicFiltering <= 0 ? -1
                                      : s.anisotropicFiltering >= 16 ? 5
                                      : s.anisotropicFiltering >= 8  ? 4
                                      : s.anisotropicFiltering >= 4  ? 3
                                      : s.anisotropicFiltering >= 2  ? 2 : 1;
        cvars::present_letterbox = s.letterbox;
        cvars::fps_overlay = s.showFps;
        patches::SetMaxFrameRate(s.frameRate); // also applied without the UI (headless)
        // Test aid: SMR_VBLANK_HZ changes the emulated vblank rate (default 60).
        if (const char* hz = getenv("SMR_VBLANK_HZ"))
            cvars::framerate_limit = strtoull(hz, nullptr, 10);

        g_processor = std::make_unique<xe::cpu::Processor>(g_memory);
        g_emulator = std::make_unique<xe::Emulator>();
        g_kernelState = std::make_unique<xe::kernel::KernelState>(g_memory, g_processor.get(), g_emulator.get());
        g_graphics = std::make_unique<xe::gpu::d3d12::D3D12GraphicsSystem>();

        CreateSystemThread("gpu interrupts", InterruptThread);

        const xe::X_STATUS status = g_graphics->Setup(g_processor.get(), g_kernelState.get(), appContext, true);
        if (XFAILED(status))
        {
            Log("[gpu] Direct3D 12 graphics system setup failed (0x%08X)", status);
            return false;
        }
        Log("[gpu] Xenia Direct3D 12 GPU backend ready (render scale %dx: %dx%d)", scale, 1280 * scale, 720 * scale);
        ApplyDisplaySettings();

        if (const char* s = getenv("SMR_CAPTURE_PNG"))
            std::thread(CaptureThread, uint32_t(strtoul(s, nullptr, 10))).detach();
        return true;
    }

    void ApplyDisplaySettings()
    {
        const Settings& s = g_settings;
        using Fx = xe::gpu::CommandProcessor::SwapPostEffect;
        if (auto* cp = g_graphics->command_processor())
            cp->SetDesiredSwapPostEffect(s.antialiasing == "fxaa_extreme" ? Fx::kFxaaExtreme
                                         : s.antialiasing == "fxaa"       ? Fx::kFxaa
                                         : s.antialiasing == "smaa"       ? Fx::kSmaa
                                                                          : Fx::kNone);
        if (auto* presenter = g_graphics->presenter())
        {
            using Paint = xe::ui::Presenter::GuestOutputPaintConfig;
            Paint config;
            config.SetAllowOverscanCutoff(true);
            config.SetEffect(s.scaling == "fsr" ? Paint::Effect::kFsr
                             : s.scaling == "cas" ? Paint::Effect::kCas
                                                  : Paint::Effect::kBilinear);
            config.SetCasAdditionalSharpness(s.scaling == "cas" ? s.sharpness : 0.0f);
            config.SetFsrSharpnessReduction(s.scaling == "fsr" ? s.sharpness : Paint::kFsrSharpnessReductionDefault);
            config.SetDither(true);
            presenter->SetGuestOutputPaintConfigFromUIThread(config);
        }
    }

    std::unique_ptr<xe::ui::ImmediateDrawer> CreateImmediateDrawer()
    {
        return g_graphics && g_graphics->provider() ? g_graphics->provider()->CreateImmediateDrawer() : nullptr;
    }

    xe::ui::Presenter* GetPresenter() { return g_graphics ? g_graphics->presenter() : nullptr; }
}

// ================================================================ Vd* imports
SMR_IMPORT(VdInitializeEngines) { Ret(ctx, 1); }
SMR_IMPORT(VdShutdownEngines) { Ret(ctx, 0); }

SMR_IMPORT(VdSetGraphicsInterruptCallback)
{
    Log("[gpu] interrupt callback %08X data %08X", Arg32(ctx, 0), Arg32(ctx, 1));
    g_graphics->SetInterruptCallback(Arg32(ctx, 0), Arg32(ctx, 1));
    Ret(ctx, 0);
}

SMR_IMPORT(VdInitializeRingBuffer)
{
    // (physical address, log2(size in qwords))
    g_graphics->InitializeRingBuffer(Arg32(ctx, 0), Arg32(ctx, 1));
    Ret(ctx, 0);
}

SMR_IMPORT(VdEnableRingBufferRPtrWriteBack)
{
    // (physical address, log2(block size))
    g_graphics->EnableReadPointerWriteBack(Arg32(ctx, 0), Arg32(ctx, 1));
    Ret(ctx, 0);
}

SMR_IMPORT(VdSetSystemCommandBufferGpuIdentifierAddress) { Ret(ctx, 0); }

SMR_IMPORT(VdGetSystemCommandBuffer)
{
    if (Arg32(ctx, 0)) St32(Arg32(ctx, 0), 0xBEEF0000);
    if (Arg32(ctx, 1)) St32(Arg32(ctx, 1), 0xBEEF0001);
    Ret(ctx, 0);
}

SMR_IMPORT(VdInitializeScalerCommandBuffer)
{
    // Fill the title's scaler command space with type-2 NOPs (it is executed by the CP).
    const uint32_t dest = Arg32(ctx, 9);
    if (dest)
        for (uint32_t i = 0; i < 0x1CC / 4; i++)
            St32(dest + i * 4, 0x80000000);
    Ret(ctx, 0x1CC / 4);
}

namespace smr::debug { void ProfileThisThread(); }

SMR_IMPORT(VdSwap)
{
    // (PVOID BufferPtr, PVOID FetchPtr, PVOID, PDWORD, PDWORD, PDWORD FrontBufferPtr,
    //  PDWORD TextureFormatPtr, PDWORD ColorSpacePtr, PDWORD Width, PDWORD Height)
    // The title reserved 64 dwords in the ring at BufferPtr. Replace them with the packets
    // Xenia's command processor expects: the front buffer's texture fetch constant (with a
    // physical base address) and Xenia's swap packet.
    const uint32_t buffer = Arg32(ctx, 0), fetch = Arg32(ctx, 1);
    uint32_t f[6];
    for (int i = 0; i < 6; i++)
        f[i] = Ld32(fetch + i * 4);
    const uint32_t frontVirtual = f[1] & 0xFFFFF000;                // base_address << 12
    const uint32_t frontPhysical = g_memory->GetPhysicalAddress(frontVirtual);
    f[1] = (f[1] & 0x00000FFF) | (frontPhysical & 0xFFFFF000);
    const uint32_t width = Ld32(Arg32(ctx, 8)), height = Ld32(Arg32(ctx, 9));

    smr::debug::ProfileThisThread();
    // Frame rate log (every 30 s).
    {
        static auto windowStart = std::chrono::steady_clock::now();
        static uint32_t frames = 0;
        frames++;
        const auto now = std::chrono::steady_clock::now();
        const double secs = std::chrono::duration<double>(now - windowStart).count();
        if (secs >= 30.0)
        {
            Log("[gpu] %.1f fps (game frames)", frames / secs);
            frames = 0;
            windowStart = now;
        }
    }

    for (uint32_t i = 0; i < 64; i++)
        St32(buffer + i * 4, 0);
    uint32_t o = 0;
    St32(buffer + 4 * o++, xe::gpu::xenos::MakePacketType0(0x4800 /* SHADER_CONSTANT_FETCH_00_0 */, 6));
    for (int i = 0; i < 6; i++)
        St32(buffer + 4 * o++, f[i]);
    St32(buffer + 4 * o++, xe::gpu::xenos::MakePacketType3(xe::gpu::xenos::PM4_XE_SWAP, 4));
    St32(buffer + 4 * o++, xe::gpu::xenos::kSwapSignature);
    St32(buffer + 4 * o++, frontPhysical);
    St32(buffer + 4 * o++, width);
    St32(buffer + 4 * o++, height);
    Ret(ctx, 0);
}

SMR_IMPORT(VdIsHSIOTrainingSucceeded) { Ret(ctx, 1); }
SMR_IMPORT(VdPersistDisplay) { if (Arg32(ctx, 1)) St32(Arg32(ctx, 1), 0); Ret(ctx, 0); }
SMR_IMPORT(VdRetrainEDRAM) { Ret(ctx, 0); }
SMR_IMPORT(VdRetrainEDRAMWorker) { Ret(ctx, 0); }
SMR_IMPORT(VdEnableDisableClockGating) { Ret(ctx, 0); }
SMR_IMPORT(VdSetDisplayMode) { Ret(ctx, 0); }
SMR_IMPORT(VdSetDisplayModeOverride) { Ret(ctx, 0); }
SMR_IMPORT(VdCallGraphicsNotificationRoutines) { Ret(ctx, 0); }

