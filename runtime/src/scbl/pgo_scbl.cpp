// (scbl-nx) Training builds only (cmake -DSCBL_PGO=GEN, cmake/ScblSwitch.cmake): the profile counters to the SD card.
//
// The game code and the runtime are instrumented (-fprofile-generate=/pgo); libgcov keeps the counters in memory.
// pgo::dump() writes them to sdmc:/switch/scbl/pgo/*.gcda, adding to what an earlier dump left there (libgcov merges),
// and zeroes them, so nothing is counted twice. Called at L3+R3 (both sticks pressed, 1 s) and every SCBL_PGO_AUTO seconds (300; 0: off)
// from the render thread (gfx/deko/backend.cpp).
#include "scbl/pgo_scbl.h"

#ifdef SCBL_PGO_GEN
#include <sys/stat.h>

#include <chrono>
#include <cstdlib>

#include "runtime.h"
#include "platform/host.h"
#ifdef __SWITCH__
#include <switch.h>
#endif
#include <atomic>

extern "C" {
void __gcov_dump(void);
void __gcov_reset(void);
}

namespace pgo {
namespace {
constexpr const char* kPrefix = "sdmc:/switch/scbl";
constexpr const char* kDir = "sdmc:/switch/scbl/pgo";
int g_dumps = 0;
std::chrono::steady_clock::time_point g_last = std::chrono::steady_clock::now();
}  // namespace

bool training() { return true; }

namespace {
std::atomic<bool> g_busy{false};
const char* g_why = "";
// writing ~600 files to the SD card takes a minute or more: on the render thread it froze the game (2026-11-29), so
// it runs on a thread of its own at a low priority while the game goes on (a few counts of the meantime may be lost)
void dump_thread() {
#ifdef __SWITCH__
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3B);
#endif
    // the folder libgcov writes into must exist (its own mkdir does not cope with the "sdmc:" device)
    setenv("GCOV_PREFIX", kPrefix, 1);
    setenv("GCOV_PREFIX_STRIP", "0", 1);
    mkdir(kDir, 0777);
    const auto t0 = std::chrono::steady_clock::now();
    LOG("[pgo] writing the counters to %s (%s) ...", kDir, g_why);
    __gcov_dump();
    __gcov_reset();
    ++g_dumps;
    LOG("[pgo] counters written to %s (%s, dump %d of this session, %.1f s)", kDir, g_why, g_dumps,
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    g_last = std::chrono::steady_clock::now();
    g_busy.store(false);
}
}  // namespace

void dump(const char* why) {
    if (g_busy.exchange(true)) return;
    g_why = why;
    g_last = std::chrono::steady_clock::now();
    host::start_thread(dump_thread, 256 << 10);
}

void tick() {
    static const int seconds = [] {
        const char* e = getenv("SCBL_PGO_AUTO");
        return e && *e ? atoi(e) : 300;
    }();
    if (seconds > 0 && std::chrono::steady_clock::now() - g_last >= std::chrono::seconds(seconds)) dump("every few minutes");
}
}  // namespace pgo
#else
namespace pgo {
bool training() { return false; }
void dump(const char*) {}
void tick() {}
}  // namespace pgo
#endif
