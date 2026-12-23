// (scbl-nx) Compares settings at one spot of one run: SCBL_AB=<what>[+<what>...]:<seconds a phase>. It goes round, first
// everything on, then each named thing off (or as before):
//   lane    the extra lanes (threads.cpp, SCBL_LANE_THREADS), all of them
//   anim    the lanes of AnimThread2 and 3 (without its lane the third works only as often as in the game, anim_threads.cpp)
//   third   the lane of AnimThread3 only (needs it in SCBL_LANE_THREADS)
//   narrow  the first lane (Particles) kept off host core 1 (cores_switch.h)
//   rays    the native Havok ray queries
//   pad     the GamePad's UI left out (pad_ui.cpp)
// The player stands still for a minute or two; the log then has the frame rate of each phase. The first second after a
// switch does not count (frames made under both settings), nor does a frame over 200 ms (a load, a pause).
// SCBL_AB_TRACE=1: every third round also writes who waits for whom (logs/events_<n>.txt, tools/scbl/evwait.py) for the
// last second of each phase; the file is written while the next phase's first second does not count.
#include "ab_test.h"

#include <chrono>
#include <cstdlib>
#include <cstring>

#include "runtime.h"

namespace ab {
std::atomic<bool> g_native_rays{true}, g_skip_pad_ui{true};
namespace {
enum Phase { kAllOn, kNoLane, kNoAnim, kNoThird, kNarrow, kNoRays, kPadUi, kPhases };
const char* const kNames[kPhases] = {"all on", "no lanes", "no anim lanes", "no 3rd anim", "lane on 2+3", "no native rays", "GamePad UI"};
struct Sum {
    double ms = 0, worst = 0;
    int frames = 0;
    double fps() const { return ms > 0 ? 1000.0 * frames / ms : 0; }
    void add(double v) { ms += v; frames++; if (v > worst) worst = v; }
};
void apply(int p) {
    threads::set_lanes(p == kNoLane ? 0 : p == kNoAnim ? ~6u : p == kNoThird ? ~4u : ~0u, p != kNoLane && p != kNarrow);
    g_native_rays.store(p != kNoRays, std::memory_order_relaxed);
    g_skip_pad_ui.store(p != kPadUi, std::memory_order_relaxed);
}
}  // namespace

void on_swap() {
    using clock = std::chrono::steady_clock;
    static double seconds = 8;
    static bool use[kPhases] = {true};
    static const bool active = [] {
        const char* e = getenv("SCBL_AB");
        if (!e || !*e || *e == '0') return false;
        if (const char* p = strchr(e, ':'); p && atof(p + 1) >= 2) seconds = atof(p + 1);
        use[kNoLane] = strstr(e, "lane");
        use[kNoAnim] = strstr(e, "anim");
        use[kNoThird] = strstr(e, "third");
        use[kNarrow] = strstr(e, "narrow");
        use[kNoRays] = strstr(e, "rays");
        use[kPadUi] = strstr(e, "pad");
        const bool ok = use[kNoLane] || use[kNoAnim] || use[kNoThird] || use[kNarrow] || use[kNoRays] || use[kPadUi];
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
    static const bool trace = getenv("SCBL_AB_TRACE") && *getenv("SCBL_AB_TRACE") == '1';
    static int round = 0;
    static bool traced = false;
    if (trace && !traced && round % 3 == 2 && at > seconds - 1.1) {
        traced = true;
        LOG("[ab] trace: %s", kNames[which]);
        threads::evtrace_start(1.0);
    }
    if (at < seconds) return;
    traced = false;
    LOG("[ab] %-14s %.2f fps (%d frames, worst %.0f ms)", kNames[which], phase.fps(), phase.frames, phase.worst);
    phase = {};
    do which = (which + 1) % kPhases;
    while (!use[which]);
    if (which == kAllOn) round++;
    apply(which);
    start = now;
}
}  // namespace ab
