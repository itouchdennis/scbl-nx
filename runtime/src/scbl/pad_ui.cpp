// (scbl-nx) The GamePad's user interface. UI::Manager::RenderHandler draws every UI movie of each screen in turn: 0 the TV,
// 1 the GamePad, 2 the TV's in the special mode. A Switch shows the TV's picture, so the renderer drops the GamePad's draws
// (about 157 a frame on the console, 2026-12-23), but the main thread still built them all; it is the limit in heavy
// scenes. While the GamePad's picture is not shown, its movies are now passed over the way the game passes over a hidden
// one: UI::Element::OnRender leaves out the drawing when the byte at +0x1F0 is set and still takes the movie's new state.
// The movies' logic runs as before.
// On a PC this saves 0.21 of 0.5 ms a frame (2026-12-23); not measured on the Switch yet.
// SCBL_PAD_UI=1: drawn as the game does. SCBL_UI_STATS=1: the time per screen and the most expensive elements (by their
// virtual table, which names the class: Blacklist.rpx's symbols), every 300 frames.
#include <chrono>
#include <cstdlib>
#include <map>

#include "ab_test.h"
#include "runtime.h"
#ifdef __SWITCH__
#include "gfx/switch_renderer.h"
#endif

extern "C" void f_0273C58C_orig(Cpu* c);
extern "C" void f_0273C2E0_orig(Cpu* c);

namespace {
constexpr uint32_t kManagerHal = 0x194;   // UI::Manager -> UI::UIHAL
constexpr uint32_t kHalScreen = 0x8C0;    // UI::UIHAL: the screen being drawn (EScreenDef)
constexpr uint32_t kElementHidden = 0x1F0;  // UI::Element, a byte
constexpr uint32_t kPad = 1;

uint32_t g_hal = 0;  // while RenderHandler runs (only the game's main thread draws the UI)
struct Stats {
    uint64_t ns = 0;
    uint32_t movies = 0;
} g_stats[3];
std::map<uint32_t, Stats> g_elements;  // by the element's virtual table; with SCBL_UI_STATS only

bool pad_wanted() {
    static const bool always = getenv("SCBL_PAD_UI") && *getenv("SCBL_PAD_UI") == '1';
    if (always || !ab::g_skip_pad_ui.load(std::memory_order_relaxed)) return true;
#ifdef __SWITCH__
    return gfxsw::gamepad_picture_drawn();
#else
    return false;
#endif
}
bool stats_on() {
    static const bool on = getenv("SCBL_UI_STATS") && *getenv("SCBL_UI_STATS") == '1';
    return on;
}
}  // namespace

// UI::Manager::RenderHandler(Slot<bool, bool>*)
extern "C" void hook_0273C58C(Cpu* c) {
    g_hal = ld32(c->r[3] + kManagerHal);
    f_0273C58C_orig(c);
    g_hal = 0;
    if (!stats_on()) return;
    static uint32_t frames = 0;
    if (++frames < 300) return;
    LOG("[ui] per frame: TV %.2f ms (%.1f movies), GamePad %.2f ms (%.1f), TV special %.2f ms (%.1f)",
        g_stats[0].ns / 1e6 / frames, double(g_stats[0].movies) / frames, g_stats[1].ns / 1e6 / frames,
        double(g_stats[1].movies) / frames, g_stats[2].ns / 1e6 / frames, double(g_stats[2].movies) / frames);
    for (int i = 0; i < 4 && !g_elements.empty(); i++) {
        auto most = g_elements.begin();
        for (auto it = g_elements.begin(); it != g_elements.end(); ++it)
            if (it->second.ns > most->second.ns) most = it;
        LOG("[ui]   element with table %08X: %.2f ms a frame (%.1f)", most->first, most->second.ns / 1e6 / frames, double(most->second.movies) / frames);
        g_elements.erase(most);
    }
    g_elements.clear();
    for (Stats& s : g_stats) s = {};
    frames = 0;
}

// UI::Element::OnRender(Scaleform::Render::Renderer2D*)
extern "C" void hook_0273C2E0(Cpu* c) {
    const uint32_t screen = g_hal ? ld32(g_hal + kHalScreen) : 0;
    const uint32_t hidden = c->r[3] + kElementHidden;
    const bool skip = screen == kPad && !ld8(hidden) && !pad_wanted();
    if (!stats_on()) {
        if (skip) st8(hidden, 1);
        f_0273C2E0_orig(c);
        if (skip) st8(hidden, 0);
        return;
    }
    const uint32_t table = ld32(c->r[3] + 0x208);  // (UI::Element keeps it behind its members)
    const auto t0 = std::chrono::steady_clock::now();
    if (skip) st8(hidden, 1);
    f_0273C2E0_orig(c);
    if (skip) st8(hidden, 0);
    const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
    Stats& e = g_elements[table];
    e.ns += ns;
    e.movies++;
    if (screen > 2) return;
    g_stats[screen].ns += ns;
    g_stats[screen].movies++;
}
