// (scbl-nx) GX2 occlusion queries: see occlusion.h
#include "occlusion.h"
#include "runtime.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <unordered_map>

namespace occlusion {
namespace {

struct Query {
    uint32_t generation = 0;
    uint32_t pending = 0;  // draws whose samples have not come back yet
    bool ended = false;    // the render thread got the end
    bool ready = true;
    uint64_t samples = 0;
    uint32_t polls = 0;    // polls while not ready (a stalled query gives up, below)
    std::chrono::steady_clock::time_point firstMiss{};
    // (scbl-nx) the last result this query had, and whether this generation was answered before its own came
    uint64_t last = 0x10000;
    bool hasLast = false, answered = false;
    uint8_t seen = 0;  // (scbl-nx) the last real results, one bit each (newest lowest): 1 visible
    uint64_t lastVisible = 0;  // (scbl-nx) the samples of its last real result that was not 0
    uint64_t before = 0;       // (scbl-nx) the samples of the real result before the last one
};
std::mutex g_mutex;
std::unordered_map<uint32_t, Query> g_queries;
std::atomic<bool> g_supported{false};
Token g_active;  // render thread only
Backend g_backend;
std::atomic<uint64_t> g_ops[4];  // (diagnosis) begins, ends, ends of another query, ends of a stale generation

// (diagnosis) every 2000 finished queries: how many saw no sample at all
uint64_t g_done = 0, g_zero = 0, g_timedOut = 0, g_stale = 0;
void finish_if_done(Query& q) {
    if (!q.ended || q.pending || q.ready) return;
    q.ready = true;
    q.before = q.last;
    q.last = q.samples;
    q.hasLast = true;
    q.seen = uint8_t((q.seen << 1) | (q.samples != 0));
    if (q.samples) q.lastVisible = q.samples;
    g_done++;
    g_zero += q.samples == 0;
    if (g_done % 2000 == 0) {
        LOG("[gx2] occlusion queries: %llu done, %llu with 0 samples (%.0f%%), %llu timed out, %llu answered with the last "
            "result", (unsigned long long)g_done, (unsigned long long)g_zero, 100.0 * double(g_zero) / double(g_done),
            (unsigned long long)g_timedOut, (unsigned long long)g_stale);
    }
}

}  // namespace

void set_supported(bool on) { g_supported = on; }
void set_backend(const Backend& b) { g_backend = b; }
bool supported() { return g_supported; }

uint32_t guest_begin(uint32_t data) {
    std::lock_guard<std::mutex> lk(g_mutex);
    Query& q = g_queries[data];
    q.generation++;
    q.pending = 0;
    q.ended = false;
    q.ready = false;
    q.samples = 0;
    q.polls = 0;
    q.answered = false;
    return q.generation;
}

// (scbl-nx) the answer for a query whose own result has not come yet: its last result, unless that was "hidden" while
// one of the two before it was visible. With the game's code faster, 59% of the queries in a lamp-lit room were
// answered before their result (13% before), and the B-39 tank's lamp went black whenever the camera turned fast (its
// last result came from another view). Always "visible" instead drew flares that stay hidden (Sam's goggles seen from
// behind, 2026-11-30): a query hidden in its last three results stays hidden. SCBL_QUERY_STALE_VISIBLE=0: the last
// result as it was.
// The samples of the visible answer are its last visible result's: the game scales a flare by them (0x10000, "all",
// made Sam's goggles glow far too bright, 2026-11-30).
// (scbl-nx) set while the game's VisibilityPass::ProcessQueryResults runs (its light and geometry queries; the lens
// flares' come from ProcessFlareQueryResults): scbl/visibility_hooks.cpp
thread_local int t_lightQueries = 0;
int& light_queries_scope() { return t_lightQueries; }

// (scbl-nx) the flares' queries are waited for, as the game does (VisibilityPass WaitForQuery spins until the result
// is there). ProcessFlareQueryResults stores two results per flare (its visible samples, +0x400, and a second one,
// +0x38) that the flare's brightness comes from: with one of them from another frame Sam's suit lights flickered,
// glowed too bright or showed up at the screen's edge (2026-12-01). Only a few flares a frame, sent together: the first
// wait covers the others. SCBL_QUERY_FLARES=two|last|hidden: answered at once instead.
static bool flares_wait() {
    static const bool w = [] {
        const char* e = getenv("SCBL_QUERY_FLARES");
        return !(e && *e && *e != 'w');
    }();
    return w;
}

static uint64_t stale_answer(uint64_t last, uint8_t seen, uint64_t lastVisible, uint64_t before) {
    // (scbl-nx) the light and geometry queries: a late one is visible (a light drawn once too often instead of the
    // B-39 tank's lamp going black while the camera turns); the flares keep their last result (Sam's goggles)
    static const bool lights = !(getenv("SCBL_QUERY_LIGHTS_VISIBLE") && *getenv("SCBL_QUERY_LIGHTS_VISIBLE") == '0');
    if (lights && t_lightQueries && last == 0) return lastVisible ? lastVisible : 0x10000;
    // the flares (everything else the game waits for): visible only when its last two results were, with the smaller
    // of the two. With the last one alone, Sam's goggles glowed through his head for a frame after the camera turned
    // behind him, and too bright (the samples of another view), 2026-12-01
    // SCBL_QUERY_FLARES: two (default, as above), last (the last result), hidden (a late flare is not drawn)
    static const int flares = [] {
        const char* e = getenv("SCBL_QUERY_FLARES");
        if (e && *e == 'l') return 1;
        if (e && *e == 'h') return 2;
        if (e && *e == 't') return 0;
        return 3;  // wait (default): see flares_wait()
    }();
    if (lights && !t_lightQueries) {
        if (flares == 1) return last;
        if (flares == 2) return 0;
        return (seen & 0x3) == 0x3 ? (last < before ? last : before) : 0;
    }
    // (off by default: on the console the B-39 lamp still flickered and Sam's goggles glowed through his head with it,
    // 2026-11-30; SCBL_QUERY_STALE_VISIBLE=1 for tests)
    static const bool visible = getenv("SCBL_QUERY_STALE_VISIBLE") && *getenv("SCBL_QUERY_STALE_VISIBLE") == '1';
    return visible && last == 0 && (seen & 0x7) && lastVisible ? lastVisible : last;
}

bool guest_result(uint32_t data, uint64_t& samples, bool* first_miss) {
    std::lock_guard<std::mutex> lk(g_mutex);
    auto it = g_queries.find(data);
    if (it == g_queries.end()) { samples = 0; return true; }  // never begun
    Query& q = it->second;
    if (!q.ready) {
        if (q.answered) {  // (scbl-nx) answered already: the same answer until its own result comes
            samples = stale_answer(q.last, q.seen, q.lastVisible, q.before);
            return true;
        }
        // (scbl-nx) not there yet: the query's last result at once (WWHD_QUERY_STALE=0: wait as before). Blacklist
        // waits for its queries right after it sent them; on the Switch their results came too late, ~70 ms a frame
        // of nothing (Paladin, 2026-11-28). A light's corona or flare follows its occlusion a frame or so later.
        static const bool stale = !(getenv("WWHD_QUERY_STALE") && *getenv("WWHD_QUERY_STALE") == '0');
        // (scbl-nx) SCBL_QUERY_STALE_AFTER_US: the last result only after the query's own was waited for that long
        // (0, the default: at the first poll, as before). The first poll sends the recorded work to the GPU; answered
        // at once, the GPU had no time for it at all, and 55-59% of the polls in a lamp-lit room got the last result
        // (the B-39 tank's lamp black while the camera turned, 2026-11-30)
        static const auto staleAfter = std::chrono::microseconds([] {
            const char* e = getenv("SCBL_QUERY_STALE_AFTER_US");
            return e && *e ? atoi(e) : 0;
        }());
        const auto polledAt = std::chrono::steady_clock::now();
        if (q.polls == 0) q.firstMiss = polledAt;
        if (stale && q.hasLast && polledAt - q.firstMiss < staleAfter) {
            if (first_miss) *first_miss = q.polls == 0;
            ++q.polls;
            return false;  // not yet: the game polls again (GX2QueryGetOcclusionResult sleeps 100 us between)
        }
        if (stale && q.hasLast && !(flares_wait() && !t_lightQueries)) {
            if (first_miss) *first_miss = q.polls == 0;
            q.polls++;
            q.answered = true;
            g_stale++;
            samples = stale_answer(q.last, q.seen, q.lastVisible, q.before);
            return true;
        }
        // a query whose draws never come back (a renderer path without queries, a lost submission) must not stall a
        // game that waits for it: after many polls it counts as visible
        if (first_miss) *first_miss = q.polls == 0;
        // (scbl-nx) and after 20 ms (WWHD_QUERY_WAIT_MS; was only the 4000 polls, ~0.4 s): in Blacklist's Paladin
        // the deko3d renderer's results did not come while the game waited, 4 queries a frame took the frame to ~1 fps
        static const int waitMs = [] {
            const char* e = getenv("WWHD_QUERY_WAIT_MS");
            return e && *e ? atoi(e) : 20;
        }();
        const auto now = std::chrono::steady_clock::now();
        if (q.polls == 0) q.firstMiss = now;
        ++q.polls;
        if (q.polls < 4000 && (waitMs <= 0 || now - q.firstMiss < std::chrono::milliseconds(waitMs))) return false;
        static int logged = 0;  // (scbl-nx, diagnosis) why a query never came back
        if (logged++ < 12) {
            char d[512] = "";
            if (g_backend.describe) g_backend.describe(data, d, sizeof d);
            LOG("[gx2] occlusion query %08X timed out: generation %u, ended %d, pending %u, samples %llu; render thread's "
                "open query %08X/%u; ops: %llu begins, %llu ends (%llu of another query, %llu stale); renderer: %s", data,
                q.generation, int(q.ended), q.pending, (unsigned long long)q.samples, g_active.data, g_active.generation,
                (unsigned long long)g_ops[0].load(), (unsigned long long)g_ops[1].load(), (unsigned long long)g_ops[2].load(),
                (unsigned long long)g_ops[3].load(), d);
        }
        // (scbl-nx) answered as visible, but not done: its own result, when it comes, is the next one's last result
        q.answered = true;
        g_timedOut++;
        // (scbl-nx) a flare waited for too long: its last result (visible, 0x10000, made it glare)
        samples = (!t_lightQueries && q.hasLast) ? q.last : 0x10000;
        q.last = q.hasLast ? q.last : 0x10000;
        return true;
    }
    samples = q.samples;
    return true;
}

void render_op(uint32_t begin, uint32_t data, uint32_t generation) {
    if (begin) {
        g_ops[0]++;
        g_active = Token{data, generation};
        if (g_backend.begin) g_backend.begin(g_active);
        return;
    }
    // the end belongs to the begin the render thread saw last at this address (the game may already have begun the
    // next one on its thread)
    g_ops[1]++;
    if (g_active.data != data) { g_ops[2]++; return; }
    generation = g_active.generation;
    if (g_backend.end) g_backend.end(g_active);
    g_active = Token{};
    std::lock_guard<std::mutex> lk(g_mutex);
    auto it = g_queries.find(data);
    if (it == g_queries.end() || it->second.generation != generation) { g_ops[3]++; return; }
    it->second.ended = true;
    finish_if_done(it->second);
}

Token active() { return g_active; }

void add_pending(const Token& t) {
    std::lock_guard<std::mutex> lk(g_mutex);
    auto it = g_queries.find(t.data);
    if (it != g_queries.end() && it->second.generation == t.generation) it->second.pending++;
}

void add_result(const Token& t, uint64_t samples) {
    std::lock_guard<std::mutex> lk(g_mutex);
    auto it = g_queries.find(t.data);
    if (it == g_queries.end() || it->second.generation != t.generation || !it->second.pending) return;
    it->second.samples += samples;
    it->second.pending--;
    finish_if_done(it->second);
}

}  // namespace occlusion
