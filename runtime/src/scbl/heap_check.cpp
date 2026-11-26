// A diagnostic: SCBL_HEAP_CHECK=1 checks Gear's dlmalloc (Gear::MemAllocDl283) after every Alloc and Free. A small bin
// whose bit is set in the bin map must hold a chunk that points back to it.
// At the first operation that breaks this, the last operations (caller, thread, pointer, size) and the guest call
// chain are logged. Without the variable the hooks only call the game's functions.
#include <atomic>
#include <cstdlib>
#include <mutex>

#include "runtime.h"

extern "C" void f_0206D46C_orig(Cpu* c);  // Gear::MemAllocDl283::Alloc(this, size)
extern "C" void f_0206DCB4_orig(Cpu* c);  // Gear::MemAllocDl283::Free(this, ptr)

namespace {

// Gear's malloc_state (the allocator object): +0x30 small bin map, +0x40 least address, +0x54 the small bins
constexpr uint32_t kSmallMap = 0x30, kLeast = 0x40, kBins = 0x54, kSmallBins = 32;

bool on() {
    static const bool v = getenv("SCBL_HEAP_CHECK") && *getenv("SCBL_HEAP_CHECK") == '1';
    return v;
}

struct Op { char kind; uint32_t self, arg, result, lr, thread; };
// host code that writes guest memory in bulk (file reads, the block copies): their ranges, to name an overwrite
struct HostWrite { const char* what; uint32_t dst, n, lr, thread; };
constexpr int kHostRing = 4096;
HostWrite g_host[kHostRing];
std::atomic<uint32_t> g_host_next{0};
constexpr int kRing = 64;
Op g_ring[kRing];
std::atomic<uint32_t> g_next{0};
std::mutex g_log;

void note(char kind, uint32_t self, uint32_t arg, uint32_t result, uint32_t lr) {
    uint32_t i = g_next.fetch_add(1) % kRing;
    g_ring[i] = {kind, self, arg, result, lr, threads::current_thread()};
}

// the first bad bin, or -1; `what` the chunk whose links are wrong. Each bin's chain is walked (up to 4096 chunks):
// every chunk is an aligned heap address whose fd's bk is itself.
int bad_bin(uint32_t m, uint32_t& what) {
    uint32_t map = ld32(m + kSmallMap), least = ld32(m + kLeast);
    auto fine = [&](uint32_t p) { return !(p & 7) && p >= least && p < 0x50000000u; };
    for (uint32_t i = 0; i < kSmallBins; i++) {
        if (!(map >> i & 1)) continue;  // (an emptied bin keeps its old fd: dlmalloc only clears the bit)
        uint32_t b = m + kBins + i * 8, p = ld32(b + 8);
        if (p == b || !fine(p) || ld32(p + 12) != b) { what = p; return (int)i; }
        for (int k = 0; k < 4096 && p != b; k++) {
            uint32_t f = ld32(p + 8);
            if (f != b && !fine(f)) { what = p; return (int)i; }
            if (ld32(f + 12) != p) { what = p; return (int)i; }
            p = f;
        }
    }
    return -1;
}

void check(Cpu* c, uint32_t m, const char* after) {
    uint32_t what = 0;
    int i = bad_bin(m, what);
    if (i < 0) return;
    std::lock_guard<std::mutex> lk(g_log);
    LOG("[heap] after %s: Gear heap %08X small bin %d: chunk %08X (head %08X fd %08X bk %08X; bin map %08X, least %08X)",
        after, m, i, what, what >= 0x10000 ? ld32(what + 4) : 0, what >= 0x10000 ? ld32(what + 8) : 0,
        what >= 0x10000 ? ld32(what + 12) : 0, ld32(m + kSmallMap), ld32(m + kLeast));
    // the chunk's memory, for what overwrote it
    for (uint32_t chunk : {what, what >= 0x10000 ? ld32(what + 8) : 0u})
        if (chunk >= 0x10000 && chunk < 0x50000000u)
            for (uint32_t a = chunk - 0x20; a < chunk + 0x30; a += 16)
                LOG("[heap]   %08X: %08X %08X %08X %08X", a, ld32(a), ld32(a + 4), ld32(a + 8), ld32(a + 12));
    uint32_t n = g_next.load();
    for (uint32_t k = n > kRing ? n - kRing : 0; k < n; k++) {
        const Op& o = g_ring[k % kRing];
        LOG("[heap]   %c heap %08X %s %08X -> %08X  lr %08X thread %08X", o.kind, o.self, o.kind == 'A' ? "size" : "ptr ",
            o.arg, o.result, o.lr, o.thread);
    }
    for (uint32_t chunk : {what, what >= 0x10000 ? ld32(what + 8) : 0u}) {
        uint32_t hn = g_host_next.load();
        for (uint32_t k = hn > kHostRing ? hn - kHostRing : 0; k < hn; k++) {
            const HostWrite& h = g_host[k % kHostRing];
            if (h.what && chunk < h.dst + h.n && chunk + 0x10 > h.dst)
                LOG("[heap]   host write #%u over %08X: %s %08X+%X lr %08X thread %08X", k, chunk, h.what, h.dst, h.n, h.lr,
                    h.thread);
        }
    }
    char chain[256];
    int len = snprintf(chain, sizeof chain, "[heap] calls: %08X", c->lr);
    for (uint32_t sp = c->r[1], k = 0; k < 12 && sp >= 0x10000; k++) {
        uint32_t prev = ld32(sp);
        if (!prev || prev <= sp) break;
        len += snprintf(chain + len, sizeof chain - len, " <- %08X", ld32(prev + 4));
        sp = prev;
    }
    LOG("%s", chain);
    log_flush();
    fatal("Gear heap check failed");
}

}  // namespace

void scbl_note_host_write(const char* what, uint32_t dst, uint32_t n, uint32_t lr) {
    if (!on() || !n) return;
    uint32_t i = g_host_next.fetch_add(1) % kHostRing;
    g_host[i] = {what, dst, n, lr, threads::current_thread()};
}

// SCBL_NO_PAGE_RELEASE=1: a test, every Gear dlmalloc keeps its free pages (SetPageReleaseEnabled(false): +0x28 = -1)
static void no_page_release(uint32_t self) {
    static const bool v = getenv("SCBL_NO_PAGE_RELEASE") && *getenv("SCBL_NO_PAGE_RELEASE") == '1';
    if (v) st32(self + 0x28, 0xFFFFFFFFu);
}

extern "C" void hook_0206D46C(Cpu* c) {
    no_page_release(c->r[3]);
    if (!on()) { f_0206D46C_orig(c); return; }
    uint32_t self = c->r[3], size = c->r[4], lr = c->lr;
    f_0206D46C_orig(c);
    note('A', self, size, c->r[3], lr);
    check(c, self, "Alloc");
}

extern "C" void hook_0206DCB4(Cpu* c) {
    no_page_release(c->r[3]);
    if (!on()) { f_0206DCB4_orig(c); return; }
    uint32_t self = c->r[3], ptr = c->r[4], lr = c->lr;
    note('F', self, ptr, 0, lr);
    f_0206DCB4_orig(c);
    check(c, self, "Free");
}

// Gear's page heap (Gear::MemHeap, static): AllocAlign(size, align) -> pages, Free(ptr, size). Every live range is
// kept here; a range given out over a live one, or a Free that is not one, is logged with both callers.
#include <map>
extern "C" void f_0208FF44_orig(Cpu* c);
extern "C" void f_02090728_orig(Cpu* c);
namespace {
struct Range { uint32_t size, lr, thread; };
std::mutex g_pages_m;
std::map<uint32_t, Range> g_pages;

void page_chain(Cpu* c, const char* what) {
    char chain[256];
    int len = snprintf(chain, sizeof chain, "[pages] %s calls: %08X", what, c->lr);
    for (uint32_t sp = c->r[1], k = 0; k < 12 && sp >= 0x10000; k++) {
        uint32_t prev = ld32(sp);
        if (!prev || prev <= sp) break;
        len += snprintf(chain + len, sizeof chain - len, " <- %08X", ld32(prev + 4));
        sp = prev;
    }
    LOG("%s", chain);
}
}  // namespace

extern "C" void hook_0208FF44(Cpu* c) {
    if (!on()) { f_0208FF44_orig(c); return; }
    uint32_t size = c->r[3], align = c->r[4], lr = c->lr;
    f_0208FF44_orig(c);
    uint32_t p = c->r[3];
    if (!p || !size) return;
    std::lock_guard<std::mutex> lk(g_pages_m);
    auto it = g_pages.upper_bound(p);
    if (it != g_pages.begin()) {
        auto prev = std::prev(it);
        if (prev->first + prev->second.size > p) {
            LOG("[pages] AllocAlign(%X, %X) -> %08X lr %08X over the live %08X+%X (lr %08X thread %08X)", size, align, p, lr,
                prev->first, prev->second.size, prev->second.lr, prev->second.thread);
            page_chain(c, "AllocAlign");
        }
    }
    if (it != g_pages.end() && it->first < p + size) {
        LOG("[pages] AllocAlign(%X, %X) -> %08X lr %08X over the live %08X+%X (lr %08X thread %08X)", size, align, p, lr,
            it->first, it->second.size, it->second.lr, it->second.thread);
        page_chain(c, "AllocAlign");
    }
    g_pages[p] = {size, lr, threads::current_thread()};
}

extern "C" void hook_02090728(Cpu* c) {
    if (!on()) { f_02090728_orig(c); return; }
    uint32_t p = c->r[3], size = c->r[4];
    {
        std::lock_guard<std::mutex> lk(g_pages_m);
        auto it = g_pages.find(p);
        if (it == g_pages.end()) {
            LOG("[pages] Free(%08X, %X) lr %08X: not a live range", p, size, c->lr);
            page_chain(c, "Free");
        } else {
            if (it->second.size != size)
                LOG("[pages] Free(%08X, %X) lr %08X: given out as %X (lr %08X)", p, size, c->lr, it->second.size, it->second.lr);
            g_pages.erase(it);
        }
    }
    f_02090728_orig(c);
}
