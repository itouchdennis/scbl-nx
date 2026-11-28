// (scbl-nx) GX2 occlusion queries on deko3d (gx2/occlusion.h): at a query's begin and end the GPU writes its
// samples-passed counter into the query memory (dkCmdBufReportCounter, 16 bytes: counter, timestamp); the samples
// are the difference. A report is known to be written when its timestamp, zeroed before, is no longer zero.
#include <deque>
#include <vector>

#include "dk.h"
#include "dk_draw.h"
#include "runtime.h"
#include "gx2/occlusion.h"

namespace gfxdk {
namespace {

constexpr uint32_t kPairs = kOcclusionQuerySize / 32;  // begin and end report of a query
struct Open {
    occlusion::Token token;
    uint32_t pair;
    bool ended;
    bool abandoned = false;  // (scbl-nx) never ended: freed once the GPU wrote its begin report
};
std::deque<Open> g_open;        // render thread
std::vector<uint32_t> g_free;  // render thread
uint64_t g_reports = 0;         // (scbl-nx) reports recorded: work for submit_commands

volatile uint64_t* report(uint32_t pair, uint32_t which) {
    return reinterpret_cast<volatile uint64_t*>(query_memory().cpu + kQuerySize + pair * 32 + which * 16);
}
DkGpuAddr report_gpu(uint32_t pair, uint32_t which) { return query_memory().gpu + kQuerySize + pair * 32 + which * 16; }

void begin(const occlusion::Token& t) {
    // (scbl-nx) one query is open at a time (occlusion::render_op): one begun before and not ended now never will be
    // (the game began another, or polls it no more). Left in the list it held back every later result, which were
    // taken in order: in Paladin every query then ran into the poll limit (~1 fps, 2026-11-28)
    for (Open& o : g_open)
        if (!o.ended) o.abandoned = o.ended = true;
    occlusion_poll();
    // (scbl-nx) the frame's commands may not have started (a query right after a present, before any draw): its
    // reports went into a command buffer submit_commands does not send outside a frame (Paladin, ~1 fps)
    begin_commands();
    occlusion::add_pending(t);
    if (g_free.empty()) {  // (more open than the memory holds: counted as visible)
        occlusion::add_result(t, 0x10000);
        return;
    }
    const uint32_t pair = g_free.back();
    g_free.pop_back();
    report(pair, 0)[1] = 0;
    report(pair, 1)[1] = 0;
    gpu_pass_mark("query begin", nullptr, nullptr);  // (scbl-nx, diagnosis)
    dkCmdBufReportCounter(R.cmd, DkCounter_SamplesPassed, report_gpu(pair, 0));
    gpu_pass_mark("after a query begin", nullptr, nullptr);
    g_reports++;
    g_open.push_back({t, pair, false});
}

void end(const occlusion::Token& t) {
    begin_commands();
    for (Open& o : g_open)
        if (!o.ended && o.token.data == t.data && o.token.generation == t.generation) {
            gpu_pass_mark("query end", nullptr, nullptr);  // (scbl-nx, diagnosis)
            dkCmdBufReportCounter(R.cmd, DkCounter_SamplesPassed, report_gpu(o.pair, 1));
            gpu_pass_mark("after a query end", nullptr, nullptr);
            g_reports++;
            o.ended = true;
            return;
        }
}

}  // namespace

// (scbl-nx) submit_commands counts these as work: a query with no draw between its begin and end recorded only its
// reports, the flushes of a game spinning on its result sent nothing, and the result never came (Paladin, ~1 fps)
uint64_t occlusion_reports() { return g_reports; }

// the queries whose end report the GPU has written: their samples to the game (render thread; each frame and at
// every begin)
void occlusion_poll() {
    // (scbl-nx) every query whose reports the GPU wrote, in any order (an abandoned one: its begin report, so the GPU
    // writes nothing into its pair once it is reused)
    for (auto it = g_open.begin(); it != g_open.end();) {
        Open& o = *it;
        const bool done = o.abandoned ? report(o.pair, 0)[1] != 0
                                      : o.ended && report(o.pair, 0)[1] && report(o.pair, 1)[1];
        if (!done) {
            ++it;
            continue;
        }
        if (!o.abandoned) occlusion::add_result(o.token, report(o.pair, 1)[0] - report(o.pair, 0)[0]);
        g_free.push_back(o.pair);
        it = g_open.erase(it);
    }
}

// (diagnosis) what the renderer holds for a query
void describe(uint32_t data, char* out, size_t size) {
    size_t n = 0, same = 0;
    int k = snprintf(out, size, "%zu open, %zu free; frame %llu open %d, submits %llu, draws %llu, reports %llu",
                     g_open.size(), g_free.size(), (unsigned long long)R.frame, int(frame_open()),
                     (unsigned long long)R.perf.flushes, (unsigned long long)R.drawCount, (unsigned long long)g_reports);
    for (const Open& o : g_open) {
        if (o.token.data != data) continue;
        same++;
        if (k > 0 && size_t(k) < size && same <= 3)
            k += snprintf(out + k, size - k, "; gen %u ended %d abandoned %d reports %d/%d", o.token.generation,
                          int(o.ended), int(o.abandoned), report(o.pair, 0)[1] != 0, report(o.pair, 1)[1] != 0);
        n++;
    }
    if (!n && k > 0 && size_t(k) < size) snprintf(out + k, size - k, "; none for it");
}

void occlusion_init() {
    g_free.clear();
    for (uint32_t i = kPairs; i-- > 0;) g_free.push_back(i);
    occlusion::Backend b;
    b.begin = begin;
    b.end = end;
    b.describe = describe;
    occlusion::set_backend(b);
    occlusion::set_supported(!(getenv("SCBL_NO_QUERIES") && *getenv("SCBL_NO_QUERIES") == '1'));
    LOG("[dk] occlusion queries: %u at a time", kPairs);
}

}  // namespace gfxdk
