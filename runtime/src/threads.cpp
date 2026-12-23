#include "game_clock.h"
#include "mods/fast_forward.h"
#include "mods/story_native_stage_owner.h"
// Guest threads run on host pthreads. OS synchronization objects live in guest
// memory (the game allocates them) and are backed by host objects keyed by
// their guest address.
#if !defined(_WIN32) && !defined(__SWITCH__)
#include <dlfcn.h>
#endif
#ifdef __APPLE__
#include <mach/mach.h>
#endif
#include "platform/host.h"
#include "platform/sleep.h"
#ifdef __SWITCH__
#include "platform/cores_switch.h"  // (this fork) guest threads on core 3 (docs/guest-core3-plan.md)
#endif
#ifdef __APPLE__
#include <pthread/qos.h>
#endif


#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include "runtime.h"
#include "native_quiescence.h"
#include "native_quiescence_audit.h"
#include "savestate.h"
#include "state_metadata_validation.h"
#include "scheduler_tick.h"
#include "rendezvous.h"
#include "render_prof.h"
#include "hle/os_time.h"
#include "fixed_seed.h"
#include "platform/perf_hint.h"
#include "platform/thread_sampler.h"

static void wake_timed_events();

// ---------------------------------------------------------------- time
namespace timebase {
static const auto g_boot = std::chrono::steady_clock::now();
uint64_t now() {
    auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - g_boot).count();
    return (uint64_t)((unsigned __int128)ns * kTicksPerSec / 1000000000ull);
}
static std::atomic<int64_t> g_guest_offset{0};
uint64_t simulation_now() {
    if (!game_clock::shifted()) return now();
    const auto s = game_clock::sample();
    const auto boot = std::chrono::duration_cast<std::chrono::nanoseconds>(g_boot.time_since_epoch()).count();
    return uint64_t((unsigned __int128)(s.guest - boot) * kTicksPerSec / 1000000000ull);
}
uint64_t guest_now() { return simulation_now() + (uint64_t)g_guest_offset.load(std::memory_order_relaxed); }
uint64_t to_guest(uint64_t host_ticks) { return host_ticks + (uint64_t)g_guest_offset.load(std::memory_order_relaxed); }
uint64_t to_host(uint64_t guest_ticks) { return guest_ticks - (uint64_t)g_guest_offset.load(std::memory_order_relaxed); }
void set_guest_now(uint64_t guest_ticks) { g_guest_offset = (int64_t)(guest_ticks - simulation_now()); }
}  // namespace timebase

extern "C" uint64_t ppc_timebase(void) { return timebase::guest_now(); }

static std::chrono::nanoseconds ticks_to_ns(uint64_t t) {
    return std::chrono::nanoseconds((int64_t)((unsigned __int128)t * 1000000000ull / timebase::kTicksPerSec));
}

// ---------------------------------------------------------------- OSThread
// Offsets into the guest OSThread structure (see Cemu coreinit_Thread.h)
namespace osthread {
constexpr uint32_t kSize = 0x6A0;
constexpr uint32_t kState = 0x324;
constexpr uint32_t kAttr = 0x325;
constexpr uint32_t kId = 0x326;
constexpr uint32_t kSuspend = 0x328;
constexpr uint32_t kEffPrio = 0x32C;
constexpr uint32_t kBasePrio = 0x330;
constexpr uint32_t kExitValue = 0x334;
constexpr uint32_t kStackBase = 0x394;
constexpr uint32_t kStackEnd = 0x398;
constexpr uint32_t kEntry = 0x39C;
constexpr uint32_t kSpecific = 0x57C;
constexpr uint32_t kName = 0x5C0;
constexpr uint32_t kAffinity = 0x304;
enum State : uint8_t { NONE = 0, READY = 1, RUNNING = 2, WAITING = 4, MORIBUND = 8 };
}  // namespace osthread

struct HostThread {
    uint32_t guest = 0;  // OSThread*
    Cpu cpu{};
    // Captured once at create_thread, separate from mutable guest OSThread
    // fields. threads_ss_load leaves these invalid for recreated threads.
    uint32_t stack_bottom = 0, stack_top = 0;
    bool stack_bounds_valid = false;
    std::mutex m;
    std::condition_variable cv;
    // waiting for its emulated core (core_acquire, with the core's mutex): a release wakes only the
    // thread that runs next, not every waiter (they all sat on the main thread's host core, each
    // waking for nothing at every release)
    std::condition_variable sched_cv;
    int suspend = 1;
    std::atomic<bool> initialized{false};
    std::atomic<bool> started{false};
    std::atomic<bool> exited{false};
    uint32_t exit_value = 0;
    uint32_t entry = 0, argc = 0, argv = 0;
    uint32_t core = 1;  // emulated core this thread is bound to (for OSGetCoreId)
    int lane = -1;  // (scbl-nx) SCBL_LANE_THREADS: scheduled on this extra lane (kLane + n) instead of `core`
    uint32_t lane_mask = 0;  // (scbl-nx) the host cores it may use there (Switch; bits, 0: cores_switch.h chooses)
    int moved_core = -1;  // (scbl-nx) SCBL_THREAD_CORES: the core this thread keeps whatever affinity the game sets
    int forced_prio = -1000;  // (scbl-nx) SCBL_THREAD_PRIO: the priority this thread keeps whatever the game sets
#ifdef _WIN32
    HANDLE pt = nullptr;
#else
    pthread_t pt{};
#endif
    // scheduling
    int prio = 16;            // lower runs first; service threads (alarms, audio) use -1
    bool holds_core = false;
    uint32_t held_core = 0;   // core actually held (affinity may change while holding)
    int irq_off = 0;          // OSDisableInterrupts: no preemption
    std::chrono::steady_clock::time_point ready_since;  // when it started waiting for its core
    bool service = false;
    // statistics
    std::chrono::steady_clock::time_point acquired;
    std::atomic<uint64_t> held_ns{0}, wait_ns{0};
    bool is_main = false;      // the game's main thread (run_main; main_profile.h)
#ifdef __APPLE__
    mach_port_t mach = 0;     // for CPU time statistics
    uint64_t last_cpu_us = 0;
#endif
#ifdef __SWITCH__
    Handle nx = INVALID_HANDLE;  // for CPU time statistics (svcGetInfo ThreadTickCount)
    uint64_t last_cpu_ticks = 0;
#endif
    // save states: whether the thread is parked at a point where its whole state is its Cpu plus
    // guest memory plus the HLE objects (see park_wait)
    std::atomic<int> wst{0};   // kRunning, kParked or kRequester
    uint8_t wait_kind = 0;     // WaitKind of the park
    uint32_t wait_obj = 0;     // guest address of the object waited on
    bool woken = false;        // wakeup token of OSWaitEvent / OSSleepThread (guarded by the object's mutex)
    // loading a save state: park at this function entry (thread saved there, see try_entry_park)
    bool has_target = false;
    uint32_t tgt_fn = 0, tgt_r1 = 0, tgt_lr = 0;
};
enum WaitState { kRunning = 0, kParked = 1, kRequester = 2 };
enum WaitKind : uint8_t { W_NONE, W_MUTEX, W_EVENT, W_MSG_SEND, W_MSG_RECV, W_SLEEPQ, W_JOIN, W_RDV, W_SLEEP, W_SERVICE, W_ENTRY };

// core from an affinity mask (bit0 = core 0, bit1 = core 1, bit2 = core 2); fallback if none set
static uint32_t core_from_affinity(uint32_t mask, uint32_t fallback) {
    // (scbl-nx) a test: SCBL_ONE_CORE=1 puts every guest thread on core 1, so no two of them run at once
    static const bool one_core = getenv("SCBL_ONE_CORE") && *getenv("SCBL_ONE_CORE") == '1';
    if (one_core) return 1;
    mask &= 7;
    if (!mask || mask == 7) return fallback;
    return (uint32_t)__builtin_ctz(mask);
}

void mem_get_base_heaps(uint32_t slots);  // coreinit_mem.cpp
void mem_set_base_heaps(uint32_t slots);

bool g_trace_msg = getenv("WWHD_TRACE_MSG") != nullptr;
static std::mutex g_threads_mutex;
#ifndef _WIN32
static std::mutex g_reap_mutex;              // (scbl-nx) exited host threads to join (reap_exited_threads)
static std::vector<pthread_t> g_reap;
#endif
static std::unordered_map<uint32_t, HostThread*> g_threads;  // by guest OSThread*
static thread_local HostThread* t_self = nullptr;
static std::atomic<uint32_t> g_lanes_on{~0u};  // (scbl-nx) bit n: lane n; scbl/ab_test.cpp switches them while the game runs
static thread_local Cpu* t_cpu = nullptr;
static uint32_t g_sda_base, g_sda2_base;
static uint16_t g_next_id = 1;

namespace threads {
Cpu* current() { return t_cpu; }
uint32_t current_thread() { return t_self ? t_self->guest : 0; }
int current_core() { return t_self ? int(t_self->core) : -1; }
bool on_lane() { return t_self && t_self->lane >= 0; }
void set_lanes(uint32_t on, bool wide) {
    g_lanes_on.store(on, std::memory_order_relaxed);
#ifdef __SWITCH__
    cores::lane_wide().store(wide, std::memory_order_relaxed);
#else
    (void)wide;
#endif
}
bool current_stack_bounds(const Cpu* c, uint32_t& bottom, uint32_t& top) {
    bottom=top=0;
    HostThread* const t=t_self;
    if(!c||!t||t_cpu!=c||c!=&t->cpu||c->thread!=t||!t->guest||
       !t->stack_bounds_valid)return false;
    const uint32_t sp=c->r[1];
    // Native callers can reserve frames such as 0x18; stack ownership is a
    // read-only query. Invocation adapters enforce their own alignment.
    if((sp&7)||uint64_t(sp)<uint64_t(t->stack_bottom)+0x40||
       sp>t->stack_top)return false;
    bottom=t->stack_bottom;top=t->stack_top;
    return true;
}
}  // namespace threads
namespace gx2 { void publish_staged(); }

// ---------------------------------------------------------------- per-core scheduling
// Each emulated core runs one guest thread at a time; a ready thread with a higher priority than
// the running one sets its Cpu's preempt flag, and the running thread yields at its next function entry.
// WWHD_NO_SCHED=1 lets all threads run freely (the old behaviour).
static const bool g_sched_on = getenv("WWHD_NO_SCHED") == nullptr;

struct CoreSched {
    std::mutex m;
    std::condition_variable cv;
    HostThread* owner = nullptr;
    std::deque<HostThread*> ready;  // FIFO among equal priorities
};
// (scbl-nx) extra lanes beside the three emulated cores, one per thread named in SCBL_LANE_THREADS: such a thread runs at
// the same time as its core's other threads, while the game still sees its own core number (OSGetCoreId, rendezvous).
// See lane_of().
static constexpr uint32_t kLane = 3, kLanes = 3, kScheds = kLane + kLanes;
static CoreSched g_sched[kScheds];
static inline uint32_t sched_index(const HostThread* t) {
    return t->lane >= 0 && (g_lanes_on.load(std::memory_order_relaxed) >> (uint32_t(t->lane) - kLane) & 1) ? uint32_t(t->lane) : t->core;
}
// (scbl-nx) a core's mutex is held only for a few lines; when another thread holds it, the Switch's mutex goes to the
// kernel at once (svcArbitrateLock) and the caller sleeps until it is woken: ~4% of the main thread's time in a fight
// went there in core_acquire (2026-11-30). A short spin on try_lock first takes it as soon as the holder lets go.
static inline void lock_spin(std::mutex& m) {
    for (int i = 0; i < 128; i++) {
        if (m.try_lock()) return;
#if defined(__aarch64__)
        __asm__ __volatile__("yield");
#elif defined(__x86_64__)
        __builtin_ia32_pause();
#endif
    }
    m.lock();
}
struct SpinGuard {
    std::mutex& m;
    explicit SpinGuard(std::mutex& mu) : m(mu) { lock_spin(m); }
    ~SpinGuard() { m.unlock(); }
};
static threads::SchedulerTick g_tick;

static HostThread* best_ready(CoreSched& k) {  // k.m held
    HostThread* b = nullptr;
    for (HostThread* t : k.ready)  // priority, then FIFO
        if (!b || t->prio < b->prio) b = t;
    return b;
}

static void sched_tick_thread();
static void flush_deferred_wakes();
static void mem_watch_thread();

static void core_acquire(HostThread* t) {
    if (!g_sched_on || t->holds_core) return;
    mainprof::Mark main_mark(&t->cpu, "core wait");
    // (scbl-nx) a relaxed flag in front of call_once (pthread_once on the Switch) at every core change
    static std::atomic<bool> tick_started{false};
    if (__builtin_expect(!tick_started.load(std::memory_order_acquire), 0)) {
        static std::once_flag tick;
        std::call_once(tick, [] {
            std::thread(sched_tick_thread).detach();
            if (getenv("WWHD_WATCH_MEM")) std::thread(mem_watch_thread).detach();
        });
        tick_started.store(true, std::memory_order_release);
    }
    const uint32_t core = sched_index(t);
    CoreSched& k = g_sched[core];
    lock_spin(k.m);
    std::unique_lock<std::mutex> lk(k.m, std::adopt_lock);
    k.ready.push_back(t);
    const bool queued = k.owner || best_ready(k) != t;
    if (queued) g_tick.ready_delta(1);
    if (k.owner && t->prio < k.owner->prio) k.owner->cpu.preempt = 1;
    auto start = std::chrono::steady_clock::now();
    t->acquired = start;
    t->ready_since = start;
    bool warned = false;
    if (queued) threads::evtrace_note('Q', k.owner ? k.owner->guest : 0, core);  // (scbl-nx) waits for the core; who holds it
    while (k.owner || best_ready(k) != t) {
        t->sched_cv.wait_for(lk, std::chrono::seconds(2));
        if (!warned && std::chrono::steady_clock::now() - start > std::chrono::seconds(10)) {
            warned = true;
            std::string a = mem::read_cstr(ld32(t->guest + osthread::kName));
            std::string b = k.owner ? mem::read_cstr(ld32(k.owner->guest + osthread::kName)) : "-";
            LOG("[sched] \"%s\" (prio %d) waiting >10s for core %u held by \"%s\" (prio %d, pc %08X)", a.c_str(), t->prio, core,
                b.c_str(), k.owner ? k.owner->prio : 0, k.owner ? k.owner->cpu.lr : 0);
        }
    }
    for (auto it = k.ready.begin(); it != k.ready.end(); ++it)
        if (*it == t) { k.ready.erase(it); if (queued) g_tick.ready_delta(-1); break; }
    k.owner = t;
    t->holds_core = true;
    t->held_core = core;
    if (queued) threads::evtrace_note('q', 0, core);
    auto now = std::chrono::steady_clock::now();
    t->wait_ns += (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(now - start).count();
    t->acquired = now;
    t->cpu.core = t->core;  // (what the game sees, also on the extra lane)
    HostThread* next = best_ready(k);
    t->cpu.preempt = next && next->prio < t->prio;
#ifdef __SWITCH__
    if (host::core_layout_on()) cores::place_guest_thread(core, t->lane_mask, t->prio < 15);  // (this fork) docs/guest-core3-plan.md
#endif
}

static void core_release(HostThread* t) {
    // GX2 commands this thread staged go to the render thread before another thread of the core can
    // run and issue its own (gx2_core.cpp enqueue)
    if (t == t_self) gx2::publish_staged();
    if (!g_sched_on || !t->holds_core) return;
    CoreSched& k = g_sched[t->held_core];
    HostThread* next;
    {
        SpinGuard lk(k.m);
        if (k.owner == t) k.owner = nullptr;
        t->holds_core = false;
        const uint64_t held = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t->acquired).count();
        t->held_ns += held;
        if (mainprof::on(&t->cpu)) mainprof::note_release(held);
        t->cpu.preempt = 0;
        next = best_ready(k);
    }
    // the waiter that takes the core next (it checks again under the core's mutex before sleeping, so
    // a wake between its check and its wait is not lost)
    if (next) next->sched_cv.notify_one();
}

// Like Cafe OS (and Cemu): strict priority, and equal-priority threads round-robin every time slice
// (games busy-wait on other threads of the same core and priority). Lower priorities never preempt.
static constexpr auto kSlice = std::chrono::microseconds(500);

static bool should_yield(CoreSched& k, HostThread* t) {  // k.m held
    HostThread* next = best_ready(k);
    if (!next) return false;
    if (next->prio < t->prio) return true;
    return next->prio == t->prio && std::chrono::steady_clock::now() - t->acquired >= kSlice;
}

// save states: threads that do not reach an HLE wait (pollers) park at a guest function entry.
// 0 off, 1 any thread may (saving), 2 only threads at their saved place (loading)
static std::atomic<int> g_entry_parks{0};
static void try_entry_park(HostThread* t, Cpu* c);
namespace threads { static std::string thread_name(HostThread* t); }

extern "C" void ppc_preempt(Cpu* c) {
    HostThread* t = (HostThread*)c->thread;
    if (__builtin_expect(g_entry_parks.load(std::memory_order_relaxed) != 0, 0) && t) try_entry_park(t, c);
    if (!t || !t->holds_core || t->irq_off) return;
    {
        CoreSched& k = g_sched[t->held_core];
        SpinGuard lk(k.m);
        t->cpu.preempt = 0;
        c->preempt = 0;
        if (!should_yield(k, t)) return;
    }
    core_release(t);
    core_acquire(t);
}

#if defined(__SWITCH__) || defined(PPC_SWITCH_FORM)
// (this fork) The slow path of PPC_ENTER_FN (ppc.h): yield as ppc_preempt does, then run the function from the top
// (the function entered here has done nothing yet: the check is its first statement). Called as a tail call, so
// the function itself needs no stack frame for this.
extern "C" void ppc_preempt_again(Cpu* c, PpcFunc self) {
    ppc_preempt(c);
    if (__builtin_expect(c->preempt, 0)) {
        // ppc_preempt kept the request (interrupts disabled, or no core held): the function would stop here again
        // and again. Before, it went on, and every call inside it asked again and returned at once; so it runs with
        // the flag lowered and the request goes back up behind it (a request made meanwhile is not lost).
        const uint8_t kept = __atomic_exchange_n(&c->preempt, 0, __ATOMIC_RELAXED);
        self(c);
        __atomic_fetch_or(&c->preempt, kept, __ATOMIC_RELAXED);
        return;
    }
    self(c);
}
#endif

// scheduler tick: requests time-slice / starvation preemption on cores that need it
namespace threads { void report_sched(); }

// debug: WWHD_WATCH_MEM=addr|*ptr+off[,...] polls guest words and logs every change together with
// where each guest thread is (lr), to find who writes a flag
static void mem_watch_thread() {
    host::set_thread_name("mem watch");
    struct W { bool deref; uint32_t a, off; uint32_t last; bool init = false; };
    std::vector<W> ws;
    const char* e = getenv("WWHD_WATCH_MEM");
    while (e && *e) {
        W w{};
        if (*e == '*') { w.deref = true; e++; }
        char* p;
        w.a = (uint32_t)strtoul(e, &p, 16);
        if (*p == '+') w.off = (uint32_t)strtoul(p + 1, &p, 16);
        ws.push_back(w);
        e = *p == ',' ? p + 1 : p;
        if (*p != ',') break;
    }
    for (;;) {
        std::this_thread::sleep_for(std::chrono::microseconds(100));
        for (auto& w : ws) {
            uint32_t addr = w.deref ? ld32(w.a) + w.off : w.a + w.off;
            if (!addr || (w.deref && ld32(w.a) == 0)) continue;
            uint32_t v = ld32(addr);
            if (w.init && v == w.last) continue;
            std::string who;
            {
                std::lock_guard<std::mutex> lk(g_threads_mutex);
                for (auto& [g, t] : g_threads) {
                    char b[96];
                    snprintf(b, sizeof b, " %s@%08X", mem::read_cstr(ld32(t->guest + osthread::kName)).c_str(), t->cpu.lr);
                    who += b;
                }
            }
            LOG("[memwatch] t=%.2fs %08X: %08X -> %08X |%s", timebase::now() / (double)timebase::kTicksPerSec, addr, w.last, v,
                who.c_str());
            w.last = v;
            w.init = true;
        }
    }
}
static void sched_tick_thread() {
    host::set_thread_name("sched tick");
    host::raise_thread_priority();
    auto next_report = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    static const bool tick_stats = getenv("WWHD_TICK_STATS") != nullptr;
    auto tick_start = std::chrono::steady_clock::now();
    uint64_t tick_cpu = tick_stats ? rprof::thread_cpu_ns() : 0, tick_wakes = 0;
    for (;;) {
        // (this fork) the fixed 500 us cadence, not upstream's idle wait (g_tick.wait_idle): the deferred
        // wakes below are only flushed here
        std::this_thread::sleep_for(kSlice);
        flush_deferred_wakes();
        ++tick_wakes;
        if (tick_stats && std::chrono::steady_clock::now() - tick_start >= std::chrono::seconds(5)) {
            auto now = std::chrono::steady_clock::now();
            uint64_t cpu = rprof::thread_cpu_ns();
            double seconds = std::chrono::duration<double>(now - tick_start).count();
            LOG("[tick] CPU %.6f ms/s, wakes %.2f/s", (cpu - tick_cpu) / 1e6 / seconds, tick_wakes / seconds);
            tick_start = now; tick_cpu = cpu; tick_wakes = 0;
        }
        if (std::chrono::steady_clock::now() >= next_report) {
            next_report += std::chrono::seconds(5);
            if (threads::sched_stats()) threads::report_sched();
        }
        // Timed waits retain the polling cadence, but cannot require preemption
        // without a ready contender. Queue insertion accounts for contenders
        // under the core lock and requests higher-priority preemption directly.
        // A contender arriving after this check is examined on the next tick,
        // just as one arriving after its core was scanned in the original loop.
        if (!g_tick.has_ready_contender()) continue;
        for (uint32_t core = 0; core < kScheds; core++) {
            CoreSched& k = g_sched[core];
            std::lock_guard<std::mutex> lk(k.m);
            if (k.owner && !k.ready.empty() && should_yield(k, k.owner)) k.owner->cpu.preempt = 1;
        }
    }
}

// debug: WWHD_LOG_LONGWAIT=1 reports blocking calls that took longer than 2 s (who waited, from where)
static const bool g_log_longwait = getenv("WWHD_LOG_LONGWAIT") != nullptr;
static thread_local std::chrono::steady_clock::time_point t_block_start;

namespace threads {
// (scbl-nx) a thread's name for a report: an exited thread's OSThread may be freed memory whose name pointer is
// anything (it crashed the [sched] report on the console, reading far outside guest memory)
static std::string report_name(const HostThread* t) {
    if (t->exited) return std::string();
    const uint32_t a = ld32(t->guest + osthread::kName);
    const bool ok = (a >= mem::kMem2Start && a + 64 <= mem::kMem2End) || (a >= mem::kMem1 && a + 64 <= mem::kMem1 + mem::kMem1Size);
    return ok ? mem::read_cstr(a) : std::string();
}
// share of wall time each thread held / waited for its core since the last report
void report_sched() {
    static auto last = std::chrono::steady_clock::now();
    auto now = std::chrono::steady_clock::now();
    double span = std::chrono::duration<double, std::nano>(now - last).count();
    last = now;
    std::lock_guard<std::mutex> lk(g_threads_mutex);
    std::string out;
    for (auto& [g, t] : g_threads) {
        uint64_t h = t->held_ns.exchange(0), w = t->wait_ns.exchange(0);
        if (h < span * 0.02 && w < span * 0.02) continue;
        std::string name = report_name(t);
        // actual CPU time the host gave this thread (vs. time it held its emulated core)
        double cpu = 0;
#ifdef __APPLE__
        if (t->mach) {
            thread_basic_info_data_t info;
            mach_msg_type_number_t cnt = THREAD_BASIC_INFO_COUNT;
            if (thread_info(t->mach, THREAD_BASIC_INFO, (thread_info_t)&info, &cnt) == KERN_SUCCESS) {
                uint64_t us = (uint64_t)info.user_time.seconds * 1000000 + info.user_time.microseconds +
                              (uint64_t)info.system_time.seconds * 1000000 + info.system_time.microseconds;
                cpu = 100.0 * (us - t->last_cpu_us) * 1000.0 / span;
                t->last_cpu_us = us;
            }
        }
 #endif
#ifdef __SWITCH__
        if (t->nx != INVALID_HANDLE) {
            u64 ticks = 0;
            if (R_SUCCEEDED(svcGetInfo(&ticks, InfoType_ThreadTickCount, t->nx, UINT64_MAX))) {
                if (t->last_cpu_ticks)
                    cpu = 100.0 * double(ticks - t->last_cpu_ticks) * 1e9 / double(armGetSystemTickFreq()) / span;
                t->last_cpu_ticks = ticks;
            }
        }
#endif
        char buf[192];
        if (name.empty()) {  // (scbl-nx) Blacklist leaves most threads unnamed: their OSThread address tells them apart
            char a[16];
            snprintf(a, sizeof a, "%08X", g);
            name = a;
        }
        snprintf(buf, sizeof buf, " [%s c%u p%d run %.0f%% cpu %.0f%% wait %.0f%%]", name.c_str(), sched_index(t),
                 t->prio, 100.0 * h / span, cpu, 100.0 * w / span);
        out += buf;
    }
    LOG("[sched]%s", out.c_str());
}
// for a hang: what every guest thread is doing. Locks are only tried (a hang may hold them), so the
// values can be a little inconsistent; a thread that runs has stale registers in its Cpu.
void dump_state() {
    static const char* kWait[] = {"running", "mutex", "event", "message send", "message receive", "sleep queue",
                                  "join", "rendezvous", "sleep", "service", "entry"};
    std::unique_lock<std::mutex> lk(g_threads_mutex, std::defer_lock);
    for (int i = 0; i < 50 && !lk.try_lock(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    LOG("[watchdog] guest threads%s:", lk.owns_lock() ? "" : " (thread list locked: read anyway)");
    // (scbl-nx) only memory every host backs: the Switch backs the guest ranges in core_switch.cpp, nothing else
    // (a stray r1 there crashed the watchdog's own report)
    auto guest_ok = [](uint32_t a) {
        if (a & 3) return false;
        return (a >= mem::kMem2Start && a + 8 <= mem::kMem2End) || (a >= mem::kRuntimeStart && a + 8 <= mem::kRuntimeEnd) ||
               (a >= mem::kMem1 && a + 8 <= mem::kMem1 + mem::kMem1Size) ||
               (a >= mem::kFgBucket && a + 8 <= mem::kFgBucket + mem::kFgBucketSize);
    };
    for (auto& [g, t] : g_threads) {
        if (t->exited) continue;
        std::string name = mem::read_cstr(ld32(t->guest + osthread::kName));
        const Cpu& c = t->cpu;
        char buf[512];
        int n = snprintf(buf, sizeof buf, "[watchdog]   \"%s\" core %u prio %d %s%s, %s", name.empty() ? "main" : name.c_str(),
                         t->core, t->prio, t->holds_core ? "holds core " : "no core",
                         t->holds_core ? std::to_string(t->held_core).c_str() : "",
                         t->wst.load() == kParked ? (t->wait_kind < 11 ? kWait[t->wait_kind] : "parked") : "running");
        if (t->wst.load() == kParked && t->wait_obj) n += snprintf(buf + n, sizeof buf - n, " %08X", t->wait_obj);
        n += snprintf(buf + n, sizeof buf - n, "; lr %08X r1 %08X r3 %08X; stack", c.lr, c.r[1], c.r[3]);
        uint32_t sp = c.r[1];
        for (int f = 0; f < 10 && guest_ok(sp) && n < (int)sizeof buf - 12; f++) {
            uint32_t prev = ld32(sp);
            if (!guest_ok(prev) || prev <= sp) break;
            n += snprintf(buf + n, sizeof buf - n, " %08X", ld32(prev + 4));
            sp = prev;
        }
        LOG("%s", buf);
    }
    for (int core = 0; core < int(kScheds); core++) {
        CoreSched& k = g_sched[core];
        std::unique_lock<std::mutex> kl(k.m, std::defer_lock);
        bool locked = kl.try_lock();
        std::string owner = "none";
        if (k.owner) {
            owner = mem::read_cstr(ld32(k.owner->guest + osthread::kName));
            if (owner.empty()) owner = "main";
        }
        std::string ready;
        for (HostThread* t : k.ready) {
            std::string nm = mem::read_cstr(ld32(t->guest + osthread::kName));
            ready += " \"" + (nm.empty() ? std::string("main") : nm) + "\"";
        }
        LOG("[watchdog]   core %d: owner \"%s\", waiting:%s%s", core, owner.c_str(), ready.empty() ? " none" : ready.c_str(),
            locked ? "" : " (core locked)");
    }
}
void block_begin() {
    flush_deferred_wakes();  // a thread about to wait may be waiting for what it just sent
    if (g_log_longwait) t_block_start = std::chrono::steady_clock::now();
    if (t_self) core_release(t_self);
}
void block_end() {
    if (g_log_longwait && t_self) {
        double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_block_start).count();
        if (sec > 2.0)
            LOG("[longwait] \"%s\" blocked %.1f s (lr %08X)", mem::read_cstr(ld32(t_self->guest + osthread::kName)).c_str(), sec,
                t_self->cpu.lr);
    }
    if (t_self) core_acquire(t_self);
}
bool ensure_core() {
    if (!t_self || t_self->holds_core || !g_sched_on) return false;
    core_acquire(t_self);
    return true;
}
void release_core() { if (t_self) core_release(t_self); }
void set_service_core(uint32_t core) { if (t_self) t_self->core = t_self->cpu.core = core; }
}  // namespace threads

static HostThread* host_thread(uint32_t t) {
    std::lock_guard<std::mutex> lk(g_threads_mutex);
    auto it = g_threads.find(t);
    return it == g_threads.end() ? nullptr : it->second;
}


// ---------------------------------------------------------------- save-state freeze
// A save state is taken (or restored) while every guest thread is parked: blocked in an HLE wait
// whose outcome is decided only by HLE objects (re-checked after waking), or idle (service threads).
// A parked thread that wakes while frozen stops at the gate before it consumes anything, so the HLE
// objects and guest memory fully describe where it will continue.
static std::mutex g_frz_m;
static std::condition_variable g_frz_cv;
static bool g_frozen = false;
static HostThread* g_frz_owner = nullptr;
static threads::detail::FreezeOwnership g_freeze_ownership;
static bool g_freeze_success=false;
static thread_local std::vector<threads::detail::FreezeClaim> legacy_freeze_attempts;
static const void* freeze_owner_tag(){return t_self?static_cast<const void*>(t_self):static_cast<const void*>(&t_cpu);}


static void park_gate(HostThread* t) {
    std::unique_lock<std::mutex> l(g_frz_m);
    while (g_frozen && t != g_frz_owner) g_frz_cv.wait(l);
    t->wst.store(kRunning);
}

// wait on a host condition with the core given up; `lk` is held on entry and exit. The predicate is
// re-checked after every wakeup (also after a save state was loaded). False on timeout.
template <class Pred>
static bool park_wait(std::unique_lock<std::mutex>& lk, std::condition_variable& cv, Pred pred, uint8_t kind, uint32_t obj,
                      const std::chrono::steady_clock::time_point* deadline = nullptr, const uint64_t* simulation_deadline = nullptr) {
    HostThread* t = t_self;
    while (!pred()) {
        const bool virtual_wait = simulation_deadline && (mods::fast_forward() || game_clock::shifted());
        if (virtual_wait ? timebase::simulation_now() >= *simulation_deadline :
            deadline && std::chrono::steady_clock::now() >= *deadline) return false;
        static const char* const kWaitNames[] = {"wait", "wait: mutex", "wait: event", "wait: message send",
                                                 "wait: message receive", "wait: sleep queue", "wait: join", "wait: rendezvous",
                                                 "wait: sleep", "wait: service", "wait: entry"};
        mainprof::Mark main_mark(t ? &t->cpu : nullptr, kind < 11 ? kWaitNames[kind] : "wait");
        if (t) {
            t->wait_kind = kind;
            t->wait_obj = obj;
            t->wst.store(kParked);
        }
        lk.unlock();
        threads::block_begin();
        lk.lock();
        if (deadline) {
            threads::SchedulerTick::TimedWait timed(g_tick);
            if (virtual_wait) {
                const auto now = timebase::simulation_now();
                const unsigned rate = game_clock::rate();
                const auto left = now < *simulation_deadline ? ticks_to_ns(*simulation_deadline - now) / rate : std::chrono::nanoseconds(0);
                // (this fork) at rate 1 the whole wait: a rate change wakes the event (wake_timed_events). The 1 ms
                // slices woke every timed event wait of every thread a thousand times a second whenever the fast
                // forward mod was enabled, used or not
                cv.wait_for(lk, rate > 1 ? std::min(left, std::chrono::nanoseconds(1000000)) : left, pred);
            } else if (simulation_deadline) {
                cv.wait_until(lk, *deadline, [&] { return pred() || game_clock::shifted(); });
            } else cv.wait_until(lk, *deadline, pred);
        } else cv.wait(lk, pred);
        lk.unlock();
        if (t) park_gate(t);
        threads::block_end();
        lk.lock();
    }
    return true;
}

// Return addresses on a host stack: 1 = thread/dispatch glue, >1 = recompiled guest function
// (its address), 0 = any other host code.
static std::mutex g_ra_m;
static std::unordered_map<uintptr_t, uint32_t> g_ra_cache;
static uint32_t classify_ra(uintptr_t ra) {
    std::lock_guard<std::mutex> lk(g_ra_m);
    auto it = g_ra_cache.find(ra);
    if (it != g_ra_cache.end()) return it->second;
    uint32_t v = 0;
 #if !defined(_WIN32) && !defined(__SWITCH__)
    Dl_info di;
    if (dladdr((void*)ra, &di) && di.dli_sname) {
        const char* n = di.dli_sname;
        if (n[0] == '_') n++;
        if (n[0] == 'f' && n[1] == '_' && isxdigit((unsigned char)n[2])) {
            v = (uint32_t)strtoul(n + 2, nullptr, 16);
            if (v < 2) v = 0;
        } else if (!strcmp(n, "ppc_dispatch") || !strcmp(n, "ppc_preempt") || strstr(n, "guest_call") || strstr(n, "thread_main") ||
                   strstr(n, "try_entry_park") || strstr(n, "thread_start")) {
            v = 1;
        }
    }
 #endif
    g_ra_cache[ra] = v;
    return v;
}

// Park at the entry of the guest function being entered, if only recompiled guest code is on the
// host stack (no hook or HLE function with host state of its own): the thread's whole state is then
// its Cpu, guest memory and the call chain.
__attribute__((noinline)) static void try_entry_park(HostThread* t, Cpu* c) {
    int mode = g_entry_parks.load();
    if (!mode || t->service || t->irq_off || t->wst.load() != kRunning) return;
    {
        std::lock_guard<std::mutex> l(g_frz_m);
        if (!g_frozen || t == g_frz_owner) return;
    }
    if (mode == 2 && (!t->has_target || c->r[1] != t->tgt_r1 || c->lr != t->tgt_lr)) return;
#if defined(_WIN32) || defined(__SWITCH__)
    // Entry parking requires host-frame symbol classification; Windows stack unwinding needs
    // a dedicated implementation (Horizon has no dladdr). Ordinary waits remain saveable; never
    // guess a safe frame.
    return;
    uintptr_t hi=0,lo=0;
#elif defined(__APPLE__)
    pthread_t self = pthread_self();
    uintptr_t hi = (uintptr_t)pthread_get_stackaddr_np(self), lo = hi - pthread_get_stacksize_np(self);
#else
    pthread_attr_t attr; pthread_getattr_np(pthread_self(),&attr);
    void* stack; size_t size; pthread_attr_getstack(&attr,&stack,&size);pthread_attr_destroy(&attr);
    uintptr_t lo=(uintptr_t)stack, hi=lo+size;
#endif
    uintptr_t fp = (uintptr_t)__builtin_frame_address(0);
    uint32_t fn = 0;
    for (int depth = 0; fp >= lo && fp < hi; depth++) {
        uintptr_t ra = ((uintptr_t*)fp)[1];
        if (!ra || depth > 8192) break;
        uint32_t k = classify_ra(ra);
        if (k == 0) {
            static const bool dbg = getenv("WWHD_STATE_DEBUG") != nullptr;
            static std::atomic<int> logged{0};
            if (dbg && logged++ < 20) {
#if defined(_WIN32) || defined(__SWITCH__)
                const char* n = "?";
#else
                Dl_info di;
                const char* n = dladdr((void*)ra, &di) && di.dli_sname ? di.dli_sname : "?";
#endif
                LOG("[savestate] %s: no entry park, host frame %s (depth %d)", threads::thread_name(t).c_str(), n, depth);
            }
            return;
        }
        if (k > 1 && !fn) fn = k;  // innermost guest function: the one being entered
        uintptr_t next = ((uintptr_t*)fp)[0];
        if (next <= fp) break;
        fp = next;
    }
    if (!fn || (mode == 2 && fn != t->tgt_fn)) return;
    t->wait_kind = W_ENTRY;
    t->wait_obj = fn;
    bool held = t->holds_core;
    if (held) core_release(t);
    t->wst.store(kParked);
    park_gate(t);
    if (held) core_acquire(t);
}

namespace threads {
void park_sleep_until(std::chrono::steady_clock::time_point tp, bool precise,
                      void (*before_resume)()) {
    HostThread* t = t_self;
    if (t) {
        t->wait_kind = W_SLEEP;
        t->wait_obj = 0;
        t->wst.store(kParked);
    }
    block_begin();
    {
        SchedulerTick::TimedWait timed(g_tick);
        if (precise) {
            // macOS sleep timers can resume about 1 ms after the requested vsync, so the last part is
            // spun with the guest core released. The spin window follows the measured lateness: the
            // largest of the last 120 wakes plus a margin, 0.5..2 ms; a wake past the deadline goes
            // straight back to 2 ms. (A fixed 2 ms window spun ~1.5 ms per vsync, 15% of Vulkan's CPU.)
            // WWHD_VSYNC_SPIN_US=n fixes the window at n microseconds.
            using us = std::chrono::microseconds;
            static const long fixedUs = getenv("WWHD_VSYNC_SPIN_US") ? atol(getenv("WWHD_VSYNC_SPIN_US")) : -1;
            static thread_local us window{fixedUs >= 0 ? fixedUs : 2000}, peak{0};
            static thread_local int wakes = 0;
            const auto sleepDeadline = tp - window;
            if (std::chrono::steady_clock::now() < sleepDeadline) {
                host::sleep_until(sleepDeadline);
                const auto woke = std::chrono::steady_clock::now();
                peak = std::max(peak, std::chrono::duration_cast<us>(woke - sleepDeadline));
                if (fixedUs < 0 && (woke >= tp || ++wakes == 120)) {
                    window = woke >= tp ? us{2000} : std::clamp(peak + us{250}, us{500}, us{2000});
                    peak = us{0};
                    wakes = 0;
                }
            }
            while (std::chrono::steady_clock::now() < tp) {}
        } else {
            host::sleep_until(tp);
        }
    }
    if (t) park_gate(t);
    // The freeze gate marks the thread busy before host-only completion work.
    // Keep its guest core released until that work finishes; never call guest code.
    if (before_resume) before_resume();
    block_end();
}
void service_begin() {
    if (!t_self) return;
    park_gate(t_self);  // waits while frozen; marks the thread busy
}
void service_end() {
    if (!t_self) return;
    t_self->wait_kind = W_SERVICE;
    t_self->wst.store(kParked);
}
}  // namespace threads

std::atomic<const char*> g_main_hle{nullptr};
std::atomic<bool> g_main_sampler_on{getenv("WWHD_MAIN_SAMPLER") && *getenv("WWHD_MAIN_SAMPLER") != '0'};
static std::atomic<bool> g_sched_stats{getenv("WWHD_SCHED_STATS") && atoi(getenv("WWHD_SCHED_STATS")) == 2};
static std::atomic<bool> g_sampler_started{false};
thread_local bool t_is_main_thread = false;

// What the main thread's sends cost (WWHD_MAIN_SAMPLER logs it every 5 s): the clock is read only on
// the slow paths (lock taken, queue full, receiver woken at once).
struct SendStats {
    std::atomic<uint64_t> sends{0}, contended{0}, contendedNs{0}, full{0}, fullNs{0}, wakes{0}, wakeNs{0},
        deferred{0}, dropped{0};
};
static SendStats g_send_stats;
static inline uint64_t mono_ns() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}
static void add_stat(std::atomic<uint64_t>& a, uint64_t v) { a.fetch_add(v, std::memory_order_relaxed); }

// Main-thread sampler: 1,000 times a second, which runtime function the game's main thread is in
// (HleMark); every 5 s the shares of wall time, waits that keep its emulated core included.
static void hle_sampler_thread() {
    host::set_thread_name("main sampler");
    host::raise_thread_priority();
    std::unordered_map<const char*, uint32_t> counts;
    uint32_t total = 0;
    auto next = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (!g_main_sampler_on.load(std::memory_order_relaxed)) {  // (switched off in the menu: idle until on again)
            counts.clear();
            total = 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            next = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            continue;
        }
        const char* name = g_main_hle.load(std::memory_order_relaxed);
        total++;
        if (name) counts[name]++;
        if (std::chrono::steady_clock::now() < next) continue;
        next += std::chrono::seconds(5);
        std::vector<std::pair<uint32_t, const char*>> top;
        uint32_t inside = 0;
        for (auto& [n, k] : counts) {
            top.push_back({k, n});
            inside += k;
        }
        std::sort(top.rbegin(), top.rend());
        std::string out;
        for (size_t i = 0; i < top.size() && i < 8; i++) {
            char item[96];
            snprintf(item, sizeof item, "%s%s %.1f%%", i ? ", " : "", top[i].second, 100.0 * top[i].first / total);
            out += item;
        }
        LOG("[main] in runtime calls %.1f%% of the time: %s", total ? 100.0 * inside / total : 0.0, out.c_str());
        auto take = [](std::atomic<uint64_t>& a) { return a.exchange(0, std::memory_order_relaxed); };
        auto& s = g_send_stats;
        const uint64_t sends = take(s.sends), contended = take(s.contended), contendedNs = take(s.contendedNs),
                       full = take(s.full), fullNs = take(s.fullNs), wakes = take(s.wakes), wakeNs = take(s.wakeNs),
                       deferred = take(s.deferred), dropped = take(s.dropped);
        LOG("[main] OSSendMessage per second: %.0f sends; queue lock taken %.0f (%.1f ms), queue full: waited %.0f "
            "(%.1f ms), not sent %.0f; receiver woken at once %.0f (%.1f ms), wakes deferred %.0f", sends / 5.0,
            contended / 5.0, contendedNs / 5e6, full / 5.0, fullNs / 5e6, dropped / 5.0, wakes / 5.0, wakeNs / 5e6,
            deferred / 5.0);
        counts.clear();
        total = 0;
    }
}

namespace threads {
void set_main_sampler(bool on) {
    if (g_main_sampler_on.exchange(on) == on) return;
    LOG("[main] runtime-call sampler %s (WWHD_MAIN_SAMPLER; menu)", on ? "on" : "off");
    if (on && !g_sampler_started.exchange(true)) host::start_thread(hle_sampler_thread, 256 << 10);
}
bool main_sampler() { return g_main_sampler_on.load(std::memory_order_relaxed); }
void set_sched_stats(bool on) {
    if (g_sched_stats.exchange(on) == on) return;
    LOG("[sched] per-thread core use every 5 s %s (WWHD_SCHED_STATS=2; menu)", on ? "on" : "off");
    if (on) report_sched();  // (starts the measuring span: the first report covers the next 5 s)
}
bool sched_stats() { return g_sched_stats.load(std::memory_order_relaxed); }

}  // namespace threads

#ifdef __SWITCH__
// guest threads (by name) that run above the render thread on the host like the audio threads:
// WWHD_BOOST_THREADS, comma-separated, default "update_ubo"; empty turns it off
static bool boosted_thread(const std::string& name) {
    static const std::vector<std::string> names = [] {
        const char* e = getenv("WWHD_BOOST_THREADS");
        std::string list = e ? e : "update_ubo";
        std::vector<std::string> out;
        for (size_t start = 0; start <= list.size();) {
            size_t end = list.find(',', start);
            if (end == std::string::npos) end = list.size();
            if (end > start) out.push_back(list.substr(start, end - start));
            start = end + 1;
        }
        return out;
    }();
    return !name.empty() && std::find(names.begin(), names.end(), name) != names.end();
}
#endif

static void* thread_main(void* p) {
    HostThread* ht = (HostThread*)p;
    t_self = ht;
    t_cpu = &ht->cpu;
    t_is_main_thread = ht->is_main;
    ht->cpu.main_thread = ht->is_main;
    if (ht->is_main && g_main_sampler_on.load() && !g_sampler_started.exchange(true))
        host::start_thread(hle_sampler_thread, 256 << 10);
    std::string name = mem::read_cstr(ld32(ht->guest + osthread::kName));
    host::set_thread_name(name.empty() ? "guest" : name.c_str());
    host::place_thread(ht->core);
#ifdef __SWITCH__
    // the game's audio threads (guest priority <= 8: JASThread 2-3, nw::snd 3-4) run above the
    // render and GL threads on the host: they are light and mostly wait for messages, and when the
    // render thread delayed them, the sound thread's queue filled and the main thread (~800 sends a
    // frame) waited for room (WWHD_CORE_LAYOUT)
    // The same for the threads the main thread hands work to (boosted_thread): "update_ubo" takes
    // ~17,000 uniform-buffer jobs a second from it through a 32-message queue. At the guest threads'
    // host priority the render and GL threads preempted it, also while it held the queue's lock (the
    // main thread then waited with its core: OSSendMessage 12-23% of its time), and when the queue
    // was full the main thread ran the job itself.
    if (host::core_layout_on() && (ht->prio <= 8 || boosted_thread(name))) {
        svcSetThreadPriority(threadGetCurHandle(), 0x2B);
        if (ht->prio > 8) LOG("[thread] \"%s\" runs above the render thread (WWHD_BOOST_THREADS)", name.c_str());
    }
#endif
    bool registeredAsGame = false;
    {
        // the game's main thread (the first, unnamed one) builds every frame's GX2 commands
        static std::atomic<bool> hinted{false};
        if (name.empty() && !hinted.exchange(true)) {
            registeredAsGame = true;
            perf_hint::add_current_thread();
            thread_sampler::add_current_thread("game");
#ifdef __SWITCH__
            thread_sampler::set_guest_stack(&ht->cpu.r[1]);
#endif
        }
    }
#ifdef __SWITCH__
    // (this fork) the threads the main thread hands work to ("update_ubo") in the profiles too
    if (boosted_thread(name)) {
        thread_sampler::add_current_thread(name.c_str());
        thread_sampler::set_guest_stack(&ht->cpu.r[1]);
    } else if (static const bool all = getenv("SCBL_PROFILE") != nullptr; all && !registeredAsGame) {
        // (scbl-nx) every other guest thread too, tagged by its name or its OSThread address
        char tag[16];
        if (name.empty()) snprintf(tag, sizeof tag, "%08X", ht->guest);
        else snprintf(tag, sizeof tag, "%s", name.c_str());
        thread_sampler::add_guest_thread(tag, &ht->cpu.r[1]);
    }
#endif
#ifdef __APPLE__
    ht->mach = pthread_mach_thread_np(pthread_self());
#endif
#ifdef __SWITCH__
    ht->nx = threadGetCurHandle();
#endif
    if (ht->is_main) mainprof::start(&ht->cpu);
    // keep guest threads on performance cores (see host::boost_thread_priority): the default QoS
    // let macOS park them on efficiency cores, which showed up as the main thread holding its core
    // without getting CPU time
    host::boost_thread_priority();
    LOG("[thread] start \"%s\" core %d prio %d affinity %X (guest %08X)", name.c_str(), ht->core,
        (int)ld32(ht->guest + osthread::kBasePrio), ld32(ht->guest + osthread::kAffinity), ht->guest);
    uint32_t rv = 0;
    // A thread resumed while another owner holds an authenticated freeze must
    // not execute its first guest instruction before passing the same gate.
    ht->wst.store(kParked);
    park_gate(ht);
    core_acquire(ht);
    try {
        rv = guest_call(&ht->cpu, ht->entry, {ht->argc, ht->argv});
    } catch (const GuestExit& e) {
        rv = e.value;
    }
    core_release(ht);
    {
        std::lock_guard<std::mutex> lk(ht->m);
        ht->exit_value = rv;
        st32(ht->guest + osthread::kExitValue, rv);
        st8(ht->guest + osthread::kState, osthread::MORIBUND);
        // Publish quiescence only after the final guest-memory writes.
        ht->exited.store(true, std::memory_order_release);
    }
    ht->cv.notify_all();
#ifdef __SWITCH__
    {  // (scbl-nx) detached: its handle closes with it ([sched] would read another thread's ticks)
        std::lock_guard<std::mutex> lk(g_threads_mutex);
        ht->nx = INVALID_HANDLE;
    }
#endif
    TRACE("[thread] %s exited with %08X", name.c_str(), rv);
#ifndef _WIN32
    if (!ht->is_main) {  // (joined at the next thread start: reap_exited_threads)
        std::lock_guard<std::mutex> lk(g_reap_mutex);
        g_reap.push_back(pthread_self());
    }
#endif
    return nullptr;
}

#ifdef _WIN32
static DWORD WINAPI windows_thread_main(void* p) { thread_main(p); return 0; }
#endif
// (scbl-nx) exited guest threads' host threads, joined at the next start: only a join frees a host thread on the
// Switch (its kernel thread and handle; a detached one kept both), and Blacklist ends and makes threads at each load:
// at the process's limit of 96 it could not make one ("Not enough space") and ended
#ifndef _WIN32
static void reap_exited_threads() {
    std::vector<pthread_t> v;
    {
        std::lock_guard<std::mutex> lk(g_reap_mutex);
        v.swap(g_reap);
    }
    for (pthread_t t : v) pthread_join(t, nullptr);
}
#endif
static void start_host_thread(HostThread* ht) {
#ifndef _WIN32
    reap_exited_threads();
#endif
#ifdef _WIN32
    ht->pt=CreateThread(nullptr,64<<20,windows_thread_main,ht,STACK_SIZE_PARAM_IS_A_RESERVATION,nullptr);
    if(!ht->pt)fatal("cannot create guest thread (error=%lu)",GetLastError());
#else
    pthread_attr_t attr;
    pthread_attr_init(&attr);
#ifdef __SWITCH__
    // Horizon commits thread stacks: 64 MiB each would exhaust the console's memory. (scbl-nx) Blacklist runs ~57 guest
    // threads, so a flat 16 MiB each took ~900 MiB: the host stack follows the guest's (8x, 2 to 16 MiB; the main
    // thread's 1 MiB guest stack gets 8 MiB)
    size_t hostStack = 16u << 20;
    if (ht->stack_bounds_valid)
        hostStack = std::clamp<size_t>(size_t(ht->stack_top - ht->stack_bottom) * 8, 2u << 20, 16u << 20);
    pthread_attr_setstacksize(&attr, hostStack);
#else
    pthread_attr_setstacksize(&attr, 64 << 20);  // deep guest call chains recurse on the host stack
#endif
    const int rc = pthread_create(&ht->pt, &attr, thread_main, ht);
    pthread_attr_destroy(&attr);
#ifdef __SWITCH__
    {  // (scbl-nx, diagnosis) the process's threads against its limit: Blacklist failed at its 78th guest thread
        static Handle limit = INVALID_HANDLE;
        if (limit == INVALID_HANDLE) {
            u64 h = 0;
            if (R_SUCCEEDED(svcGetInfo(&h, InfoType_ResourceLimit, INVALID_HANDLE, 0))) limit = Handle(h);
        }
        s64 cur = -1, max = -1;
        if (limit != INVALID_HANDLE) {
            svcGetResourceLimitCurrentValue(&cur, limit, LimitableResource_Threads);
            svcGetResourceLimitLimitValue(&max, limit, LimitableResource_Threads);
        }
        static uint32_t started = 0;
        started++;
        if (rc || started % 10 == 0)
            LOG("[thread] host threads %lld of %lld (guest threads started %u)%s", (long long)cur, (long long)max, started,
                rc ? ": creating one failed" : "");
    }
#endif
    // (this fork) a failed create left ht->pt unset: run_main's join then read a null thread (a data abort at start)
    if (rc) fatal("cannot create guest thread (error=%d: %s)", rc, strerror(rc));
#endif
}

static void init_cpu(Cpu& c, uint32_t stack_top) {
    memset(&c, 0, sizeof(c));
    c.r[1] = (stack_top - 0x20) & ~0xFu;
    c.r[2] = g_sda2_base;
    c.r[13] = g_sda_base;
    // coreinit defaults for new threads: GQR2-5 quantize as u8, u16, s8, s16; FPSCR.NI set
    c.gqr[2] = 0x40004;
    c.gqr[3] = 0x50005;
    c.gqr[4] = 0x60006;
    c.gqr[5] = 0x70007;
    c.fpscr = 4;
}

static HostThread* create_thread(uint32_t t, uint32_t entry, uint32_t argc, uint32_t argv, uint32_t stack_top,
                                 uint32_t stack_size, int prio, uint32_t attr, bool service = false) {
    auto* ht = new HostThread();
    ht->guest = t;ht->service=service;
    const uint64_t bottom=uint64_t(stack_top)-stack_size;
    const bool mem2=stack_size&&bottom>=mem::kMem2Start&&stack_top<=mem::kMem2End;
    const bool runtime=stack_size&&bottom>=mem::kRuntimeStart&&stack_top<=mem::kHostStart;
    if((mem2||runtime)&&bottom<stack_top){
        ht->stack_bottom=uint32_t(bottom);
        ht->stack_top=stack_top;
        ht->stack_bounds_valid=true;
    }
    ht->entry = entry;
    ht->argc = argc;
    ht->argv = argv;
    memset(mem::ptr(t), 0, osthread::kSize);
    st32(t + 0, 0x4F53436F);  // "OSContxt" tag
    st32(t + 4, 0x6E747874);
    st8(t + osthread::kState, osthread::READY);
    st8(t + osthread::kAttr, attr);
    st16(t + osthread::kId, g_next_id++);
    st32(t + osthread::kSuspend, 1);
    st32(t + osthread::kEffPrio, prio);
    st32(t + osthread::kBasePrio, prio);
    st32(t + osthread::kStackBase, stack_top);
    st32(t + osthread::kStackEnd, stack_top - stack_size);
    st32(t + osthread::kEntry, entry);
    st32(t + osthread::kAffinity, attr & 7);
    init_cpu(ht->cpu, stack_top);
    ht->cpu.thread = ht;
    ht->core = core_from_affinity(attr, t_self ? t_self->core : 1);
    ht->lane = -1;
    ht->lane_mask = 0;
    ht->moved_core = -1;
    ht->forced_prio = -1000;
    ht->cpu.core = ht->core;
    ht->prio = prio;
    // Publish normal construction before insertion. Service initialization
    // continues in make_service_cpu and remains visibly incomplete meanwhile.
    ht->initialized.store(!service, std::memory_order_release);
    std::lock_guard<std::mutex> lk(g_threads_mutex);
    g_threads[t] = ht;
    return ht;
}

static void thread_dump_loop(int secs);
namespace threads {
void init(const LoadedModule& m) {
    g_sda_base = m.sda_base;
    g_sda2_base = m.sda2_base;
    // debug: WWHD_THREAD_DUMP=s logs every guest thread's state (running/parked, wait object, lr) every s seconds
    if (const char* e = getenv("WWHD_THREAD_DUMP")) {
        int s = atoi(e);
        std::thread([s] { thread_dump_loop(s); }).detach();
    }
}

// (scbl-nx) coreinit's start before the RPX's entry: the RPX's __preinit_user(&mem1, &fg, &mem2) may replace the
// base heaps (Blacklist builds its own MEM2 heap there, takes over the default heap functions and fills each
// core's locked cache), then the entry runs (as Cemu's InitCafeHeaps / CoreInitEntry)
static uint32_t g_boot_entry = 0, g_boot_preinit = 0;
static void boot_entry(Cpu* c) {
    uint32_t argc = c->r[3], argv = c->r[4];
    if (g_boot_preinit) {
        uint32_t slots = mem::runtime_alloc(12, 4);
        mem_get_base_heaps(slots);
        LOG("[boot] __preinit_user %08X (heaps MEM1 %08X FG %08X MEM2 %08X)", g_boot_preinit, ld32(slots), ld32(slots + 4), ld32(slots + 8));
        guest_call(c, g_boot_preinit, {slots, slots + 4, slots + 8});
        LOG("[boot] __preinit_user done (heaps MEM1 %08X FG %08X MEM2 %08X)", ld32(slots), ld32(slots + 4), ld32(slots + 8));
        mem_set_base_heaps(slots);
    }
    c->r[3] = guest_call(c, g_boot_entry, {argc, argv});
}
static uint32_t g_main_thread = 0;

void run_main(const LoadedModule& m, int argc, uint32_t argv) {
    uint32_t stack_size = std::max<uint32_t>(m.stack_size, 0x100000);
    uint32_t stack = mem::runtime_alloc(stack_size, 0x100);
    uint32_t t = mem::runtime_alloc(osthread::kSize, 8);
    g_boot_entry = m.entry;
    g_boot_preinit = m.preinit;
    g_main_thread = t;
    uint32_t entry = m.preinit ? dispatch::register_host(boot_entry, "coreinit start") : m.entry;
    HostThread* ht = create_thread(t, entry, argc, argv, stack + stack_size, stack_size, 16, 0x2 /* core 1 */);
    ht->is_main = true;
    mem::write_cstr(mem::runtime_alloc(16), "{ Main thread }", 16);
    ht->is_main = true;
    ht->suspend = 0;
    ht->started = true;
    start_host_thread(ht);
#ifdef _WIN32
    WaitForSingleObject(ht->pt,INFINITE); CloseHandle(ht->pt); ht->pt=nullptr;
#else
    pthread_join(ht->pt, nullptr);
#endif
}

Cpu* make_service_cpu(const char* name, uint32_t stack_size) {
    // host-only memory: service threads start at different times in different sessions
    uint32_t stack = mem::host_alloc(stack_size, 0x100);
    uint32_t t = mem::host_alloc(osthread::kSize, 8);
    HostThread* ht = create_thread(t, 0, 0, 0, stack + stack_size, stack_size, 0, 0x7, true);
    ht->prio = -1;  // interrupt-like: preempts guest threads
    uint32_t nm = mem::host_alloc((uint32_t)strlen(name) + 1);
    mem::write_cstr(nm, name, (uint32_t)strlen(name) + 1);
    st32(t + osthread::kName, nm);
    t_self = ht;
    t_cpu = &ht->cpu;
    ht->wait_kind = W_SERVICE;
    ht->wst.store(kParked);  // idle until service_begin
    ht->started.store(true, std::memory_order_relaxed);
    ht->initialized.store(true, std::memory_order_release);
    host::boost_thread_priority();
    return &ht->cpu;
}
}  // namespace threads

// ---------------------------------------------------------------- thread API
HLE(coreinit, OSCreateThread) {
    uint32_t t = arg(c, 0), entry = arg(c, 1), argc = arg(c, 2), argv = arg(c, 3), stack = arg(c, 4),
             stack_size = arg(c, 5), prio = arg(c, 6), attr = arg(c, 7);
    TRACE("[thread] OSCreateThread(%08X, entry=%08X, stack=%08X+%X, prio=%d, attr=%X)", t, entry, stack, stack_size,
          prio, attr);
    create_thread(t, entry, argc, argv, stack, stack_size, (int)prio, attr);
    ret(c, 1);
}

HLE(coreinit, OSResumeThread) {
    HostThread* ht = host_thread(arg(c, 0));
    if (!ht) { ret(c, 0); return; }
    int prev;
    bool start = false;
    {
        std::lock_guard<std::mutex> lk(ht->m);
        prev = ht->suspend;
        if (ht->suspend > 0 && --ht->suspend == 0 && !ht->started) {
            ht->started = true;
            start = true;
        }
        st32(ht->guest + osthread::kSuspend, ht->suspend);
    }
    if (start) start_host_thread(ht);
    ht->cv.notify_all();
    ret(c, prev);
}

HLE(coreinit, OSExitThread) {
    throw GuestExit{arg(c, 0)};
}

HLE(coreinit, OSJoinThread) {
    HostThread* ht = host_thread(arg(c, 0));
    if (!ht) { ret(c, 0); return; }
    {
        std::unique_lock<std::mutex> lk(ht->m);
        park_wait(lk, ht->cv, [&] { return ht->exited.load(); }, W_JOIN, arg(c, 0));
    }
    if (arg(c, 1)) st32(arg(c, 1), ht->exit_value);
    ret(c, 1);
}

HLE(coreinit, OSGetCurrentThread) { ret(c, threads::current_thread()); }
HLE(coreinit, OSGetCoreId) { ret(c, t_self ? t_self->core : 1); }
HLE(coreinit, OSYieldThread) {
    // let other ready threads of the same (or higher) priority on this core run
    BlockingScope b;
    std::this_thread::yield();
}
HLE(coreinit, OSSleepTicks) {
    if (!mods::fast_forward()) {
        threads::park_sleep_until(std::chrono::steady_clock::now() + ticks_to_ns(arg64(c, 3)));
        return;
    }
    const uint64_t end = timebase::simulation_now() + arg64(c, 3);
    for (;;) {
        const auto now = timebase::simulation_now();
        if (now >= end) break;
        const unsigned rate = game_clock::rate();
        const auto left = ticks_to_ns(end - now) / rate;
        // (this fork) 1 ms slices only while the clock runs faster (a rate change is not woken here): at rate 1 a
        // sleep is up to 16 ms at a time (fast forward starts at most that late); every sleep of every guest thread
        // woke each 1 ms whenever the mod was enabled
        const auto slice = rate > 1 ? std::chrono::nanoseconds(1000000) : std::chrono::nanoseconds(16000000);
        threads::park_sleep_until(std::chrono::steady_clock::now() + std::min(left, slice));
    }
}
// (scbl-nx) threads moved to another emulated core by name, when the game names them: Blacklist runs its main
// thread, Particles and AnimThread2 on core 1, which was full (97%) while core 2 had room (~40%; console,
// 2026-11-28). SCBL_THREAD_CORES="name=core,name=core" (0 or unset: none). Moving Particles and AnimThread2 to
// core 2 measured slower (core 2 then 79% busy, Particles waiting for it; the main thread waits for the render thread)
static int moved_core(const std::string& name) {
    static const std::vector<std::pair<std::string, int>> list = [] {
        std::vector<std::pair<std::string, int>> l;
        const char* e = getenv("SCBL_THREAD_CORES");
        // (default: Particles and AnimThread2 to core 2 when the process has the fourth core, whose host core 3 emulated
        // core 2's threads may use: 16-28 -> ~28 fps, core 1 90% -> 39% busy, 2026-11-29; without core 3 it was slower)
#ifdef __SWITCH__
        // AnimThread1 to core 1 always: on core 0 the game's rendering thread (higher priority) held it off 40% of
        // the time while the main thread waited for its animation jobs (fights: main thread ~58% waiting on it,
        // 17-21 fps, 2026-11-29); on core 1 it runs while the main thread waits for it
        // Particles back on core 1 (the game's own choice): in fights core 2 was 81-87% busy with Particles 42%,
        // the audio renderer 20% and AnimThread2, while core 1 had room (32-40%) and the GPU waited 25-37 ms a frame
        // for the game (18-22 fps, 2026-11-29)
        // AnimThread2 on core 0 (with the fourth core): on core 2 it held its core 20-23% of the time but ran only 9-10%
        // (host core 2 also runs the GX2 render thread and the audio renderer) while the main thread waited for its jobs;
        // core 0's AnimThread3 does little (2-3%), 2026-11-30
        // (AnimThread1 on core 0 at priority 11 was worse: 16-27 fps, the main thread waited 38% instead of 22% for it
        // while it ran only ~12%; ~800 hand-overs a second between the two, and each one across cores costs a host
        // wake-up. On the main thread's core the hand-over is cheap, 2026-11-30)
        const char* def = cores::allowed() ? "Blacklist::AnimThread2=0,Blacklist::AnimThread1=1" : "Blacklist::AnimThread1=1";
#else
        const char* def = "0";
#endif
        std::string spec = e ? e : def;
        if (spec == "0") return l;
        size_t pos = 0;
        while (pos < spec.size()) {
            size_t end = spec.find(',', pos);
            if (end == std::string::npos) end = spec.size();
            const std::string item = spec.substr(pos, end - pos);
            if (size_t eq = item.rfind('='); eq != std::string::npos && eq + 1 < item.size())
                l.emplace_back(item.substr(0, eq), atoi(item.c_str() + eq + 1) % 3);
            pos = end + 1;
        }
        return l;
    }();
    for (const auto& [n, core] : list)
        if (n == name) return core;
    return -1;
}
// (scbl-nx) threads given another priority by name. An event trace of a fight (2026-11-29): the main thread waited 65%
// of the time, ~36% of it for AnimThread1's animation jobs (CAnimMgr::Tick_Do / Tick_Prepare), and AnimThread2's;
// AnimThread1 shares core 1 with Particles at the same priority (16), so while the main thread waited for its jobs
// they took turns every time slice; AnimThread2 (priority 25) on core 2 runs after every other thread there. Above
// them, the jobs the main thread waits for run first. SCBL_THREAD_PRIO="name=prio,..." (0: none; lower runs first)
static int forced_prio(const std::string& name) {
    static const std::vector<std::pair<std::string, int>> list = [] {
        std::vector<std::pair<std::string, int>> l;
        const char* e = getenv("SCBL_THREAD_PRIO");
        // (AnimThread1 stays at 16 below the main thread's 15: at 14 it took core 1 from the main thread 17% of the
        // time, also for jobs the main thread was not waiting for; Particles goes to 17 instead, 2026-11-30)
        // (AnimThread2 at 11, above the game's rendering thread (12) on core 0: at 14 it waited 18-21% of the time for
        // its core while the main thread waited ~23% for its jobs; the rendering thread itself waits ~50% for the main
        // thread, 2026-11-30)
        std::string spec = e ? e : "Blacklist::AnimThread2=11,Blacklist::Particles=17";
        if (spec == "0") return l;
        size_t pos = 0;
        while (pos < spec.size()) {
            size_t end = spec.find(',', pos);
            if (end == std::string::npos) end = spec.size();
            const std::string item = spec.substr(pos, end - pos);
            if (size_t eq = item.rfind('='); eq != std::string::npos && eq + 1 < item.size()) {
                const int p = atoi(item.c_str() + eq + 1);
                if (p >= 0 && p <= 31) l.emplace_back(item.substr(0, eq), p);
            }
            pos = end + 1;
        }
        return l;
    }();
    for (const auto& [n, prio] : list)
        if (n == name) return prio;
    return -1000;
}
// (scbl-nx) threads on extra lanes (kLane) by name, each on one of its own:
// - Particles shares core 1 with the main thread, so one of them always waits for the other, and core 1 is ~95% busy in
//   heavy scenes. It held core 1 for 5.5 ms a frame while the main thread was ready to go on (event trace, console,
//   2026-12-23); moved to another emulated core it waited for that core's threads instead. A/B in play, seven rounds below
//   30 fps: about 27 fps with the lane, 25 without.
// - AnimThread2 (on core 0, SCBL_THREAD_CORES) started 3.9 ms a frame late, although it goes before the game's rendering
//   thread there: that one is often taken off its host core while it holds core 0. The main thread waits for AnimThread2
//   even when AnimThread1 has done all the work meanwhile (same trace). On the Wii U the two are on different cores too.
// - "Blacklist::AnimThread3=0xD" as a third entry: it always helps the other two (scbl/anim_threads.cpp). Off: no shorter wait
//   on a PC (2.0 ms a frame with and without it, 2026-12-23), not measured on the console.
// SCBL_LANE_THREADS="name[=host core mask],..." (0: none; the masks count on the Switch only)
static int lane_of(const std::string& name, uint32_t& mask) {
    struct Item { std::string name; uint32_t mask; };
    static const std::vector<Item> list = [] {
        const char* e = getenv("SCBL_LANE_THREADS");
        const char* def = "Blacklist::Particles,Blacklist::AnimThread2=0x9";
#ifdef __SWITCH__
        if (!cores::allowed()) def = "0";  // (needs the fourth core's room)
#endif
        const std::string spec = e ? e : def;
        std::vector<Item> l;
        for (size_t pos = 0; spec != "0" && pos < spec.size();) {
            const size_t end = std::min(spec.find(',', pos), spec.size());
            const std::string item = spec.substr(pos, end - pos);
            const size_t eq = item.find('=');
            if (!item.empty() && l.size() < kLanes)
                l.push_back({item.substr(0, eq), eq == std::string::npos ? 0u : uint32_t(strtoul(item.c_str() + eq + 1, nullptr, 0)) & 0xF});
            pos = end + 1;
        }
        return l;
    }();
    for (size_t i = 0; i < list.size(); i++)
        if (list[i].name == name) { mask = list[i].mask; return int(kLane + i); }
    return -1;
}
int threads::lane_named(const char* name) {
    uint32_t mask = 0;
    const int lane = lane_of(name, mask);
    return lane < 0 ? -1 : lane - int(kLane);
}
bool threads::lane_on(int lane) { return lane >= 0 && (g_lanes_on.load(std::memory_order_relaxed) >> lane & 1); }
HLE(coreinit, OSSetThreadName) {
    st32(arg(c, 0) + osthread::kName, arg(c, 1));
    const std::string name = arg(c, 1) ? mem::read_cstr(arg(c, 1)) : std::string();
    if (const int prio = name.empty() ? -1000 : forced_prio(name); prio != -1000) {
        if (HostThread* ht = host_thread(arg(c, 0))) {
            LOG("[thread] \"%s\" priority %d -> %d (SCBL_THREAD_PRIO)", name.c_str(), ht->prio, prio);
            ht->forced_prio = prio;
            ht->prio = prio;  // (applies at its next schedule)
        }
    }
    uint32_t lane_mask = 0;
    if (const int lane = name.empty() ? -1 : lane_of(name, lane_mask); lane >= 0) {
        if (HostThread* ht = host_thread(arg(c, 0)); ht && ht->lane < 0) {
            LOG("[thread] \"%s\" on extra lane %d beside core %u (SCBL_LANE_THREADS)", name.c_str(), lane - int(kLane), ht->core);
            ht->lane_mask = lane_mask;
            ht->lane = lane;  // (applies at its next schedule)
        }
    }
    const int core = name.empty() ? -1 : moved_core(name);
    if (core < 0) return;
    if (HostThread* ht = host_thread(arg(c, 0)); ht && ht->core != uint32_t(core)) {
        LOG("[thread] \"%s\" moved from core %u to core %d (SCBL_THREAD_CORES)", name.c_str(), ht->core, core);
        ht->core = uint32_t(core);  // (its emulated core: applies at its next schedule, which places the host thread)
    }
    if (HostThread* ht = host_thread(arg(c, 0))) ht->moved_core = core;
}
HLE(coreinit, OSSetThreadAffinity) {
    st32(arg(c, 0) + osthread::kAffinity, arg(c, 1));
    if (HostThread* ht = host_thread(arg(c, 0)))  // applies at next schedule
        ht->core = ht->moved_core >= 0 ? uint32_t(ht->moved_core) : core_from_affinity(arg(c, 1), ht->core);
    ret(c, 1);
}
HLE(coreinit, OSGetThreadPriority) { ret(c, ld32(arg(c, 0) + osthread::kBasePrio)); }
HLE(coreinit, OSSetThreadSpecific) { st32(threads::current_thread() + osthread::kSpecific + 4 * arg(c, 0), arg(c, 1)); }
HLE(coreinit, OSGetThreadSpecific) { ret(c, ld32(threads::current_thread() + osthread::kSpecific + 4 * arg(c, 0))); }
HLE(coreinit, OSBlockThreadsOnExit) {}
HLE(coreinit, OSSetExceptionCallback) { ret(c, 0); }
// interrupts off = no rescheduling on this core
HLE(coreinit, OSDisableInterrupts) {
    int prev = t_self ? (t_self->irq_off ? 0 : 1) : 1;
    if (t_self) t_self->irq_off = 1;
    ret(c, prev);
}
HLE(coreinit, OSRestoreInterrupts) {
    int prev = t_self ? (t_self->irq_off ? 0 : 1) : 1;
    if (t_self && arg(c, 0)) {
        t_self->irq_off = 0;
        if (t_self->holds_core && t_self->cpu.preempt) ppc_preempt(c);
    }
    ret(c, prev);
}
HLE(coreinit, OSMemoryBarrier) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }


// ---------------------------------------------------------------- host objects
template <typename T>
struct ObjTable {
    std::mutex m;
    std::unordered_map<uint32_t, T*> map;  // objects are never deleted (waiters may hold them)
    // Lookups go through a lock-free cache first. The table's mutex was shared by every mutex,
    // event and message-queue call of every guest thread: when a thread holding it (often an audio
    // thread on host core 0 or 2) was preempted by the render or GL thread, the game's main thread
    // waited for it while keeping its core (OSSendMessage took 17-19% of its time in busy views).
    // Entries are only added (an object is never freed), so a reader can follow a slot without a lock.
    static constexpr uint32_t kSlots = 8192, kProbes = 32;
    struct Slot {
        std::atomic<uint32_t> key{0};
        std::atomic<T*> val{nullptr};
    };
    Slot slots[kSlots];
    static uint32_t hash(uint32_t addr) { return (addr * 0x9E3779B1u) >> 19; }  // 13 bits
    T* get(uint32_t addr) {
        if (addr) {
            for (uint32_t i = 0, h = hash(addr); i < kProbes; i++) {
                Slot& sl = slots[(h + i) & (kSlots - 1)];
                uint32_t k = sl.key.load(std::memory_order_acquire);
                if (k == addr) return sl.val.load(std::memory_order_acquire);
                if (!k) break;
            }
        }
        std::lock_guard<std::mutex> lk(m);
        T*& p = map[addr];
        if (!p) p = new T();
        cache(addr, p);
        return p;
    }
    void cache(uint32_t addr, T* p) {  // m held
        if (!addr) return;
        for (uint32_t i = 0, h = hash(addr); i < kProbes; i++) {
            Slot& sl = slots[(h + i) & (kSlots - 1)];
            uint32_t k = sl.key.load(std::memory_order_relaxed);
            if (k == addr || !k) {
                sl.val.store(p, std::memory_order_release);
                if (!k) sl.key.store(addr, std::memory_order_release);
                return;
            }
        }
    }
    void reset(uint32_t addr) {
        std::lock_guard<std::mutex> lk(m);
        T*& p = map[addr];
        p = new T();  // the old object stays allocated: a lock-free reader may still hold it
        cache(addr, p);
    }
};

// OSMutex: recursive, owned by a thread
struct HMutex {
    std::mutex m;
    std::condition_variable cv;
    const void* owner = nullptr;
    int count = 0;
    uint32_t waiters = 0;  // threads waiting for it: an unlock wakes one only if there are any (on the
                           // Switch a condition-variable signal is a kernel call even with no waiter)
};
static ObjTable<HMutex> g_mutexes;

// a mutex owner: the guest thread (Cpu::thread, the same as t_self), or for a host service thread its
// own Cpu (no thread_local read: on the Switch each one is a function call)
static inline const void* mutex_self(const Cpu* c) { return c->thread ? c->thread : (const void*)c; }
static void mutex_lock(Cpu* c, uint32_t addr) {
    HMutex* mx = g_mutexes.get(addr);
    const void* self = mutex_self(c);
    std::unique_lock<std::mutex> lk(mx->m);
    if (mx->owner == self) { mx->count++; return; }
    if (mx->owner) {
        mx->waiters++;
        park_wait(lk, mx->cv, [&] { return mx->owner == nullptr; }, W_MUTEX, addr);
        mx->waiters--;
    }
    mx->owner = self;
    mx->count = 1;
}
static bool mutex_trylock(Cpu* c, uint32_t addr) {
    HMutex* mx = g_mutexes.get(addr);
    const void* self = mutex_self(c);
    std::lock_guard<std::mutex> lk(mx->m);
    if (mx->owner == self) { mx->count++; return true; }
    if (mx->owner) return false;
    mx->owner = self;
    mx->count = 1;
    return true;
}
static void mutex_unlock(uint32_t addr) {
    HMutex* mx = g_mutexes.get(addr);
    bool wake;
    {
        std::lock_guard<std::mutex> lk(mx->m);
        if (--mx->count > 0) return;
        mx->owner = nullptr;
        mx->count = 0;
        wake = mx->waiters != 0;
    }
    if (wake) mx->cv.notify_one();
}

// Init functions reinitialize the host object in place: replacing it would strand threads already
// waiting on the old one (a waiter can get there first, or an object is re-initialized while in use)
HLE(coreinit, OSInitMutex) {
    HMutex* mx = g_mutexes.get(arg(c, 0));
    {
        std::lock_guard<std::mutex> lk(mx->m);
        mx->owner = nullptr;
        mx->count = 0;
    }
    mx->cv.notify_all();
    st32(arg(c, 0), 0x6D557458);  // "mUtX"
}
HLE(coreinit, OSLockMutex) { mutex_lock(c, arg(c, 0)); }
HLE(coreinit, OSTryLockMutex) { ret(c, mutex_trylock(c, arg(c, 0))); }
HLE(coreinit, OSUnlockMutex) { mutex_unlock(arg(c, 0)); }

// GHS C library locks
static uint32_t g_ghs_lock = 0xC0FFEE00;
HLE(coreinit, __ghsLock) { mutex_lock(c, g_ghs_lock); }
HLE(coreinit, __ghsUnlock) { mutex_unlock(g_ghs_lock); }
HLE(coreinit, __ghs_mtx_init) { /* arg: void** handle */ st32(arg(c, 0), mem::runtime_alloc(8)); }
HLE(coreinit, __ghs_mtx_dst) {}
HLE(coreinit, __ghs_mtx_lock) { mutex_lock(c, ld32(arg(c, 0))); }
HLE(coreinit, __ghs_mtx_unlock) { mutex_unlock(ld32(arg(c, 0))); }
HLE(coreinit, __ghs_flock_file) { mutex_lock(c, 0xC0FFEE10); }
HLE(coreinit, __ghs_funlock_file) { mutex_unlock(0xC0FFEE10); }
HLE(coreinit, __ghs_flock_ptr) { ret(c, mem::runtime_alloc(4)); }
HLE(coreinit, __ghs_flock_destroy) {}

// OSEvent. Like Cafe OS, a signal wakes the threads waiting at that moment (a manual-reset event:
// all of them; an auto-reset event: one, without becoming signaled); they return even if the event
// is reset before they run (the game pulses events: signal, then reset at once).
struct HEvent {
    std::mutex m;
    std::condition_variable cv;
    bool signaled = false;
    bool auto_reset = false;
    std::deque<HostThread*> waiters;
    uint32_t hostWaiters = 0;  // waiting threads that are not guest threads (not in waiters)
};
static ObjTable<HEvent> g_events;
static void wake_timed_events() {
    std::lock_guard<std::mutex> table(g_events.m);
    for (auto& [address, event] : g_events.map) {
        std::lock_guard<std::mutex> lock(event->m);
        event->cv.notify_all();
    }
}

// ---- (scbl-nx) event trace (runtime.h evtrace_start)
namespace {
struct EvRec {
    uint64_t ns;
    uint32_t thread, obj, lr;
    char kind;
};
constexpr size_t kEvCap = 1u << 20;
EvRec* g_ev = nullptr;
std::atomic<size_t> g_evN{0};
std::atomic<bool> g_evOn{false};
std::atomic<bool> g_evBusy{false};
double g_evSeconds = 0;
uint64_t ev_now_ns() {
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
void evtrace_writer() {
    host::set_thread_name("event trace");
    std::this_thread::sleep_for(std::chrono::duration<double>(g_evSeconds));
    g_evOn.store(false);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));  // (notes in flight)
    const size_t n = std::min(g_evN.load(), kEvCap);
    char path[64];
    snprintf(path, sizeof path, "logs/events_%llu.txt", (unsigned long long)(ev_now_ns() / 1000000000ull));
    if (FILE* f = fopen(path, "w")) {
        fprintf(f, "# scbl event trace: ns kind thread object lr\n");
        {
            std::lock_guard<std::mutex> lk(g_threads_mutex);
            for (auto& [g, t] : g_threads)
                fprintf(f, "T %08X %u %d %s\n", g, t->core, t->prio, threads::report_name(t).c_str());
        }
        for (size_t i = 0; i < n; i++) {
            const EvRec& r = g_ev[i];
            fprintf(f, "%llu %c %08X %08X %08X\n", (unsigned long long)r.ns, r.kind, r.thread, r.obj, r.lr);
        }
        fclose(f);
        LOG("[evtrace] %s: %zu records", path, n);
    } else
        LOG("[evtrace] cannot write %s", path);
    g_evBusy.store(false);
}
}  // namespace
namespace threads {
void evtrace_start(double seconds) {
    if (g_evBusy.exchange(true)) return;
    if (!g_ev) g_ev = new EvRec[kEvCap];
    g_evN.store(0);
    g_evSeconds = seconds > 0 ? seconds : 3;
    g_evOn.store(true);
    LOG("[evtrace] tracing events for %.1f s", g_evSeconds);
    host::start_thread(evtrace_writer, 256 << 10);
}
void evtrace_note(char kind, uint32_t obj, uint32_t lr) {
    if (__builtin_expect(!g_evOn.load(std::memory_order_relaxed), 1)) return;
    const size_t i = g_evN.fetch_add(1, std::memory_order_relaxed);
    if (i >= kEvCap) return;
    g_ev[i] = EvRec{ev_now_ns(), t_self ? t_self->guest : 0u, obj, lr, kind};
}
}  // namespace threads

static bool event_wait(uint32_t addr, const std::chrono::steady_clock::time_point* deadline, const uint64_t* simulation_deadline = nullptr) {
    HEvent* ev = g_events.get(addr);
    HostThread* t = t_self;
    std::unique_lock<std::mutex> lk(ev->m);
    if (ev->signaled) {
        if (ev->auto_reset) ev->signaled = false;
        return true;
    }
    if (!t) {  // not a guest thread
        ev->hostWaiters++;
        bool ok = park_wait(lk, ev->cv, [&] { return ev->signaled; }, W_EVENT, addr, deadline, simulation_deadline);
        ev->hostWaiters--;
        if (ok && ev->auto_reset) ev->signaled = false;
        return ok;
    }
    t->woken = false;
    ev->waiters.push_back(t);
    if (park_wait(lk, ev->cv, [&] { return t->woken; }, W_EVENT, addr, deadline, simulation_deadline)) return true;
    for (auto it = ev->waiters.begin(); it != ev->waiters.end(); ++it)  // timed out
        if (*it == t) { ev->waiters.erase(it); break; }
    return false;
}

HLE(coreinit, OSInitEvent) {
    uint32_t e = arg(c, 0);
    if (g_trace_msg) LOG("[evt] init %08X signaled=%u auto=%u lr=%08X", e, arg(c, 1), arg(c, 2), c->lr);
    HEvent* ev = g_events.get(e);
    {
        std::lock_guard<std::mutex> lk(ev->m);
        ev->signaled = arg(c, 1) != 0;
        ev->auto_reset = arg(c, 2) != 0;  // OS_EVENT_MODE_AUTO = 1
    }
    if (ev->signaled) ev->cv.notify_all();
    st32(e, 0x65566E54);              // "eVnT"
}
HLE(coreinit, OSSignalEvent) {
    threads::evtrace_note('S', arg(c, 0), c->lr);
    if (g_trace_msg) LOG("[evt] signal %08X lr=%08X thread=%08X", arg(c, 0), c->lr, threads::current_thread());
    HEvent* ev = g_events.get(arg(c, 0));
    bool wake;  // only when a thread waits (a condition-variable signal is a kernel call on the Switch)
    {
        std::lock_guard<std::mutex> lk(ev->m);
        wake = !ev->waiters.empty() || ev->hostWaiters != 0;
        if (ev->auto_reset && !ev->waiters.empty()) {
            ev->waiters.front()->woken = true;
            ev->waiters.pop_front();
        } else {
            ev->signaled = true;
            for (HostThread* w : ev->waiters) w->woken = true;
            ev->waiters.clear();
        }
    }
    if (wake) ev->cv.notify_all();
}
HLE(coreinit, OSResetEvent) {
    if (g_trace_msg) LOG("[evt] reset %08X lr=%08X", arg(c, 0), c->lr);
    HEvent* ev = g_events.get(arg(c, 0));
    std::lock_guard<std::mutex> lk(ev->m);
    ev->signaled = false;
}
HLE(coreinit, OSWaitEvent) {
    if (g_trace_msg) LOG("[evt] wait %08X lr=%08X thread=%08X", arg(c, 0), c->lr, threads::current_thread());
    threads::evtrace_note('W', arg(c, 0), c->lr);
    event_wait(arg(c, 0), nullptr);
    threads::evtrace_note('w', arg(c, 0), c->lr);
}
HLE(coreinit, OSWaitEventWithTimeout) {
    auto deadline = std::chrono::steady_clock::now() + ticks_to_ns(arg64(c, 5));
    const auto simulation_deadline = timebase::simulation_now() + arg64(c, 5);
    threads::evtrace_note('W', arg(c, 0), c->lr);
    ret(c, event_wait(arg(c, 0), &deadline, &simulation_deadline));
    threads::evtrace_note('w', arg(c, 0), c->lr);
}

// OSMessageQueue: messages are 16 bytes
// OSMessageQueue. Receivers wait on notEmpty, senders on notFull, and a call wakes one thread of the
// other side only when one is waiting: each send used to wake every waiter of both kinds (a kernel
// call per waiter, then all of them taking the queue's mutex again).
// The messages sit in a ring of the queue's capacity, allocated at OSInitMessageQueue: the std::deque
// before it allocated or freed a block every 32 messages, and malloc's lock is shared with Mesa's
// threads (~800 sends a frame on the main thread).
struct MsgRing {
    using Msg = std::array<uint32_t, 4>;
    std::vector<Msg> slots;
    uint32_t head = 0, count = 0;
    void reset(uint32_t capacity) {
        slots.assign(std::min<uint32_t>(capacity, 1u << 16), Msg{});
        head = count = 0;
    }
    uint32_t size() const { return count; }
    bool empty() const { return count == 0; }
    bool full() const { return count >= slots.size(); }
    const Msg& at(uint32_t i) const { return slots[(head + i) % slots.size()]; }
    const Msg& front() const { return slots[head]; }
    void push_back(const Msg& m) { slots[(head + count++) % slots.size()] = m; }
    void push_front(const Msg& m) {
        head = (head + uint32_t(slots.size()) - 1) % slots.size();
        slots[head] = m;
        count++;
    }
    void pop_front() {
        head = (head + 1) % slots.size();
        count--;
    }
    void clear() { head = count = 0; }
};
struct HQueue {
    std::mutex m;
    std::condition_variable notEmpty, notFull;
    uint32_t receivers = 0, senders = 0;  // threads waiting (m held)
    bool receiverWoken = false;  // a wake is on its way to a receiver: further sends need none
    bool wakeDeferred = false;   // in g_deferred_wakes: the next flush wakes a receiver
    MsgRing msgs;
    uint32_t capacity = 0;
};
static ObjTable<HQueue> g_queues;

// A queue's mutex is held for a few instructions at a time: a thread that finds it taken spins a
// little before sleeping in the kernel (on the Switch a contended lock and its hand-over are two
// kernel calls, and the main thread waits through them holding its core).
static inline void cpu_relax() {
#if defined(__aarch64__)
    asm volatile("yield");
#elif defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#endif
}
static bool lock_spinning(std::mutex& m) {  // true: it was taken (contended)
    if (m.try_lock()) return false;
    for (int i = 0; i < 256; i++) {
        cpu_relax();
        if (m.try_lock()) return true;
    }
    m.lock();
    return true;
}


// Deferred receiver wakes (WWHD_DEFER_WAKES, on unless =0). The game's main thread sends ~800
// messages a frame, mostly to the sound thread, which handles each and sleeps again: every send
// paid a kernel call to wake it (~20% of the main thread's time on the Switch). A send to a queue
// with a sleeping receiver now only marks the queue; the scheduler tick (every 0.5 ms, cores 0/2)
// and any thread about to block deliver one wake for everything queued meanwhile. A queue half
// full is woken at once, so it never fills because of the delay.
static const bool g_defer_wakes = [] {
    const char* e = getenv("WWHD_DEFER_WAKES");
    return !(e && *e == '0');
}();
static std::mutex g_deferred_mutex;
static std::vector<HQueue*> g_deferred_wakes = [] {
    std::vector<HQueue*> v;
    v.reserve(256);
    return v;
}();
static std::atomic<bool> g_deferred_any{false};
static void flush_deferred_wakes() {
    if (!g_deferred_any.load(std::memory_order_acquire)) return;
    // taken off the list in place: swapping the vector out left the senders an empty one, which the
    // main thread's next deferred send allocated again (malloc ~2,000 times a second)
    for (bool more = true; more;) {
        HQueue* list[32];
        size_t n = 0;
        {
            lock_spinning(g_deferred_mutex);
            std::lock_guard<std::mutex> lk(g_deferred_mutex, std::adopt_lock);
            while (n < 32 && !g_deferred_wakes.empty()) {
                list[n++] = g_deferred_wakes.back();
                g_deferred_wakes.pop_back();
            }
            more = !g_deferred_wakes.empty();
            if (!more) g_deferred_any.store(false, std::memory_order_release);
        }
        for (size_t i = 0; i < n; i++) {
            HQueue* q = list[i];
            bool wake;
            {
                lock_spinning(q->m);
                std::lock_guard<std::mutex> lk(q->m, std::adopt_lock);
                wake = q->wakeDeferred && q->receivers != 0 && !q->receiverWoken;
                q->wakeDeferred = false;
                if (wake) q->receiverWoken = true;
            }
            if (wake) q->notEmpty.notify_one();
        }
    }
}

HLE(coreinit, OSInitMessageQueue) {
    uint32_t q = arg(c, 0);
    if (g_trace_msg) LOG("[msg] init q=%08X count=%u", q, arg(c, 2));
    HQueue* hq = g_queues.get(q);
    {
        std::lock_guard<std::mutex> lk(hq->m);
        hq->capacity = arg(c, 2);
        hq->msgs.reset(hq->capacity);
        hq->receiverWoken = false;
    }
    hq->notEmpty.notify_all();
    hq->notFull.notify_all();
    st32(q, 0x6D536751);  // "mSgQ"
}
HLE(coreinit, OSSendMessage) {
    HQueue* q = g_queues.get(arg(c, 0));
    uint32_t m = arg(c, 1), flags = arg(c, 2);
    std::array<uint32_t, 4> msg{ld32(m), ld32(m + 4), ld32(m + 8), ld32(m + 12)};
    if (g_trace_msg) LOG("[msg] send q=%08X msg=%08X %08X flags=%X lr=%08X", arg(c, 0), msg[0], msg[1], flags, c->lr);
    const bool stats = c->main_thread;
    if (stats) add_stat(g_send_stats.sends, 1);
    bool wake;
    {
        const uint64_t lockStart = stats ? mono_ns() : 0;
        const bool contended = lock_spinning(q->m);
        std::unique_lock<std::mutex> lk(q->m, std::adopt_lock);
        const bool profiled = mainprof::on(c);  // (upstream's main-thread profile)
        if (profiled) mainprof::bump(mainprof::g_sends);
        if (stats && contended) {
            add_stat(g_send_stats.contended, 1);
            add_stat(g_send_stats.contendedNs, mono_ns() - lockStart);
        }
        if (q->msgs.full()) {
            if (!(flags & 1)) {
                if (stats) add_stat(g_send_stats.dropped, 1);
                if (g_trace_msg)
                    LOG("[msg] full q=%08X: not sent (thread \"%s\" prio %d, caller %08X)", arg(c, 0),
                        t_self ? mem::read_cstr(ld32(t_self->guest + osthread::kName)).c_str() : "?",
                        t_self ? t_self->prio : -1, ld32(c->r[1] + 0x1C));
                ret(c, 0);
                return;
            }
            const uint64_t fullStart = stats || profiled ? mono_ns() : 0;
            q->senders++;
            park_wait(lk, q->notFull, [&] { return !q->msgs.full(); }, W_MSG_SEND, arg(c, 0));
            q->senders--;
            if (profiled) {
                mainprof::bump(mainprof::g_send_full);
                mainprof::bump(mainprof::g_send_full_ns, mono_ns() - fullStart);
            }
            if (stats) {
                add_stat(g_send_stats.full, 1);
                add_stat(g_send_stats.fullNs, mono_ns() - fullStart);
            }
        }
        if (flags & 2) q->msgs.push_front(msg); else q->msgs.push_back(msg);  // OS_MESSAGE_FLAG_HIGH_PRIORITY
        // the game's main thread sends ~800 messages a frame, mostly to the sound thread
        wake = q->receivers != 0 && !q->receiverWoken;
        // (the scheduler tick that delivers them runs only with the emulated-core scheduler)
        if (wake && g_defer_wakes && g_sched_on && q->msgs.size() < std::max<uint32_t>(1, q->capacity / 2)) {
            wake = false;
            if (stats) add_stat(g_send_stats.deferred, 1);
            if (!q->wakeDeferred) {
                q->wakeDeferred = true;
                lock_spinning(g_deferred_mutex);
                std::lock_guard<std::mutex> dl(g_deferred_mutex, std::adopt_lock);
                g_deferred_wakes.push_back(q);
                g_deferred_any.store(true, std::memory_order_release);
            }
        }
        if (wake) q->receiverWoken = true;
    }
    if (wake) {
        const uint64_t wakeStart = stats ? mono_ns() : 0;
        q->notEmpty.notify_one();
        if (stats) {
            add_stat(g_send_stats.wakes, 1);
            add_stat(g_send_stats.wakeNs, mono_ns() - wakeStart);
        }
    }
    ret(c, 1);
}
HLE(coreinit, OSReceiveMessage) {
    HQueue* q = g_queues.get(arg(c, 0));
    uint32_t m = arg(c, 1), flags = arg(c, 2);
    std::array<uint32_t, 4> msg;
    if (g_trace_msg)
        LOG("[msg] recv q=%08X flags=%X lr=%08X thread=%08X \"%s\" prio %d", arg(c, 0), flags, c->lr,
            threads::current_thread(), t_self ? mem::read_cstr(ld32(t_self->guest + osthread::kName)).c_str() : "?",
            t_self ? t_self->prio : -1);
    bool wake, passOn;
    {
        lock_spinning(q->m);
        std::unique_lock<std::mutex> lk(q->m, std::adopt_lock);
        if (q->msgs.empty()) {
            if (!(flags & 1)) { ret(c, 0); return; }
            q->receivers++;
            // each check (under the mutex, also after every wake) takes the pending wake: a receiver that
            // finds the queue empty again and sleeps leaves no wake marked, so the next send wakes it
            park_wait(lk, q->notEmpty, [&] { q->receiverWoken = false; return !q->msgs.empty(); }, W_MSG_RECV, arg(c, 0));
            q->receivers--;
        }
        msg = q->msgs.front();
        q->msgs.pop_front();
        wake = q->senders != 0;
        // more messages and another receiver asleep: pass the wake on
        passOn = !q->msgs.empty() && q->receivers != 0 && !q->receiverWoken;
        if (passOn) q->receiverWoken = true;
    }
    if (wake) q->notFull.notify_one();
    if (passOn) q->notEmpty.notify_one();
    for (int i = 0; i < 4; i++) st32(m + 4 * i, msg[i]);
    ret(c, 1);
}

// OSThreadQueue / OSSleepThread: sleepers wait on a condition keyed by the queue; a wakeup sets the
// token of every thread sleeping at that moment
struct HSleep {
    std::mutex m;
    std::condition_variable cv;
    std::vector<HostThread*> waiters;
    uint64_t gen = 0;  // for sleepers that are not guest threads
    uint32_t hostSleepers = 0;  // those sleepers (a wakeup signals the condition only if anyone sleeps)
};
static ObjTable<HSleep> g_sleepq;
HLE(coreinit, OSInitThreadQueue) { g_sleepq.get(arg(c, 0)); }  // sleepers (if any) keep waiting for a wakeup
HLE(coreinit, OSSleepThread) {
    HSleep* q = g_sleepq.get(arg(c, 0));
    std::unique_lock<std::mutex> lk(q->m);
    HostThread* t = t_self;
    if (!t) {
        uint64_t g = q->gen;
        q->hostSleepers++;
        park_wait(lk, q->cv, [&] { return q->gen != g; }, W_SLEEPQ, arg(c, 0));
        q->hostSleepers--;
        return;
    }
    t->woken = false;
    q->waiters.push_back(t);
    park_wait(lk, q->cv, [&] { return t->woken; }, W_SLEEPQ, arg(c, 0));
}
void os_wakeup_thread_queue(uint32_t queue) {
    HSleep* q = g_sleepq.get(queue);
    bool wake;
    {
        std::lock_guard<std::mutex> lk(q->m);
        wake = !q->waiters.empty() || q->hostSleepers != 0;
        q->gen++;
        for (HostThread* t : q->waiters) t->woken = true;
        q->waiters.clear();
    }
    if (wake) q->cv.notify_all();
}

// OSRendezvous: one arrival flag per core (rendezvous.h). A waiter marks the core it runs on (the
// core OSGetCoreId reports) and waits until every core in its mask has arrived. WWHD's sound
// start-up depends on it: the main thread (core 1) starts a thread on core 0 and waits with mask 1
// until that thread has finished its set-up; the started thread waits with mask 3.
// WWHD_TRACE_RDV=1 logs every wait (caller core, mask, arrived cores, time waited).
struct HRendezvous {
    std::mutex m;
    std::condition_variable cv;
    threads::RendezvousCores cores;
};
static ObjTable<HRendezvous> g_rdv;
static const bool g_trace_rdv = getenv("WWHD_TRACE_RDV") != nullptr;
HLE(coreinit, OSInitRendezvous) {
    HRendezvous* r = g_rdv.get(arg(c, 0));
    std::lock_guard<std::mutex> lk(r->m);
    r->cores.reset();
}
// timeout_ns < 0: no timeout. False on timeout (the caller's core stays marked, as on Cafe OS).
static bool rendezvous_wait(Cpu* c, uint32_t addr, uint32_t mask, int64_t timeout_ns) {
    HRendezvous* r = g_rdv.get(addr);
    const uint32_t core = t_self ? t_self->core : 1u;  // as OSGetCoreId
    const auto t0 = std::chrono::steady_clock::now();
    std::unique_lock<std::mutex> lk(r->m);
    if (g_trace_rdv) LOG("[rdv] wait %08X core %u mask %X arrived %X lr %08X", addr, core, mask, r->cores.arrived, c->lr);
    r->cores.arrive(core);
    r->cv.notify_all();
    auto done = [&] { return r->cores.complete(mask); };
    bool ok;
    if (timeout_ns < 0) ok = park_wait(lk, r->cv, done, W_RDV, addr);
    else {
        const auto deadline = t0 + std::chrono::nanoseconds(timeout_ns);
        const uint64_t simulation_deadline =
            timebase::simulation_now() + (uint64_t)((unsigned __int128)timeout_ns * timebase::kTicksPerSec / 1000000000ull);
        ok = park_wait(lk, r->cv, done, W_RDV, addr, &deadline, &simulation_deadline);
    }
    if (g_trace_rdv)
        LOG("[rdv] %s %08X core %u mask %X arrived %X after %.3f ms lr %08X", ok ? "pass" : "timeout", addr, core, mask, r->cores.arrived,
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), c->lr);
    return ok;
}
HLE(coreinit, OSWaitRendezvous) {
    rendezvous_wait(c, arg(c, 0), arg(c, 1), -1);
    ret(c, 1);
}
// OSWaitRendezvousWithTimeout(rendezvous, coreMask, OSTimeNanoseconds timeout); -1 waits forever
HLE(coreinit, OSWaitRendezvousWithTimeout) {
    const int64_t timeout = (int64_t)arg64(c, 5);
    ret(c, rendezvous_wait(c, arg(c, 0), arg(c, 1), timeout == -1 ? -1 : std::max<int64_t>(timeout, 0)) ? 1 : 0);
}

// ---------------------------------------------------------------- alarms
// One host thread fires all alarms and runs their guest callbacks.
struct Alarm {
    uint32_t core;
    uint32_t guest;
    uint64_t when;
    uint64_t period;
    uint32_t callback;
    uint64_t serial;
};
static std::mutex g_alarm_mutex;
static std::condition_variable g_alarm_cv;
static std::multimap<uint64_t, Alarm> g_alarm_queue;
static std::unordered_map<uint32_t, uint64_t> g_alarm_serial;  // alarm -> active serial (0 = cancelled)
static uint64_t g_next_serial = 1;
static bool g_alarm_thread_started = false;

void timebase::set_clock_rate(unsigned rate) {
    if (game_clock::rate() == rate) return;
    game_clock::set_rate(rate);
    // Wake existing alarms so their real deadlines follow the new rate.
    {
        std::lock_guard<std::mutex> lock(g_alarm_mutex);
        g_alarm_cv.notify_all();
    }
    wake_timed_events();
    g_tick.notify();
}


static void alarm_thread() {
    Cpu* c = threads::make_service_cpu("alarm", 0x20000);
    host::set_thread_name("alarm");
    std::unique_lock<std::mutex> lk(g_alarm_mutex);
    for (;;) {
        if (g_alarm_queue.empty()) { g_alarm_cv.wait(lk); continue; }
        auto it = g_alarm_queue.begin();
        // Cancelled/replaced deadlines are not pending guest waits. Do not keep
        // the scheduler polling until a stale deadline that can never fire.
        if (g_alarm_serial[it->second.guest] != it->second.serial) {
            g_alarm_queue.erase(it);
            continue;
        }
        uint64_t now = timebase::simulation_now();
        if (it->first > now) {
            threads::SchedulerTick::TimedWait timed(g_tick);
            g_alarm_cv.wait_for(lk, ticks_to_ns(it->first - now) / game_clock::rate());
            continue;
        }
        // busy from here: the alarm queue changes and the callback runs (a save state waits for it)
        lk.unlock();
        threads::service_begin();
        lk.lock();
        it = g_alarm_queue.begin();
        if (it == g_alarm_queue.end() || it->first > timebase::simulation_now()) {  // changed meanwhile (save state loaded)
            threads::service_end();
            continue;
        }
        Alarm a = it->second;
        g_alarm_queue.erase(it);
        if (g_alarm_serial[a.guest] != a.serial) { threads::service_end(); continue; }  // cancelled or re-armed
        if (a.period) {
            a.when += a.period;
            if (a.when < now) a.when = now + a.period;
            g_alarm_queue.emplace(a.when, a);
        } else {
            g_alarm_serial[a.guest] = 0;
        }
        lk.unlock();
        threads::set_service_core(a.core);
        bool took = threads::ensure_core();
        guest_call(c, a.callback, {a.guest, 0});
        if (took) threads::release_core();
        threads::service_end();
        lk.lock();
    }
}

static void arm_alarm(uint32_t alarm, uint64_t when, uint64_t period, uint32_t cb) {
    std::lock_guard<std::mutex> lk(g_alarm_mutex);
    if (!g_alarm_thread_started) {
        g_alarm_thread_started = true;
        host::start_thread(alarm_thread, 4 << 20);
    }
    uint64_t s = g_next_serial++;
    g_alarm_serial[alarm] = s;
    g_alarm_queue.emplace(when, Alarm{t_self ? t_self->core : 1u, alarm, when, period, cb, s});
    g_alarm_cv.notify_all();
    g_tick.notify();
}

// OSAlarm layout (Cemu): +0x04 name, +0x0C callback, +0x10 tag, +0x18 nextFire, +0x28 period, +0x30 tick, +0x38 userData
HLE(coreinit, OSCreateAlarm) {
    memset(mem::ptr(arg(c, 0)), 0, 0x58);
    st32(arg(c, 0), 0x614C724D);  // "aLrM"
}
HLE(coreinit, OSSetAlarm) {
    uint32_t alarm = arg(c, 0), cb = c->r[7];
    uint64_t delay = arg64(c, 5);
    st32(alarm + 0x0C, cb);
    arm_alarm(alarm, timebase::simulation_now() + delay, 0, cb);
    ret(c, 1);
}
HLE(coreinit, OSSetPeriodicAlarm) {
    uint32_t alarm = arg(c, 0), cb = c->r[9];
    // the start is an OSTime (the game passes OSGetTime() + ..., JUTXfb 028A22D8)
    uint64_t start = timebase::to_host(os_time::to_guest(arg64(c, 5))), period = arg64(c, 7);
    st32(alarm + 0x0C, cb);
    uint64_t now = timebase::simulation_now();
    uint64_t when = start;
    if (when < now && period) when += ((now - start) / period + 1) * period;
    arm_alarm(alarm, when, period, cb);
    ret(c, 1);
}
HLE(coreinit, OSCancelAlarm) {
    std::lock_guard<std::mutex> lk(g_alarm_mutex);
    g_alarm_serial[arg(c, 0)] = 0;
    g_alarm_cv.notify_all();
    g_tick.notify();
    ret(c, 1);
}
HLE(coreinit, OSSetAlarmUserData) { st32(arg(c, 0) + 0x38, arg(c, 1)); }
HLE(coreinit, OSGetAlarmUserData) { ret(c, ld32(arg(c, 0) + 0x38)); }

// ---------------------------------------------------------------- time API
// OSGetTime is the calendar clock (os_time.h): the guest timebase plus a bias (os_time::start_bias), as on the
// console (and Cemu), where OSGetSystemTime/OSGetTick/mftb count from the start. Earlier builds
// returned the time since the start here and showed the host's current date for every
// OSTicksToCalendarTime, so every Quest Log showed "now" (#322).
namespace os_time {
static std::atomic<int64_t> g_bias{0};
static std::once_flag g_bias_once;
static void init_bias() {
    std::call_once(g_bias_once, [] {
        const char* why = nullptr;
        g_bias = start_bias(getenv("WWHD_OS_TIME"), fixed_seed::enabled(), host_now(), timebase::guest_now(), &why);
        if (why) LOG("[time] %s", why);
        const Calendar t = to_calendar(g_bias.load() + (int64_t)timebase::guest_now());
        LOG("[time] calendar clock (OSGetTime): %04d-%02d-%02d %02d:%02d:%02d (%s)", t.year, t.mon + 1, t.mday, t.hour, t.min,
            t.sec, getenv("WWHD_OS_TIME") && *getenv("WWHD_OS_TIME") ? "WWHD_OS_TIME" : fixed_seed::enabled() ? "fixed: WWHD_TEST_FIXED_SEED" : "host clock");
    });
}
int64_t bias() {
    init_bias();
    return g_bias.load(std::memory_order_relaxed);
}
void set_bias(int64_t b) {
    init_bias();
    const int64_t before = g_bias.exchange(b, std::memory_order_relaxed);
    if (b != before) LOG("[time] save state: the calendar clock continues %+.0f s from this run's", double(b - before) / kTicksPerSec);
}
uint64_t now() { return timebase::guest_now() + (uint64_t)bias(); }
uint64_t to_guest(uint64_t os_ticks) {
    // a time from OSGetSystemTime (far below the bias) is already guest time
    return os_ticks >= (uint64_t)bias() ? os_ticks - (uint64_t)bias() : os_ticks;
}
}  // namespace os_time

HLE(coreinit, OSGetTime) { ret64(c, os_time::now()); }
HLE(coreinit, OSGetSystemTime) { ret64(c, timebase::guest_now()); }
HLE(coreinit, OSGetTick) { ret(c, (uint32_t)timebase::guest_now()); }

HLE(coreinit, OSTicksToCalendarTime) {
    // OSCalendarTime: sec, min, hour, mday, mon, year, wday, yday, msec, usec (int32 each)
    const int64_t ticks = (int64_t)arg64(c, 3);
    const uint32_t out = arg(c, 2);
    const os_time::Calendar t = os_time::to_calendar(ticks);
    const int32_t v[10] = {t.sec, t.min, t.hour, t.mday, t.mon, t.year, t.wday, t.yday, t.msec, t.usec};
    for (int i = 0; i < 10; i++) st32(out + 4 * i, (uint32_t)v[i]);
}

// ---------------------------------------------------------------- save states

namespace threads {
uint32_t diagnostic_count() {
    std::lock_guard<std::mutex> lock(g_threads_mutex);
    return uint32_t(g_threads.size());
}
static std::string thread_name(HostThread* t) {
    uint32_t n = ld32(t->guest + osthread::kName);
    std::string s = n >= 0x10000 ? mem::read_cstr(n) : "";
    char buf[32];
    snprintf(buf, sizeof buf, "%08X", t->guest);
    return (s.empty() ? std::string("?") : s) + "@" + buf;
}

bool quiesce(int timeout_ms, std::string& busy, int entry_mode, int entry_after_ms) {
    HostThread* me = t_self;
    legacy_freeze_attempts.emplace_back();
    {
        std::lock_guard<std::mutex> l(g_frz_m);
        auto&claim=legacy_freeze_attempts.back();
        if(g_frozen||!g_freeze_ownership.claim(detail::FreezeKind::Legacy,freeze_owner_tag(),claim)){
            busy="another freeze already owns the requester";return false;
        }
        g_frozen = true;g_freeze_success=false;
        g_frz_owner = me;
    }
    if (me) me->wst.store(kRequester);
    block_begin();  // the other threads on our core can run to their waits
    auto start = std::chrono::steady_clock::now();
    auto end = start + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        if (entry_mode && std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(entry_after_ms)) {
            g_entry_parks = entry_mode;
            for (uint32_t k = 0; k < kScheds; k++) {  // running threads look at their next function entry
                std::lock_guard<std::mutex> lk(g_sched[k].m);
                if (g_sched[k].owner) g_sched[k].owner->cpu.preempt = 1;
            }
        }
        busy.clear();
        {
            std::lock_guard<std::mutex> lk(g_threads_mutex);
            for (auto& [g, t] : g_threads) {
                if (t == me || !t->started || t->exited) continue;
                if (t->wst.load() != kParked) {
                    char buf[64];
                    snprintf(buf, sizeof buf, "(lr %08X)", t->cpu.lr);
                    busy += " " + thread_name(t) + buf;
                }
            }
        }
        if (busy.empty()) { g_entry_parks = 0;std::lock_guard lock(g_frz_m);g_freeze_success=g_freeze_ownership.current(legacy_freeze_attempts.back());return g_freeze_success; }
        if (std::chrono::steady_clock::now() > end) { g_entry_parks = 0; return false; }
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
}

void thaw() {
    if(legacy_freeze_attempts.empty())return;
    const auto claim=legacy_freeze_attempts.back();legacy_freeze_attempts.pop_back();
    if(!claim.epoch)return; // a rejected nested/conflicting attempt owns nothing
    {
        std::lock_guard<std::mutex> l(g_frz_m);
        if(!g_freeze_ownership.release(claim))return;
        g_entry_parks = 0;g_frozen = false;g_freeze_success=false;
        g_frz_owner = nullptr;
    }
    g_frz_cv.notify_all();
    HostThread* me = t_self;
    block_end();
    if (me) me->wst.store(kRunning);
}

namespace {
struct ParkedThread {
 uint32_t guest;HostThread*thread;bool initialized,started,exited;int state;
 bool operator==(const ParkedThread&)const=default;
};
std::vector<ParkedThread> parked_set(HostThread*owner,bool&parked){
 std::vector<ParkedThread>result;parked=true;
 for(const auto&[guest,t]:g_threads){
  const bool initialized=t->initialized.load(std::memory_order_acquire),started=t->started.load(),exited=t->exited.load();const int state=t->wst.load();
  if(!initialized)parked=false;
  if(t!=owner&&started&&!exited&&state!=kParked)parked=false;
  result.push_back({guest,t,initialized,started,exited,t==owner?kRequester:state});
 }
 std::sort(result.begin(),result.end(),[](const auto&a,const auto&b){return a.guest<b.guest;});return result;
}
bool owns_core(HostThread*t,uint32_t core){
 if(!g_sched_on||core>=3||!t->holds_core||t->held_core!=core||t->core!=core||t->cpu.core!=core)return false;
 std::lock_guard lock(g_sched[core].m);return g_sched[core].owner==t;
}
// True only while this host owns the real registry lock in a borrowed read window.
thread_local bool borrowed_registry_held=false;
struct NativeFreezeState {
 HostThread*owner=nullptr;Cpu*cpu=nullptr;story_native_event_game_thread::Ticket ticket{};
 detail::FreezeClaim claim{};uint32_t core=0;int previous_state=kRunning;bool active=false;
 std::thread::id host=std::this_thread::get_id();
 std::unique_lock<std::mutex>registry;
 std::vector<ParkedThread>set;
 bool current(const Cpu*c)const{
  if(!active||host!=std::this_thread::get_id()||t_self!=owner||t_cpu!=cpu||c!=cpu||cpu->thread!=owner||!registry.owns_lock()||owner->wst.load()!=kRequester||!story_native_event_game_thread::verify(cpu,ticket)||!owns_core(owner,core))return false;
  std::lock_guard freeze(g_frz_m);
  if(!g_frozen||g_frz_owner!=owner||!g_freeze_success||!g_freeze_ownership.current(claim)||g_entry_parks.load())return false;
  bool parked=false;return parked_set(owner,parked)==set&&parked;
 }
 void release(){
  if(!active)return;if(host!=std::this_thread::get_id()||t_self!=owner||t_cpu!=cpu)std::terminate();
  // Regain the original core before opening gates, including every timeout.
  core_acquire(owner);
  if(registry.owns_lock())registry.unlock();
  {std::lock_guard freeze(g_frz_m);if(!g_freeze_ownership.release(claim))std::terminate();g_frozen=false;g_frz_owner=nullptr;g_freeze_success=false;g_entry_parks=0;}
  active=false;owner->wst.store(previous_state);g_frz_cv.notify_all();
 }
 ~NativeFreezeState(){release();}
};
}
struct BorrowedNativeReadState {
 HostThread*owner;Cpu*cpu;story_native_event_game_thread::Ticket ticket;detail::FreezeClaim claim;
 std::thread::id host=std::this_thread::get_id();std::unique_lock<std::mutex>registry;
 std::vector<ParkedThread>set;bool active=false;
 bool current(const Cpu*c)const{
  if(!active||host!=std::this_thread::get_id()||!borrowed_registry_held||!registry.owns_lock()||t_self!=owner||t_cpu!=cpu||c!=cpu||cpu->thread!=owner||!story_native_event_game_thread::verify(cpu,ticket)||legacy_freeze_attempts.empty()||legacy_freeze_attempts.back()!=claim)return false;
  std::lock_guard freeze(g_frz_m);bool parked=false;return g_frozen&&g_frz_owner==owner&&g_freeze_success&&g_freeze_ownership.current(claim)&&owner->wst.load()==kRequester&&!g_entry_parks.load()&&parked_set(owner,parked)==set&&parked;
 }
 void release(){if(!active)return;if(host!=std::this_thread::get_id())std::terminate();active=false;borrowed_registry_held=false;registry.unlock();}
 ~BorrowedNativeReadState(){release();}
};
class NativeQuiescenceIssuer {
public:
 static std::optional<NativeQuiescence>borrow(Cpu*c,story_native_event_game_thread::Ticket ticket,const QuiescenceWitness&w,std::string&why){
  why.clear();HostThread*me=t_self;uint32_t bottom=0,top=0;
  if(borrowed_registry_held||current_thread_holds_native_quiescence()||!c||!me||t_cpu!=c||c!=&me->cpu||c->thread!=me||me->service||!me->initialized.load(std::memory_order_acquire)||!me->started.load()||me->exited.load()||me->wst.load()!=kRequester||me->irq_off||!story_native_event_game_thread::verify(c,ticket)||!current_stack_bounds(c,bottom,top)){why="borrowed legacy requester";return {};}
  if(story_native_stage_owner::current_thread_holds_lifetime_pin()){why="Stage lifetime pin held before borrowed read";return {};}
  if(!w.current(c)){why="not current legacy park";return {};}
  try{
   auto state=std::make_shared<BorrowedNativeReadState>();state->owner=me;state->cpu=c;state->ticket=ticket;state->claim=legacy_freeze_attempts.back();state->registry=std::unique_lock<std::mutex>(g_threads_mutex);bool parked=false;state->set=parked_set(me,parked);if(!parked){why="legacy registry not parked";return {};}
   borrowed_registry_held=true;state->active=true;if(!w.current(c)||!state->current(c)){why="legacy park changed";return {};}
   return NativeQuiescence([state](const Cpu*p){return state->current(p);},[state]{state->release();},true);
  }catch(...){why="borrowed legacy capture failed";return {};}
 }

 static std::optional<NativeQuiescence> acquire(Cpu*c,story_native_event_game_thread::Ticket ticket,int timeout_ms,std::string&why){
  why.clear();HostThread*me=t_self;uint32_t bottom=0,top=0;
  if(timeout_ms<1||timeout_ms>250||!c||!me||t_cpu!=c||c!=&me->cpu||c->thread!=me||me->service||!me->initialized.load(std::memory_order_acquire)||!me->started.load()||me->exited.load()||me->wst.load()!=kRunning||me->irq_off||!story_native_event_game_thread::verify(c,ticket)||!current_stack_bounds(c,bottom,top)||!owns_core(me,me->core)){why="native requester";return {};}
  if(story_native_stage_owner::current_thread_holds_lifetime_pin()){why="Stage lifetime pin held before native freeze";return {};}
  const Cpu saved=*c;auto state=std::make_shared<NativeFreezeState>();state->owner=me;state->cpu=c;state->ticket=ticket;state->core=me->core;state->previous_state=me->wst.load();
  {std::lock_guard freeze(g_frz_m);if(g_frozen||g_entry_parks.load()||!g_freeze_ownership.claim(detail::FreezeKind::Native,me,state->claim)){why="freeze already owned";return {};}g_frozen=true;g_frz_owner=me;g_freeze_success=false;state->active=true;}
  me->wst.store(kRequester);core_release(me);
  const auto start=std::chrono::steady_clock::now();const auto deadline=start+std::chrono::milliseconds(timeout_ms);
  try{for(;;){
   std::unique_lock registry(g_threads_mutex);bool parked=false;auto set=parked_set(me,parked);
   if(parked){
    state->registry=std::move(registry);state->set=std::move(set);
    {std::lock_guard freeze(g_frz_m);if(!g_freeze_ownership.current(state->claim)){why="freeze revoked";break;}g_freeze_success=true;g_entry_parks=0;}
    core_acquire(me);
    if(std::memcmp(c,&saved,sizeof(Cpu))||!state->current(c)){why="requester changed";break;}
    return NativeQuiescence([state](const Cpu*cpu){return state->current(cpu);},[state]{state->release();});
   }
   registry.unlock();const auto now=std::chrono::steady_clock::now();
   if(now>=deadline){why="guest threads not parked";break;}
   if(now-start>=std::chrono::milliseconds(std::min(10,timeout_ms/2))){g_entry_parks=1;for(int k=0;k<3;++k){std::lock_guard<std::mutex> lk(g_sched[k].m);if(g_sched[k].owner)g_sched[k].owner->cpu.preempt=1;}}  // (this fork: Cpu::preempt)
   std::this_thread::sleep_for(std::chrono::microseconds(200));
  }}catch(...){why="quiescence capture failed";}
  state->release();std::memcpy(c,&saved,sizeof(Cpu));return {};
 }
 static std::optional<QuiescenceWitness> legacy(Cpu*c){
  HostThread*me=t_self;const auto host=std::this_thread::get_id();if(!c||!me||t_cpu!=c||c!=&me->cpu||c->thread!=me||legacy_freeze_attempts.empty())return {};
  const auto claim=legacy_freeze_attempts.back();
  const auto owns=[me,claim]{return claim.kind==detail::FreezeKind::Legacy&&g_frozen&&g_frz_owner==me&&g_freeze_success&&g_freeze_ownership.current(claim)&&me->wst.load()==kRequester;};
  {std::lock_guard freeze(g_frz_m);if(!owns())return {};}
  std::unique_lock registry(g_threads_mutex,std::defer_lock);if(!borrowed_registry_held)registry.lock();bool parked=false;const auto set=parked_set(me,parked);if(!parked)return {};
  return QuiescenceWitness([c,me,host,claim,set](const Cpu*cpu){
   if(host!=std::this_thread::get_id()||cpu!=c||t_cpu!=c||t_self!=me||c->thread!=me||legacy_freeze_attempts.empty()||legacy_freeze_attempts.back()!=claim)return false;
   {std::lock_guard freeze(g_frz_m);if(!g_frozen||g_frz_owner!=me||!g_freeze_success||!g_freeze_ownership.current(claim)||me->wst.load()!=kRequester)return false;}
   std::unique_lock registry(g_threads_mutex,std::defer_lock);if(!borrowed_registry_held)registry.lock();std::lock_guard freeze(g_frz_m);bool parked=false;
   return g_frozen&&g_frz_owner==me&&g_freeze_success&&g_freeze_ownership.current(claim)&&parked_set(me,parked)==set&&parked;
  });
 }
};
std::optional<NativeQuiescence>try_native_quiescence(Cpu*c,story_native_event_game_thread::Ticket ticket,int timeout_ms,std::string&why){return NativeQuiescenceIssuer::acquire(c,ticket,timeout_ms,why);}
std::optional<NativeQuiescence>borrow_native_read_quiescence(Cpu*c,story_native_event_game_thread::Ticket t,const QuiescenceWitness&w,std::string&why){return NativeQuiescenceIssuer::borrow(c,t,w,why);}
std::optional<QuiescenceWitness>current_quiescence(Cpu*c){return NativeQuiescenceIssuer::legacy(c);}

}  // namespace threads

namespace {
struct ThreadRec {
    uint32_t guest;
    uint8_t started, exited, wst, wait_kind, woken, pad[3];
    int32_t suspend, prio, irq_off;
    uint32_t core, exit_value, entry, argc, argv, wait_obj;
    Cpu cpu;
};

// guest call chain of a parked thread: stack pointer, return address and the back chain of saved
// return addresses must be identical, so its host call stack is the same as the saved one
bool same_chain(const Cpu& cur, const Cpu& saved) {
    if (cur.r[1] != saved.r[1] || cur.lr != saved.lr) return false;
    uint32_t a = cur.r[1];
    for (int i = 0; i < 512; i++) {
        uint32_t na = ld32(a), nb = ss::snap_ld32(a);
        if (na != nb) return false;
        if (!na || na <= a || na - a > 0x100000) break;
        if (ld32(na + 4) != ss::snap_ld32(na + 4)) return false;
        a = na;
    }
    return true;
}

uint32_t owner_guest(const void* o, bool& ok) {
    if (!o) return 0;
    for (auto& [g, t] : g_threads)
        if (t == o) return g;
    ok = false;  // held by a host thread that is not a guest thread
    return 0;
}
HostThread* owner_host(uint32_t g) {
    if (!g) return nullptr;
    auto it = g_threads.find(g);
    return it == g_threads.end() ? nullptr : it->second;
}

template <class T>
std::vector<std::pair<uint32_t, T*>> sorted(ObjTable<T>& t) {
    std::vector<std::pair<uint32_t, T*>> v;
    std::lock_guard<std::mutex> lk(t.m);
    for (auto& [a, p] : t.map)
        if (p) v.push_back({a, p});
    std::sort(v.begin(), v.end(), [](auto& x, auto& y) { return x.first < y.first; });
    return v;
}
}  // namespace

// all threads are parked (or this is a check without side effects)
bool threads_ss_save(ss::Writer& w, std::string& why) {
    std::lock_guard<std::mutex> lk(g_threads_mutex);
    std::vector<ThreadRec> recs;
    for (auto& [g, t] : g_threads) {
        if (t->service) continue;
        ThreadRec r{};
        r.guest = g;
        r.started = t->started;
        r.exited = t->exited;
        r.wst = (uint8_t)t->wst.load();
        r.wait_kind = t->wait_kind;
        r.woken = t->woken;
        r.suspend = t->suspend;
        r.prio = t->prio;
        r.irq_off = t->irq_off;
        r.core = t->core;
        r.exit_value = t->exit_value;
        r.entry = t->entry;
        r.argc = t->argc;
        r.argv = t->argv;
        r.wait_obj = t->wait_obj;
        r.cpu = t->cpu;
        r.cpu.thread = nullptr;
        if (r.started && !r.exited && r.irq_off) {
            why = "thread " + threads::thread_name(t) + " has interrupts disabled";
            return false;
        }
        recs.push_back(r);
    }
    std::sort(recs.begin(), recs.end(), [](auto& a, auto& b) { return a.guest < b.guest; });
    w.u32((uint32_t)recs.size());
    for (auto& r : recs) w.pod(r);
    w.u32(g_next_id);

    bool ok = true;
    auto mx = sorted<HMutex>(g_mutexes);
    w.u32((uint32_t)mx.size());
    for (auto& [a, m] : mx) {
        std::lock_guard<std::mutex> l(m->m);
        w.u32(a);
        w.u32(owner_guest(m->owner, ok));
        w.u32((uint32_t)m->count);
        if (!ok) { why = "a guest mutex is held by a host thread"; return false; }
    }
    auto ev = sorted<HEvent>(g_events);
    w.u32((uint32_t)ev.size());
    for (auto& [a, e] : ev) {
        std::lock_guard<std::mutex> l(e->m);
        w.u32(a);
        w.u8(e->signaled);
        w.u8(e->auto_reset);
        w.u32((uint32_t)e->waiters.size());
        for (HostThread* t : e->waiters) w.u32(owner_guest(t, ok));
    }
    auto qs = sorted<HQueue>(g_queues);
    w.u32((uint32_t)qs.size());
    for (auto& [a, q] : qs) {
        std::lock_guard<std::mutex> l(q->m);
        w.u32(a);
        w.u32(q->capacity);
        w.u32((uint32_t)q->msgs.size());
        for (uint32_t k = 0; k < q->msgs.size(); k++) w.pod(q->msgs.at(k));
    }
    auto sq = sorted<HSleep>(g_sleepq);
    w.u32((uint32_t)sq.size());
    for (auto& [a, q] : sq) {
        std::lock_guard<std::mutex> l(q->m);
        w.u32(a);
        w.u32((uint32_t)q->waiters.size());
        for (HostThread* t : q->waiters) w.u32(owner_guest(t, ok));
    }
    auto rv = sorted<HRendezvous>(g_rdv);
    w.u32((uint32_t)rv.size());
    for (auto& [a, r] : rv) {
        std::lock_guard<std::mutex> l(r->m);
        w.u32(a);
        w.u32(r->cores.arrived);  // core mask (bit n = core n arrived)
    }
    {
        std::lock_guard<std::mutex> l(g_alarm_mutex);
        w.u32((uint32_t)g_alarm_queue.size());
        for (auto& [when, a] : g_alarm_queue) {
            w.u32(a.core);
            w.u32(a.guest);
            w.u64(timebase::to_guest(a.when));
            w.u64(a.period);
            w.u32(a.callback);
            w.u64(a.serial);
        }
        w.u32((uint32_t)g_alarm_serial.size());
        for (auto& [g, s] : g_alarm_serial) {
            w.u32(g);
            w.u64(s);
        }
        w.u64(g_next_serial);
    }
    w.u64(timebase::guest_now());
    return true;
}

// can the threads of this snapshot be put back into the current process? (all threads parked)
bool threads_ss_validate(ss::Reader r, std::string& why) {
    if (!ss::metadata::threads<ThreadRec>(r)) { why = "corrupt threads section"; return false; }
    return true;
}

bool threads_ss_check(ss::Reader r, std::string& why) {
    if (!threads_ss_validate(r,why)) return false;
    uint32_t n = r.u32();
    std::vector<ThreadRec> recs(n);
    for (auto& t : recs) r.bytes(&t, sizeof t);
    if (!r.ok) { why = "corrupt thread section"; return false; }
    std::lock_guard<std::mutex> lk(g_threads_mutex);
    std::unordered_map<uint32_t, const ThreadRec*> by;
    for (auto& t : recs) by[t.guest] = &t;
    char buf[200];
    for (auto& s : recs) {
        auto it = g_threads.find(s.guest);
        HostThread* t = it == g_threads.end() ? nullptr : it->second;
        if (t && t->service) { snprintf(buf, sizeof buf, "thread %08X is a service thread here", s.guest); why = buf; return false; }
        bool live_s = s.started && !s.exited;
        if (!t) {
            if (!live_s && !s.exited) continue;  // created but not started: recreated on load
            snprintf(buf, sizeof buf, "thread %08X (running in the save) does not exist yet", s.guest);
            why = buf;
            return false;
        }
        bool live_t = t->started && !t->exited;
        if (s.started != t->started || (live_s != live_t)) {
            snprintf(buf, sizeof buf, "thread %s: %s in the save, %s now", threads::thread_name(t).c_str(),
                     !s.started ? "not started" : s.exited ? "exited" : "running", !t->started ? "not started" : t->exited ? "exited" : "running");
            why = buf;
            return false;
        }
        if (!live_s) continue;
        int wst = t->wst.load();
        if (s.wst != wst) {
            snprintf(buf, sizeof buf, "thread %s: %s in the save, %s now", threads::thread_name(t).c_str(),
                     s.wst == kRequester ? "main loop" : "waiting", wst == kRequester ? "main loop" : "waiting");
            why = buf;
            return false;
        }
        if (s.wst == kParked && (s.wait_kind != t->wait_kind || s.wait_obj != t->wait_obj)) {
            snprintf(buf, sizeof buf, "thread %s waits on %u:%08X in the save, %u:%08X now", threads::thread_name(t).c_str(),
                     s.wait_kind, s.wait_obj, t->wait_kind, t->wait_obj);
            why = buf;
            return false;
        }
        if (!same_chain(t->cpu, s.cpu)) {
            snprintf(buf, sizeof buf, "thread %s is at a different place (lr %08X sp %08X, saved lr %08X sp %08X)",
                     threads::thread_name(t).c_str(), t->cpu.lr, t->cpu.r[1], s.cpu.lr, s.cpu.r[1]);
            why = buf;
            return false;
        }
    }
    for (auto& [g, t] : g_threads) {
        if (t->service || !t->started || t->exited || by.count(g)) continue;
        why = "thread " + threads::thread_name(t) + " was created after the save and is running";
        return false;
    }
    return true;
}

// put the threads and HLE objects back (all threads parked, guest memory already restored)
void threads_ss_load(ss::Reader& r) {
    uint32_t n = r.u32();
    std::vector<ThreadRec> recs(n);
    for (auto& t : recs) r.bytes(&t, sizeof t);
    uint16_t next_id = (uint16_t)r.u32();
    {
        std::lock_guard<std::mutex> lk(g_threads_mutex);
        g_next_id = std::max(g_next_id, next_id);
        for (auto& s : recs) {
            auto it = g_threads.find(s.guest);
            HostThread* t;
            if (it == g_threads.end()) {  // created but not started in the save
                t = new HostThread();
                t->guest = s.guest;
                g_threads[s.guest] = t;
            } else {
                t = it->second;
            }
            if (!t->started) {
                t->entry = s.entry;
                t->argc = s.argc;
                t->argv = s.argv;
            }
            std::lock_guard<std::mutex> l(t->m);
            void* self = t->cpu.thread;
            t->cpu = s.cpu;
            t->cpu.thread = t;
            t->cpu.main_thread = t->is_main ? 1 : 0;  // (not the saved byte)
            t->cpu.core = t->holds_core ? t->held_core : s.core;
            t->suspend = s.suspend;
            t->prio = s.prio;
            t->core = s.core;
            t->exit_value = s.exit_value;
            t->woken = s.woken;
            t->initialized.store(true, std::memory_order_release);
            (void)self;
        }
    }
    uint32_t cnt = r.u32();
    std::unordered_map<uint32_t, std::pair<uint32_t, int>> mxs;
    for (uint32_t i = 0; i < cnt; i++) {
        uint32_t a = r.u32(), o = r.u32(), c = r.u32();
        mxs[a] = {o, (int)c};
    }
    for (auto& [a, m] : sorted<HMutex>(g_mutexes)) {
        std::lock_guard<std::mutex> l(m->m);
        m->owner = nullptr;
        m->count = 0;
    }
    for (auto& [a, v] : mxs) {
        HMutex* m = g_mutexes.get(a);
        std::lock_guard<std::mutex> l(m->m);
        std::lock_guard<std::mutex> lk(g_threads_mutex);
        m->owner = owner_host(v.first);
        m->count = m->owner ? v.second : 0;
    }
    cnt = r.u32();
    for (auto& [a, e] : sorted<HEvent>(g_events)) {
        std::lock_guard<std::mutex> l(e->m);
        e->signaled = false;
        e->waiters.clear();
    }
    for (uint32_t i = 0; i < cnt; i++) {
        uint32_t a = r.u32();
        uint8_t sig = r.u8(), ar = r.u8();
        HEvent* e = g_events.get(a);
        std::lock_guard<std::mutex> l(e->m);
        e->signaled = sig;
        e->auto_reset = ar;
        uint32_t nw = r.u32();
        for (uint32_t k = 0; k < nw && r.ok; k++) {
            uint32_t g = r.u32();
            std::lock_guard<std::mutex> lk(g_threads_mutex);
            if (HostThread* t = owner_host(g)) e->waiters.push_back(t);
        }
    }
    cnt = r.u32();
    for (auto& [a, q] : sorted<HQueue>(g_queues)) {
        std::lock_guard<std::mutex> l(q->m);
        q->msgs.clear();
    }
    for (uint32_t i = 0; i < cnt; i++) {
        uint32_t a = r.u32(), cap = r.u32(), nm = r.u32();
        HQueue* q = g_queues.get(a);
        std::lock_guard<std::mutex> l(q->m);
        q->capacity = cap;
        q->msgs.reset(cap);
        for (uint32_t k = 0; k < nm && r.ok; k++) {
            auto m = r.pod<std::array<uint32_t, 4>>();
            if (!q->msgs.full()) q->msgs.push_back(m);
        }
    }
    cnt = r.u32();
    for (auto& [a, q] : sorted<HSleep>(g_sleepq)) {
        std::lock_guard<std::mutex> l(q->m);
        q->waiters.clear();
    }
    for (uint32_t i = 0; i < cnt; i++) {
        uint32_t a = r.u32(), nw = r.u32();
        HSleep* q = g_sleepq.get(a);
        std::lock_guard<std::mutex> l(q->m);
        for (uint32_t k = 0; k < nw && r.ok; k++) {
            uint32_t g = r.u32();
            std::lock_guard<std::mutex> lk(g_threads_mutex);
            if (HostThread* t = owner_host(g)) q->waiters.push_back(t);
        }
    }
    cnt = r.u32();
    for (auto& [a, x] : sorted<HRendezvous>(g_rdv)) {
        std::lock_guard<std::mutex> l(x->m);
        x->cores.reset();
    }
    for (uint32_t i = 0; i < cnt; i++) {
        uint32_t a = r.u32(), arrived = r.u32();
        HRendezvous* x = g_rdv.get(a);
        std::lock_guard<std::mutex> l(x->m);
        x->cores.arrived = arrived & threads::RendezvousCores::kCoreMask;
    }
    // alarms; the guest clock continues from the saved time
    uint64_t saved_now;
    {
        std::lock_guard<std::mutex> l(g_alarm_mutex);
        std::vector<Alarm> alarms(r.u32());
        for (auto& a : alarms) {
            a.core = r.u32();
            a.guest = r.u32();
            a.when = r.u64();  // guest time (converted below)
            a.period = r.u64();
            a.callback = r.u32();
            a.serial = r.u64();
        }
        g_alarm_serial.clear();
        uint32_t ns = r.u32();
        for (uint32_t i = 0; i < ns && r.ok; i++) {
            uint32_t g = r.u32();
            g_alarm_serial[g] = r.u64();
        }
        g_next_serial = std::max(g_next_serial, r.u64());
        saved_now = r.u64();
        timebase::set_guest_now(saved_now);
        g_alarm_queue.clear();
        for (auto& a : alarms) {
            a.when = timebase::to_host(a.when);
            g_alarm_queue.emplace(a.when, a);
        }
        if (!g_alarm_queue.empty() && !g_alarm_thread_started) {
            g_alarm_thread_started = true;
            host::start_thread(alarm_thread, 4 << 20);
        }
    }
    g_alarm_cv.notify_all();
    g_tick.notify();
    // parked threads re-check their conditions against the restored objects
    auto wake = [](auto& table) {
        std::lock_guard<std::mutex> lk(table.m);
        for (auto& [a, o] : table.map)
            if (o) {
                { std::lock_guard<std::mutex> l(o->m); }
                if constexpr (requires { o->cv; }) o->cv.notify_all();
                else {  // HQueue
                    o->notEmpty.notify_all();
                    o->notFull.notify_all();
                }
            }
    };
    wake(g_mutexes);
    wake(g_events);
    wake(g_queues);
    wake(g_sleepq);
    wake(g_rdv);
    std::lock_guard<std::mutex> lk(g_threads_mutex);
    for (auto& [g, t] : g_threads) {
        { std::lock_guard<std::mutex> l(t->m); }
        t->cv.notify_all();
    }
}

namespace threads {
}  // namespace threads

static void thread_dump_loop(int secs) {
    host::set_thread_name("thread dump");
    static const char* kinds[] = {"-", "mutex", "event", "msg-send", "msg-recv", "sleepq", "join", "rdv", "sleep", "service", "entry"};
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(secs));
        std::lock_guard<std::mutex> lk(g_threads_mutex);
        std::string out;
        for (auto& [g, t] : g_threads) {
            if (!t->started || t->exited) continue;
            char buf[200];
            int w = t->wst.load();
            snprintf(buf, sizeof buf, "\n   %-32s %s %s %08X lr %08X sp %08X core %u%s", threads::thread_name(t).c_str(),
                     w == kRunning ? "RUN " : w == kParked ? "park" : "REQ ", t->wait_kind < 11 ? kinds[t->wait_kind] : "?", t->wait_obj,
                     t->cpu.lr, t->cpu.r[1], t->core, t->holds_core ? " (holds core)" : "");
            out += buf;
        }
        LOG("[threads]%s", out.c_str());
    }
}

// loading: threads saved at a function entry park when they get there again
void threads_ss_targets(ss::Reader r) {
    uint32_t n = r.u32();
    std::lock_guard<std::mutex> lk(g_threads_mutex);
    for (auto& [g, t] : g_threads) t->has_target = false;
    for (uint32_t i = 0; i < n && r.ok; i++) {
        ThreadRec s = r.pod<ThreadRec>();
        if (s.wst != kParked || s.wait_kind != W_ENTRY) continue;
        auto it = g_threads.find(s.guest);
        if (it == g_threads.end()) continue;
        HostThread* t = it->second;
        t->tgt_fn = s.wait_obj;
        t->tgt_r1 = s.cpu.r[1];
        t->tgt_lr = s.cpu.lr;
        t->has_target = true;
    }
}

// ---------------------------------------------------------------- (scbl-nx) for Blacklist
// OSCreateThreadType: OSCreateThread with a thread type (app, driver, ...) as a ninth argument, on the stack
HLE(coreinit, OSCreateThreadType) {
    uint32_t t = arg(c, 0), entry = arg(c, 1), argc = arg(c, 2), argv = arg(c, 3), stack = arg(c, 4),
             stack_size = arg(c, 5), prio = arg(c, 6), attr = arg(c, 7);
    TRACE("[thread] OSCreateThreadType(%08X, entry=%08X, stack=%08X+%X, prio=%d, attr=%X, type=%u)", t, entry, stack,
          stack_size, prio, attr, ld32(c->r[1] + 8));
    create_thread(t, entry, argc, argv, stack, stack_size, (int)prio, attr);
    ret(c, 1);
}
// OSRunThread(thread, entry, argc, argv): a thread that has ended runs again from a new entry, on its old stack
HLE(coreinit, OSRunThread) {
    uint32_t t = arg(c, 0);
    HostThread* old = host_thread(t);
    if (old && !old->exited.load()) { ret(c, 0); return; }
    uint32_t top = ld32(t + osthread::kStackBase), bottom = ld32(t + osthread::kStackEnd);
    uint32_t prio = ld32(t + osthread::kBasePrio), attr = ld8(t + osthread::kAttr), name = ld32(t + osthread::kName);
    HostThread* ht = create_thread(t, arg(c, 1), arg(c, 2), arg(c, 3), top, top - bottom, (int)prio, attr);
    st32(t + osthread::kName, name);
    ht->suspend = 0;
    st32(t + osthread::kSuspend, 0);
    ht->started = true;
    start_host_thread(ht);
    ret(c, 1);
}
HLE(coreinit, OSSetThreadPriority) {
    uint32_t t = arg(c, 0);
    int prio = (int)arg(c, 1);
    st32(t + osthread::kBasePrio, prio);
    st32(t + osthread::kEffPrio, prio);
    if (HostThread* ht = host_thread(t)) ht->prio = ht->forced_prio != -1000 ? ht->forced_prio : prio;  // applies at its next schedule
    ret(c, 1);
}
HLE(coreinit, OSGetThreadAffinity) { ret(c, ld32(arg(c, 0) + osthread::kAffinity) & 7); }
HLE(coreinit, OSGetThreadName) { ret(c, ld32(arg(c, 0) + osthread::kName)); }
HLE(coreinit, OSIsThreadTerminated) {
    HostThread* ht = host_thread(arg(c, 0));
    uint8_t state = ld8(arg(c, 0) + osthread::kState);
    ret(c, (ht && ht->exited.load()) || state == osthread::NONE || state == osthread::MORIBUND);
}
HLE(coreinit, OSDetachThread) { st8(arg(c, 0) + osthread::kAttr, ld8(arg(c, 0) + osthread::kAttr) | 0x08); }
HLE(coreinit, OSCancelThread) { LOG("[thread] OSCancelThread(%08X) ignored", arg(c, 0)); }
HLE(coreinit, OSSetThreadCleanupCallback) { ret(c, 0); }  // the previous callback: none
// each core's default thread: core 1's is the main thread; cores 0 and 2 have an idle one the game may start
// with OSRunThread (Blacklist's __preinit_user fills the locked cache of cores 0 and 2 that way)
HLE(coreinit, OSGetDefaultThread) {
    uint32_t core = arg(c, 0);
    if (core == 1) { ret(c, threads::g_main_thread); return; }
    if (core > 2) { ret(c, 0); return; }
    static uint32_t idle[3];
    static std::mutex m;
    std::lock_guard<std::mutex> lk(m);
    if (!idle[core]) {
        constexpr uint32_t kStack = 0x40000;
        uint32_t stack = mem::runtime_alloc(kStack, 0x100), t = mem::runtime_alloc(osthread::kSize, 8);
        memset(mem::ptr(t), 0, osthread::kSize);
        st32(t + 0, 0x4F53436F);
        st32(t + 4, 0x6E747874);
        st8(t + osthread::kState, osthread::READY);  // (not running: OSRunThread starts it)
        st8(t + osthread::kAttr, (uint8_t)(1u << core));
        st32(t + osthread::kAffinity, 1u << core);
        st32(t + osthread::kEffPrio, 16);
        st32(t + osthread::kBasePrio, 16);
        st32(t + osthread::kStackBase, stack + kStack);
        st32(t + osthread::kStackEnd, stack);
        uint32_t name = mem::runtime_alloc(32);
        mem::write_cstr(name, core ? "{SYS Thread Default 2}" : "{SYS Thread Default 0}", 32);
        st32(t + osthread::kName, name);
        idle[core] = t;
    }
    ret(c, idle[core]);
}
HLE(coreinit, OSGetStackPointer) { ret(c, c->r[1]); }
HLE(coreinit, OSSignalEventAll) {
    threads::evtrace_note('A', arg(c, 0), c->lr);
    HEvent* ev = g_events.get(arg(c, 0));
    {
        std::lock_guard<std::mutex> lk(ev->m);
        ev->signaled = true;
        for (HostThread* w : ev->waiters) w->woken = true;
        ev->waiters.clear();
    }
    ev->cv.notify_all();
}

// OSSemaphore {tag "sPhr", name, count, queue}: the count is the host's, mirrored at +8
struct HSemaphore {
    std::mutex m;
    std::condition_variable cv;
    int32_t count = 0;
};
static ObjTable<HSemaphore> g_semaphores;
HLE(coreinit, OSInitSemaphore) {
    uint32_t s = arg(c, 0);
    HSemaphore* sem = g_semaphores.get(s);
    {
        std::lock_guard<std::mutex> lk(sem->m);
        sem->count = (int32_t)arg(c, 1);
    }
    st32(s, 0x73506872);  // "sPhr"
    st32(s + 8, arg(c, 1));
}
HLE(coreinit, OSInitSemaphoreEx) {
    uint32_t s = arg(c, 0);
    HSemaphore* sem = g_semaphores.get(s);
    std::lock_guard<std::mutex> lk(sem->m);
    sem->count = (int32_t)arg(c, 1);
    st32(s, 0x73506872);
    st32(s + 8, arg(c, 1));
}
HLE(coreinit, OSWaitSemaphore) {
    uint32_t s = arg(c, 0);
    HSemaphore* sem = g_semaphores.get(s);
    threads::evtrace_note('P', s, c->lr);
    std::unique_lock<std::mutex> lk(sem->m);
    park_wait(lk, sem->cv, [&] { return sem->count > 0; }, W_EVENT, s);
    int32_t prev = sem->count--;
    st32(s + 8, (uint32_t)sem->count);
    lk.unlock();
    threads::evtrace_note('p', s, c->lr);
    ret(c, (uint32_t)prev);
}
HLE(coreinit, OSTryWaitSemaphore) {
    uint32_t s = arg(c, 0);
    HSemaphore* sem = g_semaphores.get(s);
    std::lock_guard<std::mutex> lk(sem->m);
    int32_t prev = sem->count;
    if (prev > 0) st32(s + 8, (uint32_t)--sem->count);
    ret(c, (uint32_t)prev);
}
HLE(coreinit, OSSignalSemaphore) {
    uint32_t s = arg(c, 0);
    threads::evtrace_note('V', s, c->lr);
    HSemaphore* sem = g_semaphores.get(s);
    int32_t prev;
    {
        std::lock_guard<std::mutex> lk(sem->m);
        prev = sem->count++;
        st32(s + 8, (uint32_t)sem->count);
    }
    sem->cv.notify_all();
    ret(c, (uint32_t)prev);
}
HLE(coreinit, OSGetSemaphoreCount) {
    HSemaphore* sem = g_semaphores.get(arg(c, 0));
    std::lock_guard<std::mutex> lk(sem->m);
    ret(c, (uint32_t)sem->count);
}

// 64 bit atomics on big-endian guest memory
// (scbl-nx) Each is one host access of 64 bits. They were two of 32 under a lock of their own, but the game writes the
// halves with stwcx., which does not take that lock: its lock-free queues (hLockFreeQueue: the pool of animation results,
// the animation threads' models) read head and tail with OSGetAtomic64 and move them with stwcx. An old head with a new
// tail made an empty queue look full, and the thread took an entry that was not there (a stress test of the algorithm:
// 64 invalid entries, then a stuck queue; none in 2.5e9 takes with one access). Writes hold the lock of the reservation
// granule and advance its generation, as ppc_stwcx (ppc.h) does. Guest addresses are 8 byte aligned here, as Cafe OS asks.
static uint64_t* host64(uint32_t a) { return reinterpret_cast<uint64_t*>(mem::ptr(a & ~7u)); }
static uint64_t ld64g(uint32_t a) { return __builtin_bswap64(__atomic_load_n(host64(a), __ATOMIC_SEQ_CST)); }
// replaces the value by next(old) (false: leaves it); returns the old one
template <typename F>
static uint64_t update64g(uint32_t a, F next) {
    const uint32_t b = ppc_res_bucket(a);
    while (__atomic_test_and_set(&g_ppc_res_lock[b], __ATOMIC_ACQUIRE)) {}
    uint64_t raw = __atomic_load_n(host64(a), __ATOMIC_SEQ_CST), v;
    bool stored = false;
    do {
        v = __builtin_bswap64(raw);
        if (!next(v)) break;
        // (a plain store may come in between: ordinary guest stores do not take the lock)
        stored = __atomic_compare_exchange_n(host64(a), &raw, __builtin_bswap64(v), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    } while (!stored);
    if (stored) __atomic_fetch_add(&g_ppc_res_gen[b], 1, __ATOMIC_RELEASE);
    __atomic_clear(&g_ppc_res_lock[b], __ATOMIC_RELEASE);
    return __builtin_bswap64(raw);
}
HLE(coreinit, OSGetAtomic64) { ret64(c, ld64g(arg(c, 0))); }
HLE(coreinit, OSSetAtomic64) {
    const uint64_t n = arg64(c, 5);
    update64g(arg(c, 0), [n](uint64_t& v) { v = n; return true; });
}
HLE(coreinit, OSSwapAtomic64) {
    const uint64_t n = arg64(c, 5);
    ret64(c, update64g(arg(c, 0), [n](uint64_t& v) { v = n; return true; }));
}
HLE(coreinit, OSAddAtomic64) {
    const uint64_t n = arg64(c, 5);
    ret64(c, update64g(arg(c, 0), [n](uint64_t& v) { v += n; return true; }));
}
// (ptr, compare, new, u64* old) -> whether it was swapped
HLE(coreinit, OSCompareAndSwapAtomicEx64) {
    const uint64_t expect = arg64(c, 5), desired = arg64(c, 7);
    const uint64_t old = update64g(arg(c, 0), [&](uint64_t& v) { if (v != expect) return false; v = desired; return true; });
    if (c->r[9]) { st32(c->r[9], uint32_t(old >> 32)); st32(c->r[9] + 4, uint32_t(old)); }
    ret(c, old == expect);
}

// ---- coroutines (OSInitCoroutine / OSSwitchCoroutine): Unreal Engine 3's fibers (hCreateFiber)
// The guest side as Cemu has it: OSSwitchCoroutine(cur, next) saves the non-volatile registers, LR, CR and GQR1 into
// cur's OSCoroutine (0x180 bytes) and loads next's; next runs on from its LR with r3 = next, r4 = 1. A coroutine
// OSInitCoroutine set up starts at its entry on its own guest stack. Recompiled code also keeps frames on the host
// stack, so each coroutine has a host stack of its own too, switched with swapcontext.
#if defined(__SWITCH__)
// newlib has no ucontext: an aarch64 switch of the callee-saved state (x19-x30, sp, d8-d15), as swapcontext would
// do it for these calls. A fresh context "returns" into scbl_ctx_entry, which calls the function in x19.
namespace {
struct HostContext { uint64_t x[12]; uint64_t sp; uint64_t d[8]; };
}  // namespace
extern "C" void scbl_ctx_swap(HostContext* save, const HostContext* load);
extern "C" void scbl_ctx_entry();
asm(R"(
    .text
    .global scbl_ctx_swap
    .type scbl_ctx_swap, %function
scbl_ctx_swap:
    mov x9, sp
    stp x19, x20, [x0, #0]
    stp x21, x22, [x0, #16]
    stp x23, x24, [x0, #32]
    stp x25, x26, [x0, #48]
    stp x27, x28, [x0, #64]
    stp x29, x30, [x0, #80]
    str x9, [x0, #96]
    stp d8, d9, [x0, #104]
    stp d10, d11, [x0, #120]
    stp d12, d13, [x0, #136]
    stp d14, d15, [x0, #152]
    ldp x19, x20, [x1, #0]
    ldp x21, x22, [x1, #16]
    ldp x23, x24, [x1, #32]
    ldp x25, x26, [x1, #48]
    ldp x27, x28, [x1, #64]
    ldp x29, x30, [x1, #80]
    ldr x9, [x1, #96]
    mov sp, x9
    ldp d8, d9, [x1, #104]
    ldp d10, d11, [x1, #120]
    ldp d12, d13, [x1, #136]
    ldp d14, d15, [x1, #152]
    ret
    .size scbl_ctx_swap, .-scbl_ctx_swap
    .global scbl_ctx_entry
    .type scbl_ctx_entry, %function
scbl_ctx_entry:
    blr x19
    brk #0
    .size scbl_ctx_entry, .-scbl_ctx_entry
)");
#define SCBL_OWN_CONTEXTS 1
#endif
#ifndef _WIN32
#ifndef SCBL_OWN_CONTEXTS
#include <sys/mman.h>
#include <ucontext.h>
#endif
namespace {
struct Fiber {
#ifdef SCBL_OWN_CONTEXTS
    HostContext ctx{};
#else
    ucontext_t ctx{};
#endif
    void* stack = nullptr;
    bool started = false;  // its host context holds a stack that runs (false: OSInitCoroutine set it up)
    Cpu* cpu = nullptr;     // the guest thread it runs on
};
std::mutex g_fibers_m;
std::unordered_map<uint32_t, Fiber*> g_fibers;
#ifdef __SWITCH__
constexpr size_t kFiberStack = 2u << 20;  // (the console's memory: a few coroutines)
#else
constexpr size_t kFiberStack = 8u << 20;
#endif
Fiber* fiber(uint32_t co) {
    std::lock_guard<std::mutex> lk(g_fibers_m);
    Fiber*& f = g_fibers[co];
    if (!f) f = new Fiber();
    return f;
}
void save_coroutine(Cpu* c, uint32_t co) {
    st32(co + 0x00, c->lr);
    st32(co + 0x04, ppc_mfcr(c));
    st32(co + 0x08, c->gqr[1]);
    st32(co + 0x0C, c->r[1]);
    st32(co + 0x10, c->r[2]);
    st32(co + 0x14, c->r[13]);
    for (int i = 14; i < 32; i++) st32(co + 0x18 + 4 * (i - 14), c->r[i]);
    for (int i = 14; i < 32; i++) {
        uint64_t a, b;
        memcpy(&a, &c->f[i].ps0, 8);
        memcpy(&b, &c->f[i].ps1, 8);
        st64(co + 0x60 + 8 * (i - 14), a);
        st64(co + 0xF0 + 8 * (i - 14), b);
    }
}
void load_coroutine(Cpu* c, uint32_t co) {
    c->lr = ld32(co + 0x00);
    ppc_mtcrf(c, 0xFF, ld32(co + 0x04));
    c->gqr[1] = ld32(co + 0x08);
    c->r[1] = ld32(co + 0x0C);
    c->r[2] = ld32(co + 0x10);
    c->r[13] = ld32(co + 0x14);
    for (int i = 14; i < 32; i++) c->r[i] = ld32(co + 0x18 + 4 * (i - 14));
    for (int i = 14; i < 32; i++) {
        uint64_t a = ld64(co + 0x60 + 8 * (i - 14)), b = ld64(co + 0xF0 + 8 * (i - 14));
        memcpy(&c->f[i].ps0, &a, 8);
        memcpy(&c->f[i].ps1, &b, 8);
    }
}
thread_local uint32_t t_fiber_start = 0;  // the coroutine a fresh host context starts
void fiber_main() {
    uint32_t co = t_fiber_start;
    Cpu* c = threads::current();
    uint32_t entry = ld32(co + 0x00);
    guest_call(c, entry, {co, 1});
    fatal("coroutine %08X returned from its entry %08X", co, entry);
}
}  // namespace

HLE(coreinit, OSInitCoroutine) {
    uint32_t co = arg(c, 0);
    st32(co + 0x00, arg(c, 1));  // the entry
    st32(co + 0x0C, arg(c, 2));  // the stack
    Fiber* f = fiber(co);
    f->started = false;
    ret(c, 0);
}
HLE(coreinit, OSSwitchCoroutine) {
    uint32_t cur = arg(c, 0), next = arg(c, 1);
    Fiber* fc = fiber(cur);
    Fiber* fn = fiber(next);
    fc->started = true;
    fc->cpu = c;
    save_coroutine(c, cur);
    if (!fn->started) {
#ifdef SCBL_OWN_CONTEXTS
        if (!fn->stack && !(fn->stack = aligned_alloc(16, kFiberStack))) fatal("no host stack for coroutine %08X", next);
        fn->ctx = HostContext{};
        fn->ctx.x[0] = reinterpret_cast<uint64_t>(&fiber_main);           // x19: what scbl_ctx_entry calls
        fn->ctx.x[11] = reinterpret_cast<uint64_t>(&scbl_ctx_entry);      // x30: where the first switch returns
        fn->ctx.sp = (reinterpret_cast<uint64_t>(fn->stack) + kFiberStack) & ~uint64_t(15);
#else
        if (!fn->stack) {
            fn->stack = mmap(nullptr, kFiberStack, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
            if (fn->stack == MAP_FAILED) fatal("no host stack for coroutine %08X", next);
        }
        getcontext(&fn->ctx);
        fn->ctx.uc_stack.ss_sp = fn->stack;
        fn->ctx.uc_stack.ss_size = kFiberStack;
        fn->ctx.uc_link = nullptr;
        makecontext(&fn->ctx, fiber_main, 0);
#endif
        fn->started = true;
        fn->cpu = c;
        t_fiber_start = next;
        c->r[1] = ld32(next + 0x0C);
        c->r[2] = g_sda2_base;
        c->r[13] = g_sda_base;
    } else {
        if (fn->cpu && fn->cpu != c) fatal("coroutine %08X resumed on another guest thread", next);
        load_coroutine(c, next);
        c->r[3] = next;
        c->r[4] = 1;
    }
#ifdef SCBL_OWN_CONTEXTS
    scbl_ctx_swap(&fc->ctx, &fn->ctx);
#else
    swapcontext(&fc->ctx, &fn->ctx);
#endif
    // back here when another coroutine switched to cur: it loaded cur's registers (r3 = cur, r4 = 1)
}
#else
HLE(coreinit, OSInitCoroutine) { fatal("OSInitCoroutine: no coroutines on this host yet"); }
HLE(coreinit, OSSwitchCoroutine) { fatal("OSSwitchCoroutine: no coroutines on this host yet"); }
#endif
