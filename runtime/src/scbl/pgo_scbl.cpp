// (scbl-nx) Training builds only (cmake -DSCBL_PGO=GEN, cmake/ScblSwitch.cmake): the profile counters to the SD card.
//
// The game code and the runtime are instrumented (-fprofile-generate=/pgo); libgcov keeps the counters in memory.
// pgo::dump() writes them to sdmc:/switch/scbl/pgo/*.gcda, adding to what an earlier dump left there (libgcov merges),
// and zeroes them, so nothing is counted twice. Called at L+R+ZL+ZR and every SCBL_PGO_AUTO seconds (300; 0: off)
// from the render thread (gfx/deko/backend.cpp).
#include "scbl/pgo_scbl.h"

#ifdef SCBL_PGO_GEN
#include <sys/stat.h>

#include <chrono>
#include <cstdlib>

#include "runtime.h"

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

void dump(const char* why) {
    // the folder libgcov writes into must exist (its own mkdir does not cope with the "sdmc:" device)
    setenv("GCOV_PREFIX", kPrefix, 1);
    setenv("GCOV_PREFIX_STRIP", "0", 1);
    mkdir(kDir, 0777);
    const auto t0 = std::chrono::steady_clock::now();
    __gcov_dump();
    __gcov_reset();
    g_last = std::chrono::steady_clock::now();
    ++g_dumps;
    LOG("[pgo] counters written to %s (%s, dump %d of this session, %.1f s)", kDir, why, g_dumps,
        std::chrono::duration<double>(g_last - t0).count());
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
