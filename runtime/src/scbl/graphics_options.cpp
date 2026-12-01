// (scbl-nx) Graphics options of the game itself, set from env.txt.
//
// The Wii U build keeps the PC version's LeadVideoOptions, but its Lead_ApplyVideoOptions reads only the render size;
// the shadows come from Details::BuildShadowParams (021A9F50), which on the Wii U ignores the options and fills
// l3d::ShadowParams with fixed values: +0 the shadow map's size (880, the 880x880 depth pass of every frame), +4 1.0,
// +8 8.0, and flags. SCBL_SHADOW_SIZE replaces the size (the game's 880 when unset): a smaller map costs less GPU time
// in the shadow pass and when the lit passes sample it, at the price of blockier shadow edges. Default 640.
#include <atomic>
#include <cstdlib>

#include "runtime.h"

extern "C" void f_021A9F50_orig(Cpu* c);

namespace {
uint32_t shadow_size() {
    static const uint32_t v = [] {
        // (unset: 640, the port's default since 2026-12-01 (the user's choice: faster in lamp-lit rooms);
        // SCBL_SHADOW_SIZE=0: the game's own 880)
        const char* e = getenv("SCBL_SHADOW_SIZE");
        long n = (e && *e) ? strtol(e, nullptr, 10) : 640;
        if (n <= 0) return 0u;
        // (at least 640: at 512 a mission's loading hung for good, the main thread waiting in UGameEngine::Tick's map
        // load, 2026-12-01; 640 and 880 load fine)
        n = n < 640 ? 640 : n > 2048 ? 2048 : n;
        n &= ~15L;  // (a multiple of 16, as the game's own size)
        LOG("[gfx] shadow map %ldx%ld (SCBL_SHADOW_SIZE; the game's own: 880x880)", n, n);
        return uint32_t(n);
    }();
    return v;
}
}  // namespace

// Details::BuildShadowParams(l3d::ShadowParams& out, const LeadVideoOptions&)
extern "C" void hook_021A9F50(Cpu* c) {
    const uint32_t params = c->r[3];
    f_021A9F50_orig(c);
    if (const uint32_t size = shadow_size()) st32(params + 0, size);
}

// (scbl-nx) the game's own FXAA (PostPass::RenderFXAA 038CC954): PostPass::Render (038CD034) runs it when the pass's
// byte +5 is set. Unless SCBL_FXAA=1 (or the pause menu's "Anti-aliasing: on") the hook clears it at each call: the game takes its
// own path without FXAA, and the GPU saves the full-screen pass (no CPU time: the GPU's work)
extern "C" void f_038CD034_orig(Cpu* c);
std::atomic<int> g_gameFxaa{-1};  // -1: env.txt's (default off)
void set_game_fxaa(bool on) { g_gameFxaa.store(on ? 1 : 0); }
extern "C" void hook_038CD034(Cpu* c) {
    int on = g_gameFxaa.load();
    if (on < 0) {
        const char* e = getenv("SCBL_FXAA");
        on = e && *e && atoi(e) != 0;  // (off unless SCBL_FXAA=1: the port's default since 2026-12-01)
        g_gameFxaa.store(on);
    }
    static bool logged = false;
    if (!logged) {
        logged = true;
        LOG("[gfx] the game's FXAA: %s (its flag %u; SCBL_FXAA)", on ? "as the game sets it" : "off", ld8(c->r[3] + 5));
    }
    if (!on) st8(c->r[3] + 5, 0);
    f_038CD034_orig(c);
}
