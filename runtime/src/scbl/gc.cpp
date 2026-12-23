// (scbl-nx) UObject::ProcessAsyncCollectGarbage(float seconds): the engine marks the objects still in use and frees the
// others in slices, one per frame, each as long as the frame has time left.
//
// One log line per collection (SCBL_GC_LOG=0: none), for the crash on a freed object at a change of level parts (console,
// lr 02128AE0): marking reached an object that was already freed (its first word a free-list link, 2026-12-23), so a live
// object still pointed to it. The likely cause: the game runs between the slices, and a reference it stores into an object
// that marking has already visited is missed; the console's collections take 11-48 frames, a PC's 6-9. Marking is now
// finished in the frame it starts in, one long frame per collection. Not proven: Linux crashed that way only once, with
// slices of 1 us (SCBL_GC_SLICE_US=1). SCBL_GC_MARK_AT_ONCE=0: in slices, as the game does.
#include <chrono>
#include <cstdlib>

#include "cheats.h"
#include "runtime.h"

namespace render {
uint64_t frame_count();
}

extern "C" void f_021283DC_orig(Cpu* c);

namespace {
constexpr uint32_t kState = 0x10AB2998;     // 3 from UObject::CollectGarbageAsync until the collection's last slice, then 0
constexpr uint32_t kVisited = 0x10ABA6B8;   // how many objects of the list below marking has visited
constexpr uint32_t kListed = 0x10DB6B70;    // the list's length; it grows while marking finds more
constexpr float kMarkSlice = 0.002f;        // seconds; the last one may run on into the next phase for that long

bool marking() { return ld32(kState) == 3 && (int32_t)ld32(kVisited) < (int32_t)ld32(kListed); }
double ms_since(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}
}  // namespace

extern "C" void hook_021283DC(Cpu* c) {
    static const char* const slice = getenv("SCBL_GC_SLICE_US");
    static const bool at_once = !getenv("SCBL_GC_MARK_AT_ONCE") || *getenv("SCBL_GC_MARK_AT_ONCE") != '0';
    static const bool log = !getenv("SCBL_GC_LOG") || *getenv("SCBL_GC_LOG") != '0';
    static uint32_t slices = 0;  // (only the game's main thread collects)
    static double total = 0, longest = 0, mark = 0;
    static uint64_t first = 0;
    if (!slices) first = render::frame_count();
    cheats::g_main_thread = threads::current_thread();
    if (slice && *slice) c->f[1].ps0 = c->f[1].ps1 = (float)(atof(slice) * 1e-6);
    const auto t0 = std::chrono::steady_clock::now();
    f_021283DC_orig(c);
    if (at_once && marking()) {
        do {
            c->f[1].ps0 = c->f[1].ps1 = kMarkSlice;
            f_021283DC_orig(c);
        } while (marking());
        mark = ms_since(t0);
    }
    if (!log) return;
    const double ms = ms_since(t0);
    slices++, total += ms;
    if (ms > longest) longest = ms;
    if (!ld32(kState)) {
        LOG("[gc] a collection: %u slices in %llu frames, %.1f ms in all, longest %.1f ms, marking at once %.1f ms", slices,
            (unsigned long long)(render::frame_count() - first + 1), total, longest, mark);
        slices = 0, total = longest = mark = 0;
    }
}
