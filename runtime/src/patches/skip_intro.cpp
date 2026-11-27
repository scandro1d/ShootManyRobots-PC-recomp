// Skipping the intro logos with Start on a controller or Enter (or the keyboard's Start keys).
//
// The game object lives at *0x82D94ED8. While the splash runs its state (+12) is 1; when the
// Flash movie ends it calls the native GUI.SplashScreen.SplashScreenIsDone, which is
// sub_8224F638(game): if start-up loading is finished it ends the splash right away
// (sub_8224F598(game, 1): state 2, remove the Splasher screen, go to the title screen),
// otherwise it sets +837 so the splash ends as soon as loading is. A skip calls that same
// function early, so the game takes its normal path out of the splash.
//
// In-game cut-scenes (campfire moments) are deliberately not skippable: the game has no skip
// of its own, and ending them early left the player character out of the level (NOTES.md).
//
// SkipIntroTick is called once per frame from the main loop (patches/frame_rate.cpp).
#include "../kernel/kernel.h"
#include "../settings.h"

extern "C" PPC_FUNC(__imp__sub_8224F638);

namespace smr::patches
{
    void SkipIntroTick(PPCContext& ctx, uint8_t* base)
    {
        constexpr uint32_t kGamePtr = 0x82D94ED8;
        constexpr uint32_t kStateOffset = 12, kSplashDone = 836, kDonePending = 837;
        constexpr uint32_t kStateSplash = 1;

        if (!g_settings.input.skipIntro)
            return;
        // Polled every frame so a press made before the splash is not saved up.
        const bool pressed = input::SkipPressed();

        const uint32_t game = PPC_LOAD_U32(kGamePtr);
        if (pressed && game && PPC_LOAD_U32(game + kStateOffset) == kStateSplash && !PPC_LOAD_U8(game + kSplashDone) &&
            !PPC_LOAD_U8(game + kDonePending))
        {
            Log("[intro] skipped the intro logos");
            input::HoldUntilReleased();
            PPCContext saved = ctx;
            ctx.r3.u64 = game;
            __imp__sub_8224F638(ctx, base);
            ctx = saved;
        }
    }
}
