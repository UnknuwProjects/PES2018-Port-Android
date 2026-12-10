// XAudio and XMA -- the kernel's side of sound. The mixer itself is XAudio2,
// statically linked into the title and so already recompiled; what it needs
// from the kernel is a render driver to pace it and hand its frames to, and
// hardware decoder contexts for its XMA voices. Both live in runtime/apu.
#include <ppc_recomp_shared.h>
#include "kernel.h"
#include "../guest.h"
#include "../log.h"
#include "../apu/audio.h"
#include "../apu/xma.h"
#include "../audio_volume.h"
#include "../env.h"
#include <atomic>
#include <cstdlib>
#include "trace.h"

namespace
{
    constexpr uint32_t X_E_INVALIDARG = 0x80070057;
}

// XAudioRegisterRenderDriverClient(const struct { callback; context; }* client, uint32_t* driverOut)
PPC_FUNC(__imp__XAudioRegisterRenderDriverClient)
{
    auto* client = GuestPtr<be32>(ctx.r3.u32);
    auto* driverOut = GuestPtr<be32>(ctx.r4.u32);
    if (!client || !client[0]) { ctx.r3.u64 = X_E_INVALIDARG; return; }
    uint32_t handle = apu::audio::RegisterClient(client[0], client[1]);
    if (!handle) { ctx.r3.u64 = X_E_INVALIDARG; return; }
    if (driverOut) *driverOut = handle;
    ctx.r3.u64 = X_ERROR_SUCCESS;
}

PPC_FUNC(__imp__XAudioUnregisterRenderDriverClient)
{
    apu::audio::UnregisterClient(ctx.r3.u32);
    ctx.r3.u64 = X_ERROR_SUCCESS;
}

// XAudioSubmitRenderDriverFrame(driver, const float samples[6][256])
PPC_FUNC(__imp__XAudioSubmitRenderDriverFrame)
{
    apu::audio::SubmitFrame(ctx.r3.u32, ctx.r4.u32);
    ctx.r3.u64 = X_ERROR_SUCCESS;
}

// The dashboard's per-category volumes, from the panel's live sliders:
// category 1 is music, the rest is the game's other sound together.
PPC_FUNC(__imp__XAudioGetVoiceCategoryVolume)
{
    static env::LiveValue& music = env::Live("PES17_VOLUME_MUSIC");
    static env::LiveValue& effects = env::Live("PES17_VOLUME_EFFECTS");
    static env::LiveValue& ownMusic = env::Live("PES17_OWN_MUSIC");
    const uint32_t category = ctx.r3.u32;
    const float gain = audiovolume::CategoryGain(
        category, env::LiveReal(music, 100.0), env::LiveReal(effects, 100.0),
        env::LiveFlag(ownMusic));
    // One line per category the title actually asks about, so a log
    // shows which categories this title uses.
    // Log the first ask per category and every later ask whose gain
    // changed: device logs show the change-mask import is never
    // called, so whether a moved slider reaches the mixer at all
    // depends on how often it re-asks here.
    static std::atomic<uint32_t> seen{ 0 };
    static std::atomic<uint32_t> lastGainBits[32];
    if (category < 32) {
        uint32_t bits;
        __builtin_memcpy(&bits, &gain, sizeof(bits));
        const bool first = !(seen.fetch_or(1u << category) & (1u << category));
        if (first || lastGainBits[category].exchange(bits) != bits)
            LOGI("audio: voice category %u %s asked, gain %.2f", category,
                 first ? "first" : "again", gain);
    }
    if (auto* out = GuestPtr<be<float>>(ctx.r4.u32)) *out = gain;
    ctx.r3.u64 = X_ERROR_SUCCESS;
}

// The mixer only fetches a category's volume when this says it changed, and
// its object starts out zeroed, so the first query has to report every
// category changed or every voice is scaled by zero for the whole run.
// A moved panel slider reports every category changed once more.
PPC_FUNC(__imp__XAudioGetVoiceCategoryVolumeChangeMask)
{
    static env::LiveValue& music = env::Live("PES17_VOLUME_MUSIC");
    static env::LiveValue& effects = env::Live("PES17_VOLUME_EFFECTS");
    static env::LiveValue& ownMusic = env::Live("PES17_OWN_MUSIC");
    static audiovolume::ChangeTracker tracker;
    // One argument: the mask pointer is r3. Writing it to r4 left the
    // mixer's mask untouched, so it never refetched a moved slider.
    const uint32_t mask = tracker.Mask(env::LiveReal(music, 100.0),
                                       env::LiveReal(effects, 100.0),
                                       env::LiveFlag(ownMusic));
    if (mask) LOGI("audio: category volume change mask %08x", mask);
    if (auto* out = GuestPtr<be32>(ctx.r3.u32)) *out = mask;
    ctx.r3.u64 = X_ERROR_SUCCESS;
}

// XMACreateContext(void** contextOut)
PPC_FUNC(__imp__XMACreateContext)
{
    uint32_t context = apu::xma::AllocateContext();
    if (auto* out = GuestPtr<be32>(ctx.r3.u32)) *out = context;
    ctx.r3.u64 = context ? X_STATUS_SUCCESS : X_STATUS_NO_MEMORY;
}

PPC_FUNC(__imp__XMAReleaseContext)
{
    apu::xma::ReleaseContext(ctx.r3.u32);
    ctx.r3.u64 = 0;
}
