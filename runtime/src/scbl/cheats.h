#pragma once
#include "ppc.h"
namespace cheats {
// SCBL_INVINCIBLE=1 (test aid): keeps the game's own invincible flag set on the player's pawn. Called from a hook that runs
// often during play (havok_rays.cpp).
void tick(Cpu* c);
extern uint32_t g_main_thread;  // the game's main thread, once it has collected garbage (gc.cpp)
}
