#pragma once
#include "ppc.h"
namespace cheats {
// SCBL_CHEATS=1: the pause menu's Extras page gets a row for each (settings_menu.cpp). All off at every start.
enum Cheat { kInvincible, kInvisible, kAmmo, kGadgets, kExecute, kMoney, kCount };
bool menu_enabled();
int level(int cheat);                         // 0: off
void set_level(Cpu* c, int cheat, int value);  // on the game's main thread

void tick(Cpu* c);              // the test aids; called from a hook that runs often during play (havok_rays.cpp)
extern uint32_t g_main_thread;  // the game's main thread, once it has collected garbage (gc.cpp)
}
