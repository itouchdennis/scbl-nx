// (scbl-nx) GX2 occlusion queries on deko3d (gx2/occlusion.h): at a query's begin and end the GPU writes its
// samples-passed counter into the query memory (dkCmdBufReportCounter, 16 bytes: counter, timestamp); the samples
// are the difference. A report is known to be written when its timestamp, zeroed before, is no longer zero.
#include <deque>
#include <vector>

#include "dk.h"
#include "runtime.h"
#include "gx2/occlusion.h"

namespace gfxdk {
namespace {

constexpr uint32_t kPairs = kOcclusionQuerySize / 32;  // begin and end report of a query
struct Open {
    occlusion::Token token;
    uint32_t pair;
    bool ended;
};
std::deque<Open> g_open;        // render thread
std::vector<uint32_t> g_free;  // render thread

volatile uint64_t* report(uint32_t pair, uint32_t which) {
    return reinterpret_cast<volatile uint64_t*>(query_memory().cpu + kQuerySize + pair * 32 + which * 16);
}
DkGpuAddr report_gpu(uint32_t pair, uint32_t which) { return query_memory().gpu + kQuerySize + pair * 32 + which * 16; }

void begin(const occlusion::Token& t) {
    occlusion_poll();
    occlusion::add_pending(t);
    if (g_free.empty()) {  // (more open than the memory holds: counted as visible)
        occlusion::add_result(t, 0x10000);
        return;
    }
    const uint32_t pair = g_free.back();
    g_free.pop_back();
    report(pair, 0)[1] = 0;
    report(pair, 1)[1] = 0;
    dkCmdBufReportCounter(R.cmd, DkCounter_SamplesPassed, report_gpu(pair, 0));
    g_open.push_back({t, pair, false});
}

void end(const occlusion::Token& t) {
    for (Open& o : g_open)
        if (!o.ended && o.token.data == t.data && o.token.generation == t.generation) {
            dkCmdBufReportCounter(R.cmd, DkCounter_SamplesPassed, report_gpu(o.pair, 1));
            o.ended = true;
            return;
        }
}

}  // namespace

// the queries whose end report the GPU has written: their samples to the game (render thread; each frame and at
// every begin)
void occlusion_poll() {
    while (!g_open.empty()) {
        Open& o = g_open.front();
        if (!o.ended || !report(o.pair, 0)[1] || !report(o.pair, 1)[1]) break;  // (in order: the GPU writes in order)
        const uint64_t samples = report(o.pair, 1)[0] - report(o.pair, 0)[0];
        occlusion::add_result(o.token, samples);
        g_free.push_back(o.pair);
        g_open.pop_front();
    }
}

void occlusion_init() {
    g_free.clear();
    for (uint32_t i = kPairs; i-- > 0;) g_free.push_back(i);
    occlusion::Backend b;
    b.begin = begin;
    b.end = end;
    occlusion::set_backend(b);
    occlusion::set_supported(!(getenv("SCBL_NO_QUERIES") && *getenv("SCBL_NO_QUERIES") == '1'));
    LOG("[dk] occlusion queries: %u at a time", kPairs);
}

}  // namespace gfxdk
