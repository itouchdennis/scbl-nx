// A diagnostic: SCBL_HEAP_CHECK=1 checks Gear's dlmalloc (Gear::MemAllocDl283) after every Alloc and Free. A small bin
// whose bit is set in the bin map must hold a chunk that points back to it.
// At the first operation that breaks this, the last operations (caller, thread, pointer, size) and the guest call
// chain are logged. Without the variable the hooks only call the game's functions.
#include <atomic>
#include <cstdlib>
#include <map>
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

// the Gear heaps seen so far (their allocator objects), for checking host writes against their free chunks
std::mutex g_heaps_m;
uint32_t g_heaps[16];
int g_nheaps = 0;
void remember_heap(uint32_t m) {
    std::lock_guard<std::mutex> lk(g_heaps_m);
    for (int i = 0; i < g_nheaps; i++)
        if (g_heaps[i] == m) return;
    if (g_nheaps < 16) g_heaps[g_nheaps++] = m;
}

void note(char kind, uint32_t self, uint32_t arg, uint32_t result, uint32_t lr) {
    remember_heap(self);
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

// whether the chunk is in one of the small bins (their chains walked as bad_bin does)
int bin_holding(uint32_t m, uint32_t chunk) {
    uint32_t map = ld32(m + kSmallMap);
    for (uint32_t i = 0; i < kSmallBins; i++) {
        if (!(map >> i & 1)) continue;
        uint32_t b = m + kBins + i * 8, p = ld32(b + 8);
        for (int k = 0; k < 4096 && p != b && p >= 0x10000; k++) {
            if (p == chunk) return (int)i;
            p = ld32(p + 8);
        }
    }
    return -1;
}

void check(Cpu* c, uint32_t m, const char* after, uint32_t chunk = 0) {
    uint32_t what = 0;
    int i = bad_bin(m, what);
    if (i < 0 && chunk) {
        i = bin_holding(m, chunk);
        if (i >= 0) {
            what = chunk;
            LOG("[heap] %s: chunk %08X is in small bin %d", after, chunk, i);
        }
    }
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

// a host write over the inside of a free chunk of a small bin (past its fd/bk, which a free chunk keeps): the game
// gave memory it had freed; logged with the guest call chain, once per caller
void check_free_overlap(const char* what, uint32_t dst, uint32_t n, uint32_t lr) {
    int nh;
    uint32_t heaps[16];
    {
        std::lock_guard<std::mutex> lk(g_heaps_m);
        nh = g_nheaps;
        std::copy(g_heaps, g_heaps + nh, heaps);
    }
    for (int h = 0; h < nh; h++) {
        uint32_t m = heaps[h], map = ld32(m + kSmallMap);
        for (uint32_t i = 0; i < kSmallBins; i++) {
            if (!(map >> i & 1)) continue;
            uint32_t b = m + kBins + i * 8, p = ld32(b + 8);
            for (int k = 0; k < 256 && p != b && p >= 0x10000 && !(p & 7); k++) {
                uint32_t size = ld32(p + 4) & ~7u;
                if (dst < p + size && dst + n > p + 8) {
                    static std::mutex said_m;
                    static uint32_t said[64];
                    static int nsaid = 0;
                    std::lock_guard<std::mutex> lk(said_m);
                    for (int s2 = 0; s2 < nsaid; s2++)
                        if (said[s2] == lr) return;
                    if (nsaid < 64) said[nsaid++] = lr;
                    Cpu* c = threads::current();
                    LOG("[heap] %s %08X+%X lr %08X thread %08X over the free chunk %08X+%X (heap %08X small bin %u)", what, dst,
                        n, lr, threads::current_thread(), p, size, m, i);
                    if (c) {
                        char chain[256];
                        int len = snprintf(chain, sizeof chain, "[heap]   calls: %08X", c->lr);
                        for (uint32_t sp = c->r[1], k2 = 0; k2 < 12 && sp >= 0x10000; k2++) {
                            uint32_t prev = ld32(sp);
                            if (!prev || prev <= sp) break;
                            len += snprintf(chain + len, sizeof chain - len, " <- %08X", ld32(prev + 4));
                            sp = prev;
                        }
                        LOG("%s", chain);
                    }
                    return;
                }
                p = ld32(p + 8);
            }
        }
    }
}

void scbl_note_host_write(const char* what, uint32_t dst, uint32_t n, uint32_t lr) {
    if (!on() || !n) return;
    check_free_overlap(what, dst, n, lr);
    uint32_t i = g_host_next.fetch_add(1) % kHostRing;
    g_host[i] = {what, dst, n, lr, threads::current_thread()};
}

// live blocks of the outermost calls (Alloc, AllocAligned, Realloc*): a Free of a pointer inside one of them, not at
// its start, is the game freeing memory it never got (dlmalloc then reads the block's data as a chunk header)
static std::mutex g_live_m;
static std::map<uint32_t, std::pair<uint32_t, uint32_t>> g_live;  // ptr -> (size, lr)
static thread_local int t_depth = 0;
static void live_add(uint32_t p, uint32_t size, uint32_t lr) {
    if (!p) return;
    std::lock_guard<std::mutex> lk(g_live_m);
    g_live[p] = {size, lr};
}
static void live_free(Cpu* c, uint32_t p, uint32_t lr) {
    if (!p) return;
    std::lock_guard<std::mutex> lk(g_live_m);
    auto it = g_live.find(p);
    if (it != g_live.end()) { g_live.erase(it); return; }
    auto in = g_live.upper_bound(p);
    if (in == g_live.begin()) return;
    --in;
    if (p >= in->first + in->second.first) return;  // unknown, but inside nothing we track
    static uint32_t said[64];
    static int nsaid = 0;
    for (int i = 0; i < nsaid; i++)
        if (said[i] == lr) return;
    if (nsaid < 64) said[nsaid++] = lr;
    LOG("[heap] Free(%08X) lr %08X thread %08X: inside the live block %08X+%X (allocated lr %08X)", p, lr,
        threads::current_thread(), in->first, in->second.first, in->second.second);
    char chain[256];
    int len = snprintf(chain, sizeof chain, "[heap]   calls: %08X", c->lr);
    for (uint32_t sp = c->r[1], k = 0; k < 14 && sp >= 0x10000; k++) {
        uint32_t prev = ld32(sp);
        if (!prev || prev <= sp) break;
        len += snprintf(chain + len, sizeof chain - len, " <- %08X", ld32(prev + 4));
        sp = prev;
    }
    LOG("%s", chain);
}

// SCBL_HEAP_SERIAL=1: a test, one host lock around every Gear dlmalloc Alloc and Free (over Gear's own)
static std::recursive_mutex g_serial;
static bool serial() {
    static const bool v = getenv("SCBL_HEAP_SERIAL") && *getenv("SCBL_HEAP_SERIAL") == '1';
    return v;
}
struct SerialScope {
    bool on = serial();
    SerialScope() {
        if (!on || g_serial.try_lock()) return;
        BlockingScope b;  // waiting gives the emulated core up: its holder may need it to finish
        g_serial.lock();
    }
    ~SerialScope() { if (on) g_serial.unlock(); }
};

// SCBL_NO_PAGE_RELEASE=1: a test, every Gear dlmalloc keeps its free pages (SetPageReleaseEnabled(false): +0x28 = -1)
static void no_page_release(uint32_t self) {
    static const bool v = getenv("SCBL_NO_PAGE_RELEASE") && *getenv("SCBL_NO_PAGE_RELEASE") == '1';
    if (v) st32(self + 0x28, 0xFFFFFFFFu);
}

extern "C" void hook_0206D46C(Cpu* c) {
    SerialScope serial_scope;
    no_page_release(c->r[3]);
    if (!on()) { f_0206D46C_orig(c); return; }
    uint32_t self = c->r[3], size = c->r[4], lr = c->lr;
    f_0206D46C_orig(c);
    if (!t_depth) live_add(c->r[3], size, lr);
    note('A', self, size, c->r[3], lr);
    check(c, self, "Alloc", c->r[3] ? c->r[3] - 8 : 0);
}

extern "C" void hook_0206DCB4(Cpu* c) {
    SerialScope serial_scope;
    no_page_release(c->r[3]);
    if (!on()) { f_0206DCB4_orig(c); return; }
    uint32_t self = c->r[3], ptr = c->r[4], lr = c->lr;
    note('F', self, ptr, 0, lr);
    if (!t_depth) live_free(c, ptr, lr);
    if (ptr) check(c, self, "Free (before)", ptr - 8);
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

// AllocAligned(this, size, align), Realloc(this, ptr, size), ReallocAligned(this, ptr, size, align): logged as
// operations; after them the result must be no chunk of a bin (internal_memalign gives back the parts it cuts off
// by itself, not through Free).
extern "C" void f_0206E180_orig(Cpu* c);
extern "C" void f_0206E530_orig(Cpu* c);
extern "C" void f_0206E740_orig(Cpu* c);

extern "C" void hook_0206E180(Cpu* c) {
    SerialScope serial_scope;
    if (!on()) { f_0206E180_orig(c); return; }
    uint32_t self = c->r[3], size = c->r[4], align = c->r[5], lr = c->lr;
    t_depth++;
    f_0206E180_orig(c);
    t_depth--;
    if (!t_depth) live_add(c->r[3], size, lr);
    note('L', self, size | (align << 24), c->r[3], lr);
    check(c, self, "AllocAligned", c->r[3] ? c->r[3] - 8 : 0);
}
extern "C" void hook_0206E530(Cpu* c) {
    SerialScope serial_scope;
    if (!on()) { f_0206E530_orig(c); return; }
    uint32_t self = c->r[3], ptr = c->r[4], lr = c->lr;
    note('r', self, ptr, 0, lr);
    uint32_t want = c->r[5];
    t_depth++;
    f_0206E530_orig(c);
    t_depth--;
    if (!t_depth && c->r[3]) { live_free(c, ptr, lr); live_add(c->r[3], want, lr); }
    note('R', self, ptr, c->r[3], lr);
    check(c, self, "Realloc", c->r[3] ? c->r[3] - 8 : 0);
}
extern "C" void hook_0206E740(Cpu* c) {
    SerialScope serial_scope;
    if (!on()) { f_0206E740_orig(c); return; }
    uint32_t self = c->r[3], ptr = c->r[4], lr = c->lr;
    note('q', self, ptr, 0, lr);
    uint32_t want = c->r[5];
    t_depth++;
    f_0206E740_orig(c);
    t_depth--;
    if (!t_depth && c->r[3]) { live_free(c, ptr, lr); live_add(c->r[3], want, lr); }
    note('Q', self, ptr, c->r[3], lr);
    check(c, self, "ReallocAligned", c->r[3] ? c->r[3] - 8 : 0);
}
