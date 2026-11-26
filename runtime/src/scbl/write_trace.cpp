// A diagnostic build only (CMake -DSCBL_WRITE_TRACE=ON): who writes a guest memory window. SCBL_WW=ADDR:SIZE (hex).
// Every store of generated and runtime code goes through wwhd_ww_store (ppc.h with WWHD_WRITE_WATCH): each write
// into the window is logged with its host return address (addr2line names the f_XXXXXXXX). Writes that bypass the
// store primitives (memcpy through mem::ptr: file reads, block moves) are found after each import by a shadow copy.
// The log holds guest memory bytes: never commit or share it.
#ifdef WWHD_WRITE_WATCH
#include <execinfo.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <vector>

#include "runtime.h"

extern "C" { uint8_t wwhd_ww_bm[1u << 21]; }

namespace {
std::mutex g_m;
uint32_t g_lo = 0, g_n = 0;
std::vector<uint8_t> g_shadow;
FILE* g_out = nullptr;

bool setup() {
    static bool done = false, on = false;
    if (done) return on;
    done = true;
    const char* e = getenv("SCBL_WW");
    if (!e || sscanf(e, "%x:%x", &g_lo, &g_n) != 2 || !g_n) return false;
    for (uint32_t a = g_lo & ~0xFFu; a < g_lo + g_n; a += 0x100) wwhd_ww_bm[a >> 11] |= uint8_t(1 << ((a >> 8) & 7));
    if (!getenv("SCBL_WW_VALUE")) g_shadow.assign(g_n, 0);
    g_out = fopen(getenv("SCBL_WW_LOG") ? getenv("SCBL_WW_LOG") : "write_trace.log", "w");
    on = true;
    return true;
}
bool in(uint32_t ea, unsigned n) { return ea < g_lo + g_n && ea + n > g_lo; }
void sync_shadow() { if (!g_shadow.empty()) memcpy(g_shadow.data(), mem::ptr(g_lo), g_n); }
}  // namespace

// SCBL_WW_VALUE=XXXXXXXX[,XXXXXXXX...]: watch every store of these 32 bit values in the window, no shadow
static std::vector<uint32_t>& value_list() {
    static std::vector<uint32_t> v = [] {
        std::vector<uint32_t> out;
        if (const char* e = getenv("SCBL_WW_VALUE"))
            for (char* p = (char*)e; *p;) {
                out.push_back((uint32_t)strtoul(p, &p, 16));
                if (*p == ',') p++;
                else break;
            }
        return out;
    }();
    return v;
}
static uint32_t value_watch() { return value_list().empty() ? 0 : 1; }
extern "C" [[gnu::noinline]] void wwhd_ww_store(uint32_t ea, const void* bytes, unsigned n) {
    void* ra = __builtin_return_address(0);
    if (uint32_t want = value_watch()) {
        memcpy(mem::ptr(ea), bytes, n);
        for (unsigned i = 0; i + 4 <= n; i += 4) {
            uint32_t w = (uint32_t)mem::ptr(ea)[i] << 24 | mem::ptr(ea)[i + 1] << 16 | mem::ptr(ea)[i + 2] << 8 | mem::ptr(ea)[i + 3];
            (void)want;
            bool hit = false;
            for (uint32_t x : value_list()) hit |= w == x;
            if (!hit) continue;
            std::lock_guard<std::mutex> lk(g_m);
            setup();
            void* frames[24];
            int k = backtrace(frames, 24);
            fprintf(g_out, "value %08X at %08X thread %08X chain", w, ea + i, threads::current_thread());
            for (int j = 1; j < k; j++) fprintf(g_out, " %p", frames[j]);
            fprintf(g_out, "\n");
            fflush(g_out);
        }
        return;
    }
    std::lock_guard<std::mutex> lk(g_m);
    memcpy(mem::ptr(ea), bytes, n);
    if (!setup() || !in(ea, n)) return;
    uint32_t v = 0;
    for (unsigned i = 0; i < n; i++) v = (v << 8) | mem::ptr(ea)[i];
    // SCBL_WW_ODD=1: only values that are no aligned MEM2 address (a heap's pointers), with the host call chain
    static const bool odd = getenv("SCBL_WW_ODD") && *getenv("SCBL_WW_ODD") == '1';
    if (odd) {
        auto ok_word = [](uint32_t w) { return w == 0 || ((w & 7) == 0 && w >= 0x10000000 && w < 0x50000000); };
        bool fine = true;
        for (unsigned i = 0; i + 4 <= n; i += 4) {
            uint32_t w = (uint32_t)mem::ptr(ea)[i] << 24 | mem::ptr(ea)[i + 1] << 16 | mem::ptr(ea)[i + 2] << 8 | mem::ptr(ea)[i + 3];
            fine = fine && ok_word(w);
        }
        if (n < 4) fine = true;
        if (fine) { sync_shadow(); return; }
        void* frames[24];
        int k = backtrace(frames, 24);
        fprintf(g_out, "odd %08X = %08X thread %08X chain", ea, v, threads::current_thread());
        for (int i = 1; i < k; i++) fprintf(g_out, " %p", frames[i]);
        fprintf(g_out, "\n");
        fflush(g_out);
        sync_shadow();
        return;
    }
    fprintf(g_out, "store %08X n%u = %0*X thread %08X ra %p", ea, n, n * 2, v, threads::current_thread(), ra);
    if (getenv("SCBL_WW_BT")) {  // the host call chain: addr2line names the guest functions
        void* frames[16];
        int k = backtrace(frames, 16);
        fprintf(g_out, " chain");
        for (int j = 1; j < k; j++) fprintf(g_out, " %p", frames[j]);
    }
    fprintf(g_out, "\n");
    fflush(g_out);
    sync_shadow();
}
extern "C" [[gnu::noinline]] void wwhd_ww_note(uint32_t ea, unsigned n) {
    void* ra = __builtin_return_address(0);
    std::lock_guard<std::mutex> lk(g_m);
    if (!setup() || !in(ea, n)) return;
    fprintf(g_out, "note %08X n%u thread %08X ra %p\n", ea, n, threads::current_thread(), ra);
    sync_shadow();
}
void wwhd_ww_block(const char* name, uint32_t lr, uint32_t dst, uint32_t n, const std::function<void()>& op) {
    op();
    std::lock_guard<std::mutex> lk(g_m);
    if (!setup() || !in(dst, n)) return;
    fprintf(g_out, "block %s dst %08X n %X lr %08X\n", name, dst, n, lr);
    fflush(g_out);
    sync_shadow();
}
void wwhd_ww_after_import(const char* name, uint32_t lr, uint32_t, uint32_t a0, uint32_t a1) {
    std::lock_guard<std::mutex> lk(g_m);
    if (!setup() || g_shadow.empty()) return;
    if (memcmp(g_shadow.data(), mem::ptr(g_lo), g_n)) {
        for (uint32_t i = 0; i < g_n; i++)
            if (g_shadow[i] != mem::ptr(g_lo)[i]) {
                fprintf(g_out, "raw write at %08X by import %s lr %08X a0 %08X a1 %08X\n", g_lo + i, name, lr, a0, a1);
                break;
            }
        fflush(g_out);
        sync_shadow();
    }
}
#endif
#ifdef WWHD_WRITE_WATCH
void wwhd_ww_enter(uint32_t) {}  // (the shadow is compared after imports instead)
#endif
