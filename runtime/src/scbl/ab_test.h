// (scbl-nx) A/B test inside one run (ab_test.cpp): SCBL_AB=<what>:<seconds>.
#pragma once
#include <atomic>
namespace ab {
extern std::atomic<bool> g_skip_pad_ui;  // false: the GamePad's UI is drawn too (the "pad" test)
extern std::atomic<bool> g_native_rays;  // false: the game's own Havok ray queries (the "rays" test)
void on_swap();                          // once a frame, on the thread that swaps
}  // namespace ab
