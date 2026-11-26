// The host controller as the game's GamePad (VPAD) sees it. The platform layer (SDL on a computer, libnx on the
// Switch) fills it; without one it stays at rest.
#pragma once
#include <cstdint>

namespace pad {

// VPAD button bits
enum : uint32_t {
    kA = 0x8000, kB = 0x4000, kX = 0x2000, kY = 0x1000, kLeft = 0x0800, kRight = 0x0400, kUp = 0x0200,
    kDown = 0x0100, kZL = 0x0080, kZR = 0x0040, kL = 0x0020, kR = 0x0010, kPlus = 0x0008, kMinus = 0x0004,
    kHome = 0x0002, kSync = 0x0001, kStickR = 0x00020000, kStickL = 0x00040000,
};

struct State {
    uint32_t buttons = 0;
    float lx = 0, ly = 0, rx = 0, ry = 0;  // -1..1, up positive
};

// the controller the game sees: a Wii U Pro Controller on channel 0 (default; the GamePad reads as disconnected, so
// the game plays on the TV without the touch screen), or the GamePad (SCBL_GAMEPAD=1)
bool pro_controller();

using Source = State (*)();
void set_source(Source source);  // the platform's reader; null: at rest
State read();

}  // namespace pad
