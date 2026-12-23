// (scbl-nx) The game has three animation threads, which take models from one lock-free queue while the main thread waits for
// all three. CSCAnimThreading::StartWork starts the third only when the game's rendering thread is idle at that moment (the
// two share core 0, and the rendering thread goes first): 79 of 226 times on the console, and then it mostly started after
// the others had done the work (event trace, 2026-12-23). The other two worked 12 ms a frame together, and the main
// thread waited about 7 ms for them. With a lane of its own (threads.cpp, SCBL_LANE_THREADS) the third takes nothing from
// the rendering thread, so it is then always started (not by default: see lane_of in threads.cpp). Each of the three has its own Havok memory and work data already, and
// the game itself runs them side by side whenever the rendering thread is idle.
// SCBL_ANIM3=0: as the game does.
#include <cstdlib>

#include "runtime.h"

extern "C" void f_02234DD0_orig(Cpu* c);
extern "C" void f_020C5544(Cpu* c);  // WorkerThread::Tick: starts the thread's work

// CSCAnimThreading::StartWork(EWorkType)
extern "C" void hook_02234DD0(Cpu* c) {
    static const bool wanted = !getenv("SCBL_ANIM3") || *getenv("SCBL_ANIM3") != '0';
    static const int lane = wanted ? threads::lane_named("Blacklist::AnimThread3") : -1;
    const uint32_t self = c->r[3], type = c->r[4];
    const int32_t forced = int32_t(ld32(0x10AD73AC));  // GetNumberOfThread: a debug setting, else the object's count
    const int32_t n = forced != -1 ? forced : int32_t(ld32(self + 0x18));
    // (type 2 has a thread of its own; one thread or none: the main thread does the work here)
    if (n <= 1 || type == 2 || !threads::lane_on(lane)) return f_02234DD0_orig(c);
    for (int32_t i = 0; i < n; i++) {
        const uint32_t thread = ld32(ld32(self + 0x1C) + 4 * uint32_t(i));
        st32(thread + 0x2CC0, type);  // CAnimThread: the kind of work
        c->r[3] = thread;
        f_020C5544(c);
    }
}
