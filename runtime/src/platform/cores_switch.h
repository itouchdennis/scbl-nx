#pragma once
// SwitchWakerHD: core 3 for background work (docs/core3-plan.md). The forwarder's NPDM allows cores 0-3
// (tools/switch/forwarder/patch_hbl.py); an older forwarder or hbmenu gives 0-2. Measured on the console
// ("coreprobe"): a thread on core 3 runs 81-89% of the time at priority 0x2C, 76-78% at 0x3B, in the title and
// in play. WWHD_CORE3=0 (settings.ini [dev]) or the debug server's "core3 0" keeps everything on cores 0-2.
#include <switch.h>

#include <atomic>
#include <cstdlib>

namespace cores {
// whether the process may use core 3 (the forwarder's NPDM)
inline bool allowed() {
    static const bool a = [] {
        u64 mask = 0;
        return R_SUCCEEDED(svcGetInfo(&mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0)) && (mask & 0x8);
    }();
    return a;
}
// WWHD_CORE3=0 at the start, or the debug server's "core3 0|1" (comparisons): read at each decision
inline std::atomic<bool>& wanted() {
    static std::atomic<bool> w{[] {
        const char* e = getenv("WWHD_CORE3");
        return !(e && *e && atoi(e) == 0);
    }()};
    return w;
}
// true when background work goes to core 3 now
inline bool core3() { return allowed() && wanted().load(std::memory_order_relaxed); }

// The game's threads of emulated cores 0 and 2 (WorkerMgr, update_ubo, resource and audio threads) on host cores 0, 2
// and 3 instead of 0 and 2, where the render thread and the host service threads preempt them; the main thread, alone
// on core 1, waits for their jobs (docs/guest-core3-plan.md: +1.9% fps at the Outset village with PGO). On when the
// process has core 3; WWHD_GUEST_CORE3=0 (settings.ini [dev]) or the debug server's "guestcore3 0|1": read each time a
// thread takes its emulated core. The background shader list (also core 3) then goes about half as fast.
inline std::atomic<bool>& guest_wanted() {
    static std::atomic<bool> w{[] {
        const char* e = getenv("WWHD_GUEST_CORE3");
        return !(e && *e && atoi(e) == 0);
    }()};
    return w;
}
// (scbl-nx) the extra lane's thread may use core 1 too (place_guest_thread); scbl/ab_test.cpp switches it
inline std::atomic<bool>& lane_wide() {
    static std::atomic<bool> w{true};
    return w;
}
// (scbl-nx) the host priority of a guest thread, 0x3B, or one step above it; other priorities (raised threads) stay
inline void set_guest_priority(bool above) {
    thread_local int applied = 0;
    if (applied == (above ? 1 : 0)) return;
    applied = above ? 1 : 0;
    s32 prio = 0;
    const s32 want = above ? 0x3A : 0x3B;
    if (R_SUCCEEDED(svcGetThreadPriority(&prio, threadGetCurHandle())) && (prio == 0x3A || prio == 0x3B) && prio != want)
        svcSetThreadPriority(threadGetCurHandle(), u32(want));
}
// a guest thread of emulated core `core` that just took it: its host cores follow guest_wanted() (the thread's own
// setting is changed, so a switch at run time reaches every thread the next time it runs)
// (scbl-nx) core 3 and up: an extra lane (threads.cpp kLane) with the host cores in lane_mask (0: chosen here); `above`:
// the thread goes before the main thread in the game
inline void place_guest_thread(uint32_t core, uint32_t lane_mask, bool above) {
    thread_local int applied = -1;
    // Particles' lane: host cores 1, 2 and 3. On 2 and 3 alone it held its lane 75% of the time but ran 37% (console,
    // 2026-12-23): the render thread, the audio and the host services there go before it, while core 1 was idle for a
    // third of the time, with the main thread waiting for Particles. So it may take core 1 whenever emulated core 1's
    // threads do not run, and these get a host priority one step above it, so that they never wait for it.
    // A lane's thread that goes before the main thread (AnimThread2) gets that step too: it then takes host core 0 from
    // the game's rendering thread at once.
    if (core >= 3) {
        const u32 mask = !allowed() ? 0x5u : lane_mask ? lane_mask : lane_wide().load(std::memory_order_relaxed) ? 0xEu : 0xCu;
        set_guest_priority(above && allowed());
        if (applied == int(0x100 | mask)) return;
        applied = int(0x100 | mask);
        svcSetThreadCoreMask(threadGetCurHandle(), (mask & 8) ? 3 : s32(__builtin_ctz(mask)), mask);
        return;
    }
    set_guest_priority(core == 1 && allowed() && lane_wide().load(std::memory_order_relaxed));
    // (scbl-nx) emulated core 1 (the main thread's): its threads keep host_switch.h's start placement (core 1 first,
    // any of 0-2), also a thread moved there from another core, which kept that core's mask before: AnimThread1
    // (SCBL_THREAD_CORES) ran on host cores 0 and 3 while holding core 1, against the game's rendering thread on host
    // core 0, and got only ~60% of the time it held its core while the main thread waited for it (2026-11-30)
    if (core == 1) {
        if (applied != -1 && applied != 2) svcSetThreadCoreMask(threadGetCurHandle(), 1, 0x7u);
        applied = 2;
        return;
    }
    const int want = int(core) * 2 + (allowed() && guest_wanted().load(std::memory_order_relaxed) ? 1 : 0);
    if (want == applied) return;
    applied = want;
    // (scbl-nx) with core 3: emulated core 0's threads on host cores 0 and 3, core 2's on 2 and 3 (was 0, 2 and 3 for
    // both): Blacklist's audio renderer (core 2, raised priority) took host core 0 from the game's rendering thread
    // (emulated core 0), which then held its core 81% of the time but ran 64% (2026-11-29)
    const u32 mask = (want & 1) ? (core == 0 ? 0x9u : 0xCu) : 0x5u;
    svcSetThreadCoreMask(threadGetCurHandle(), s32(core), mask);
}
}  // namespace cores
