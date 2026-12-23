// (scbl-nx) The Wii U's locked cache, 16 KiB per core that the game fills and writes back by DMA. The game allocates each
// core's once, at the start, and every user asks HAL_CAFE::LOCKEDCACHE::GetLC / GetLCOTHER for its core's part: the
// particles, soft bodies and bone updates (GetLC), the animation models' copies, physics set-up and the audio (GetLCOTHER).
// Nothing locks it. A thread that is preempted between its load and its store, by another user on the same emulated core,
// then writes that user's data to its own destination, for example into an animation model. Threads that this port moves
// to other cores (SCBL_THREAD_CORES), equal priorities taking turns, and a thread on the extra lane (SCBL_LANE_THREADS)
// make that more likely than on the console. Here every thread gets buffers of its own; no user hands one to another thread.
// A precaution: on a PC the check below found no such store in 45 million (three levels, 2026-12-23, also with the Switch's
// placement of the threads); on the Switch it has not run yet.
// SCBL_PRIVATE_LC=0: one per core, as the game does. SCBL_LC_CHECK=1: logs every store of a buffer that another thread
// loaded last.
#include "locked_cache.h"

#include <atomic>
#include <cstdlib>

#include "runtime.h"

extern "C" void f_020AF464_orig(Cpu* c);
extern "C" void f_020AF4C4_orig(Cpu* c);

namespace lcache {
const bool g_check = getenv("SCBL_LC_CHECK") && *getenv("SCBL_LC_CHECK") == '1';
namespace {
constexpr uint32_t kSize = 0x10000;  // each buffer. (FastAnimModelMemCpy moves on through the buffer as it copies, without a
                                     // look at its end; the console's parts are 4 and 12 KiB)
constexpr uint32_t kCoreLc = 0x10AAC5A4;       // GetLC's buffer of core 0, 1, 2
constexpr uint32_t kCoreLcOther = 0x10AAC5B0;  // GetLCOTHER's
constexpr uint32_t kPages = 1u << 16;
std::atomic<uint32_t> g_loader[kPages];  // the thread that loaded a 512-byte page last, by a hash of its address
std::atomic<uint32_t> g_bad{0}, g_stores{0};

bool private_buffers() {
    static const bool on = !getenv("SCBL_PRIVATE_LC") || *getenv("SCBL_PRIVATE_LC") != '0';
    return on;
}
// the game reads the buffer's address from the word these functions return
thread_local uint32_t slots[2] = {0, 0};
uint32_t slot(int which) {
    uint32_t& s = slots[which];
    if (!s) {
        s = mem::runtime_alloc(kSize + 0x200, 0x200);
        st32(s + kSize, s);
        s += kSize;
    }
    return s;
}
}  // namespace

void note_load(uint32_t dst, uint32_t bytes) {
    g_loader[(dst >> 9) % kPages].store(threads::current_thread(), std::memory_order_relaxed);
    // how far into its part a user goes
    static std::atomic<uint32_t> most[2]{};
    const int core = threads::current_core();
    if (core < 0 || core > 2) return;
    for (int i = 0; i < 2; i++) {
        const uint32_t base = private_buffers() ? (slots[i] ? slots[i] - kSize : 0) : ld32((i ? kCoreLcOther : kCoreLc) + 4 * uint32_t(core));
        if (!base || dst < base || dst - base >= 0x10000) continue;
        if (i == 0 && !private_buffers() && dst >= ld32(kCoreLcOther + 4 * uint32_t(core))) continue;
        const uint32_t end = dst - base + bytes;
        if (end > most[i].load(std::memory_order_relaxed)) {
            most[i].store(end, std::memory_order_relaxed);
            LOG("[lc] %s: up to %u bytes of the buffer used (thread %08X, core %d)", i ? "GetLCOTHER" : "GetLC", end, threads::current_thread(), core);
        }
    }
}
void note_store(uint32_t src, uint32_t lr) {
    const uint32_t me = threads::current_thread(), by = g_loader[(src >> 9) % kPages].load(std::memory_order_relaxed);
    const uint32_t n = g_stores.fetch_add(1, std::memory_order_relaxed) + 1;
    if (by && by != me) {
        const uint32_t bad = g_bad.fetch_add(1, std::memory_order_relaxed) + 1;
        if (bad <= 20 || bad % 100 == 0)
            LOG("[lc] store %u of %u writes back another thread's data: buffer %08X loaded by %08X, stored by %08X (core %d, lr %08X)",
                bad, n, src, by, me, threads::current_core(), lr);
    } else if (n % 200000 == 0)
        LOG("[lc] %u stores, %u of another thread's data", n, g_bad.load(std::memory_order_relaxed));
}
}  // namespace lcache

extern "C" void hook_020AF464(Cpu* c) {
    if (lcache::private_buffers()) c->r[3] = lcache::slot(0);
    else f_020AF464_orig(c);
}
extern "C" void hook_020AF4C4(Cpu* c) {
    if (lcache::private_buffers()) c->r[3] = lcache::slot(1);
    else f_020AF4C4_orig(c);
}
