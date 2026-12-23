// (scbl-nx) Compares settings at one spot of one run. SCBL_AB=lane:8 switches the extra lane (threads.cpp,
// SCBL_LANE_THREADS) off and on every 8 s, SCBL_AB=rays:8 the native Havok ray queries, SCBL_AB=lane+rays:8 goes round:
// all on, no lane, no native rays. The player stands still for a minute or two; the log then has the frame rate of each
// phase. The first second after a switch does not count (frames made under both settings), nor does a frame over 200 ms
// (a load, a pause).
#include "ab_test.h"

#include <chrono>
#include <cstdlib>
#include <cstring>

#include "runtime.h"

namespace ab {
std::atomic<bool> g_native_rays{true};
namespace {
enum Phase { kAllOn, kNoLane, kNoRays, kPhases };
const char* const kNames[kPhases] = {"all on", "no lane", "no native rays"};
struct Sum {
    double ms = 0, worst = 0;
    int frames = 0;
    double fps() const { return ms > 0 ? 1000.0 * frames / ms : 0; }
    void add(double v) { ms += v; frames++; if (v > worst) worst = v; }
};
void apply(int p) {
    threads::set_lane(p != kNoLane);
    g_native_rays.store(p != kNoRays, std::memory_order_relaxed);
}
}  // namespace

void on_swap() {
    using clock = std::chrono::steady_clock;
    static double seconds = 8;
    static bool use[kPhases] = {true, false, false};
    static const bool active = [] {
        const char* e = getenv("SCBL_AB");
        if (!e || !*e || *e == '0') return false;
        if (const char* p = strchr(e, ':'); p && atof(p + 1) >= 2) seconds = atof(p + 1);
        use[kNoLane] = strstr(e, "lane");
        use[kNoRays] = strstr(e, "rays");
        const bool ok = use[kNoLane] || use[kNoRays];
        LOG("[ab] test \"%s\", %.0f s a phase%s", e, seconds, ok ? "" : ": unknown, off");
        return ok;
    }();
    if (!active) return;
    static clock::time_point start = clock::now(), last = start;
    static int which = kAllOn;
    static Sum phase;
    const auto now = clock::now();
    const double ms = std::chrono::duration<double, std::milli>(now - last).count();
    last = now;
    const double at = std::chrono::duration<double>(now - start).count();
    if (at > 1 && ms < 200) phase.add(ms);
    if (at < seconds) return;
    LOG("[ab] %-14s %.2f fps (%d frames, worst %.0f ms)", kNames[which], phase.fps(), phase.frames, phase.worst);
    phase = {};
    do which = (which + 1) % kPhases;
    while (!use[which]);
    apply(which);
    start = now;
}
}  // namespace ab
