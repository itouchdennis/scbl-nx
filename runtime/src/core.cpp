#include "crash_memory.h"
// Guest memory, RPX loading, function dispatch, logging and HLE registry.
#ifdef __APPLE__
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach-o/ldsyms.h>
#endif
#include "platform/host.h"
#include "write_watch.h"
#include <zlib.h>
#ifdef __ANDROID__
#include <android/log.h>
#endif

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>
#ifdef __SWITCH__
#include "platform/core_switch.h"  // (this fork)
#endif

#include "recomp_table.h"
#include "runtime.h"
#include "native_text_startup_seal.h"

bool g_trace_hle = false;
namespace config {
std::string game_dir = "game";
std::string save_dir = "save";
}  // namespace config

static std::mutex g_log_mutex;

// the last log lines, kept for crash logs (crash handlers read them without the lock)
static constexpr int kLogRing = 200, kLogLine = 240;
static char g_log_ring[kLogRing][kLogLine];
static std::atomic<uint32_t> g_log_next{0};
// the log file (main.cpp, captures/wwhd.log): every line in full, under the log lock
static void (*g_log_sink)(const char*, size_t) = nullptr;
void log_set_sink(void (*sink)(const char*, size_t)) {
    std::lock_guard<std::mutex> lk(g_log_mutex);
    g_log_sink = sink;
}

#ifndef __SWITCH__
void log_flush() { fflush(stderr); }  // (this fork) the Switch's buffers lines: platform/core_switch.cpp
#endif

void log_msg(const char* fmt, ...) {
    std::lock_guard<std::mutex> lk(g_log_mutex);
    va_list ap;
    va_start(ap, fmt);
    char* line = g_log_ring[g_log_next.load() % kLogRing];
    va_list ap2;
    va_copy(ap2, ap);
    vsnprintf(line, kLogLine, fmt, ap2);
    va_end(ap2);
    g_log_next++;
    if (g_log_sink) {
        char full[4096];
        va_list ap3;
        va_copy(ap3, ap);
        int n = vsnprintf(full, sizeof full, fmt, ap3);
        va_end(ap3);
        if (n > 0) g_log_sink(full, std::min((size_t)n, sizeof full - 1));
    }
#ifdef __ANDROID__
    __android_log_vprint(ANDROID_LOG_INFO, "wwhd", fmt, ap);  // adb logcat -s wwhd
    va_end(ap);
#elif defined(__SWITCH__)
    va_end(ap);  // (this fork) the sink has the line: platform/core_switch.cpp buffers it for the SD card
#else
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
#endif
}

void log_ring_write(int fd, void (*out)(int, const char*, size_t)) {
    uint32_t n = g_log_next.load();
    uint32_t first = n > (uint32_t)kLogRing ? n - kLogRing : 0;
    for (uint32_t i = first; i < n; i++) {
        const char* l = g_log_ring[i % kLogRing];
        out(fd, l, strnlen(l, kLogLine));
        out(fd, "\n", 1);
    }
}

// check builds of the recompiler's single-precision tracking (ppc.h ppc_single_check)
extern "C" void ppc_single_failed(uint32_t at, double v) {
    static std::mutex m;
    static std::unordered_map<uint32_t, uint64_t> seen;
    std::lock_guard<std::mutex> lk(m);
    if (seen[at]++ == 0 && seen.size() <= 100)
        LOG("[single check] %08X: multiplier %.17g (%016llX) is not single precision", at, v,
            (unsigned long long)f64_as_u64(v));
}

void fatal(const char* fmt, ...) {
    char message[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(message, sizeof message, fmt, ap);
    va_end(ap);
    exception_report::record(message);
    LOG("FATAL: %s", message); // file and crash ring, not just stderr
    log_flush();  // (this fork) the Switch's log is buffered (platform/core_switch.cpp)
    abort();
}

// ---------------------------------------------------------------- memory
namespace mem {
static std::atomic<uint32_t> g_runtime_top{kRuntimeStart};

void init() {
#ifdef __SWITCH__
    core_switch::init_memory();  // (this fork) platform/core_switch.cpp
#elif defined(__APPLE__)
    mach_vm_address_t addr = (mach_vm_address_t)PPC_MEM_BASE;
    kern_return_t kr = mach_vm_allocate(mach_task_self(), &addr, 0x100000000ull, VM_FLAGS_FIXED);
    if (kr != KERN_SUCCESS) fatal("cannot reserve guest address space at %p (kr=%d)", PPC_MEM_BASE, kr);
    // null page guard: catches guest null-pointer accesses
    mprotect(PPC_MEM_BASE, 0x10000, PROT_NONE);
#elif defined(_WIN32)
    void* p = VirtualAlloc(PPC_MEM_BASE, 0x100000000ull, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE);
    if(p != PPC_MEM_BASE) fatal("cannot reserve guest address space (error=%lu)",GetLastError());
    DWORD old; if(!VirtualProtect(PPC_MEM_BASE,0x10000,PAGE_NOACCESS,&old)) fatal("cannot protect guest null page");
#else
    // Never replace existing mappings: requesting a hint and checking the result is safe on
    // systems whose headers lack MAP_FIXED_NOREPLACE.
#ifdef __ANDROID__
    // phones have little RAM and strict commit accounting: pages are committed on first touch
    void* p = mmap(PPC_MEM_BASE,0x100000000ull,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE,-1,0);
#else
    void* p = mmap(PPC_MEM_BASE,0x100000000ull,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
#endif
    if(p != PPC_MEM_BASE) { if(p!=MAP_FAILED)munmap(p,0x100000000ull); fatal("cannot reserve guest address space at %p",PPC_MEM_BASE); }
    if(mprotect(PPC_MEM_BASE,0x10000,PROT_NONE))fatal("cannot protect guest null page");
#endif
    // texture change detection (write_watch.h): after the crash handler, which it chains to
    if (!wwatch::init(PPC_MEM_BASE, 0x100000000ull)) LOG("[mem] write tracking unavailable: textures use sampled change checks");
}

static std::mutex g_alloc_log_m;
static std::vector<AllocRec> g_alloc_log;

static uint32_t bump(std::atomic<uint32_t>& top, uint32_t size, uint32_t align, uint32_t end) {
    uint32_t cur = top.load();
    uint32_t start;
    do {
        start = (cur + align - 1) & ~(align - 1);
        if (start + size > end) fatal("runtime guest region exhausted");
    } while (!top.compare_exchange_weak(cur, start + size));
    memset(ptr(start), 0, size);
    return start;
}

__attribute__((noinline)) uint32_t runtime_alloc(uint32_t size, uint32_t align) {
    uint32_t a = bump(g_runtime_top, size, align, kHostStart);
    // who allocated (relative to the executable, stable across runs of one build): a loaded save
    // state requires the same guest-visible allocations at the same addresses
    uint64_t tag = (uint64_t)((uintptr_t)__builtin_return_address(0) - host::executable_base());
    std::lock_guard<std::mutex> lk(g_alloc_log_m);
    g_alloc_log.push_back({a, size, tag});
    return a;
}

static std::atomic<uint32_t> g_host_top{kHostStart};
uint32_t host_alloc(uint32_t size, uint32_t align) { return bump(g_host_top, size, align, kFixedStart); }

uint32_t runtime_top() { return g_runtime_top.load(); }
void raise_runtime_top(uint32_t top) {
    uint32_t cur = g_runtime_top.load();
    while (cur < top && !g_runtime_top.compare_exchange_weak(cur, top)) {}
}
std::vector<AllocRec> runtime_alloc_log() {
    std::vector<AllocRec> v;
    {
        std::lock_guard<std::mutex> lk(g_alloc_log_m);
        v = g_alloc_log;
    }
    std::sort(v.begin(), v.end(), [](const AllocRec& a, const AllocRec& b) { return a.addr < b.addr; });
    return v;
}

std::string read_cstr(uint32_t ea) {
    if (!ea) return {};
    return std::string((const char*)ptr(ea));
}

void write_cstr(uint32_t ea, const std::string& s, uint32_t max) {
    uint32_t n = (uint32_t)std::min<size_t>(s.size(), max - 1);
    memcpy(ptr(ea), s.data(), n);
    ptr(ea)[n] = 0;
}
}  // namespace mem

// ---------------------------------------------------------------- loader
static uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint16_t be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }

bool load_rpx(const std::string& path, LoadedModule& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::vector<uint8_t> d((std::istreambuf_iterator<char>(f)), {});
    uint32_t shoff = be32(&d[0x20]);
    uint16_t shentsize = be16(&d[0x2E]), shnum = be16(&d[0x30]);
    out.entry = be32(&d[0x18]);
    out.data_end = 0;
    out.preinit = 0;
    std::vector<crash_memory::Section> diagnostic_sections;
    size_t diagnostic_bytes = 0;
    for (int i = 0; i < shnum; i++) {
        const uint8_t* sh = &d[shoff + i * shentsize];
        uint32_t type = be32(sh + 4), flags = be32(sh + 8), addr = be32(sh + 12), off = be32(sh + 16), size = be32(sh + 20);
        std::vector<uint8_t> data;
        if (type != 8 && size) {
            if (flags & 0x08000000) {
                uLongf dlen = be32(&d[off]);
                data.resize(dlen);
                if (uncompress(data.data(), &dlen, &d[off + 4], size - 4) != Z_OK) fatal("zlib error in section %d", i);
            } else {
                data.assign(d.begin() + off, d.begin() + off + size);
            }
        }
        if (type == 0x80000001 && data.size() >= 8) {  // RPL exports: count, signature, {value, name offset}[]
            uint32_t n = be32(&data[0]);
            for (uint32_t k = 0; k < n && 8 + k * 8 + 8 <= data.size(); k++) {
                uint32_t value = be32(&data[8 + k * 8]), name = be32(&data[12 + k * 8]) & 0x7FFFFFFF;
                if (name < data.size() && !strncmp((const char*)&data[name], "__preinit_user", data.size() - name))
                    out.preinit = value;
            }
        }
        if (type == 0x80000004 && data.size() >= 0x30) {  // RPL file info
            out.sda_base = be32(&data[0x24]);
            out.sda2_base = be32(&data[0x28]);
            out.stack_size = be32(&data[0x2C]);
        }
        if (crash_memory::enabled() && (flags & 2)) {
            crash_memory::Section section{addr, flags, {}, type == 8 ? uint64_t(size) : uint64_t(data.size())};
            if ((flags & 7) == 6 && addr >= 0x02000000 && uint64_t(addr) + data.size() <= 0x10000000 && data.size() <= 16 * 1024 * 1024 - diagnostic_bytes) {
                section.bytes = data; diagnostic_bytes += data.size();
            }
            diagnostic_sections.push_back(std::move(section));
        }
        // allocated sections in the text/data regions
        if ((flags & 2) && addr >= 0x02000000 && addr < 0xC0000000) {
            if (type == 8) {
                memset(mem::ptr(addr), 0, size);
                out.data_end = std::max(out.data_end, addr + size);
            } else {
                memcpy(mem::ptr(addr), data.data(), data.size());
                if (addr >= mem::kMem2Start) out.data_end = std::max(out.data_end, addr + (uint32_t)data.size());
            }
        }
    }
    crash_memory::install(std::move(diagnostic_sections), PPC_MEM_BASE);
    return true;
}

// ---------------------------------------------------------------- dispatch
namespace dispatch {
static detail::StartupSeal native_text_seal;
static PpcFunc* sealed_text_table=nullptr;
static constexpr uint32_t kTextBase = 0x02000000;
static constexpr uint32_t kTextSize = 0x01000000;  // 16 MiB covers cking.rpx .text
static PpcFunc* g_text_table;                        // indexed by (addr - kTextBase) / 4
// lock-free direct tables for import slots and host functions (called through pointers a lot)
static constexpr uint32_t kSlotBase = 0xC0000000, kSlotSize = 0x40000;     // import stubs, 4-byte steps
static constexpr uint32_t kHostSize = 0x80000;                              // host functions, 8-byte steps
static std::atomic<PpcFunc> g_slot_table[kSlotSize / 4];
static std::atomic<PpcFunc> g_host_table[kHostSize / 8];
static std::unordered_map<uint32_t, PpcFunc> g_other;
static std::shared_mutex g_other_mutex;
// (scbl-nx) the game's functions above the text table (Blacklist's code reaches past 0x05000000, the table covers
// 16 MiB from 0x02000000: Havok, AI, animation, audio...): a lock-free open-addressing table made once at init, read
// without a lock. Before, every indirect call there took g_other_mutex's shared lock, and on the Switch each unlock
// was a kernel call (pthread_rwlock_unlock's broadcast): ~4% of the main thread's time in a fight (2026-11-30)
static uint32_t* g_far_keys;
static std::atomic<PpcFunc>* g_far_funcs;
static uint32_t g_far_mask;
static inline uint32_t far_hash(uint32_t addr) { return (addr >> 2) * 0x9E3779B1u; }
static std::atomic<PpcFunc>* far_slot(uint32_t addr) {
    if (!g_far_keys) return nullptr;
    for (uint32_t i = far_hash(addr) & g_far_mask;; i = (i + 1) & g_far_mask) {
        const uint32_t k = g_far_keys[i];
        if (k == addr) return &g_far_funcs[i];
        if (k == 0) return nullptr;
    }
}
static void build_far_table() {
    uint32_t n = 0;
    for (unsigned i = 0; i < g_recomp_func_count; i++)
        if (g_recomp_funcs[i].addr - kTextBase >= kTextSize) n++;
    if (!n) return;
    uint32_t size = 1;
    while (size < n * 2) size <<= 1;
    uint32_t* keys = (uint32_t*)calloc(size, sizeof(uint32_t));
    auto* funcs = new std::atomic<PpcFunc>[size];
    for (uint32_t i = 0; i < size; i++) funcs[i].store(nullptr, std::memory_order_relaxed);
    const uint32_t mask = size - 1;
    for (unsigned i = 0; i < g_recomp_func_count; i++) {
        const uint32_t a = g_recomp_funcs[i].addr;
        if (a - kTextBase < kTextSize || a == 0) continue;
        uint32_t j = far_hash(a) & mask;
        while (keys[j] && keys[j] != a) j = (j + 1) & mask;
        keys[j] = a;
        funcs[j].store(g_recomp_funcs[i].fn, std::memory_order_relaxed);
    }
    g_far_funcs = funcs;
    g_far_mask = mask;
    std::atomic_thread_fence(std::memory_order_release);
    g_far_keys = keys;
}
static std::atomic<uint32_t> g_next_host{mem::kHleFuncBase};
static std::unordered_map<uint32_t, std::string> g_host_names;

void init() {
    auto mutation=native_text_seal.lock();
    if(!native_text_seal.begin_initialize())return;
    g_text_table = (PpcFunc*)calloc(kTextSize / 4, sizeof(PpcFunc));
    for (unsigned i = 0; i < g_recomp_func_count; i++) set(g_recomp_funcs[i].addr, g_recomp_funcs[i].fn);
    build_far_table();
    if (g_far_keys) {  // (the far table holds them now)
        std::unique_lock lk(g_other_mutex);
        for (auto it = g_other.begin(); it != g_other.end();)
            it = far_slot(it->first) ? g_other.erase(it) : std::next(it);
    }
    // imported functions are reachable through their import slot addresses
    for (unsigned i = 0; i < g_recomp_import_count; i++)
        if (g_recomp_imports[i].is_func) set(g_recomp_imports[i].slot, g_recomp_imports[i].fn);
}

void set(uint32_t addr, PpcFunc fn) {
    if (addr - kTextBase < kTextSize) {
        auto mutation=native_text_seal.lock();
        if(!native_text_seal.writable())return;
        g_text_table[(addr - kTextBase) >> 2] = fn;
        return;
    }
    if (addr - kSlotBase < kSlotSize && !(addr & 3)) { g_slot_table[(addr - kSlotBase) >> 2] = fn; return; }
    if (addr - mem::kHleFuncBase < kHostSize && !(addr & 7)) { g_host_table[(addr - mem::kHleFuncBase) >> 3] = fn; return; }
    if (auto* slot = far_slot(addr)) { slot->store(fn, std::memory_order_relaxed); return; }
    std::unique_lock lk(g_other_mutex);
    g_other[addr] = fn;
}

bool seal_native_text() noexcept {try{
    auto mutation=native_text_seal.lock();
    if(!g_text_table||!native_text_seal.seal())return false;
    if(!sealed_text_table)sealed_text_table=g_text_table;
    return sealed_text_table==g_text_table;
}catch(...){return false;}}
bool native_text_sealed() noexcept{try{auto mutation=native_text_seal.lock();return native_text_seal.current()&&sealed_text_table&&sealed_text_table==g_text_table;}catch(...){return false;}}

PpcFunc lookup(uint32_t addr) {
    if (addr - kTextBase < kTextSize) return g_text_table[(addr - kTextBase) >> 2];
    if (addr - kSlotBase < kSlotSize && !(addr & 3)) return g_slot_table[(addr - kSlotBase) >> 2].load(std::memory_order_relaxed);
    if (addr - mem::kHleFuncBase < kHostSize && !(addr & 7))
        return g_host_table[(addr - mem::kHleFuncBase) >> 3].load(std::memory_order_relaxed);
    if (auto* slot = far_slot(addr)) return slot->load(std::memory_order_relaxed);
    std::shared_lock lk(g_other_mutex);
    auto it = g_other.find(addr);
    return it == g_other.end() ? nullptr : it->second;
}

std::vector<std::pair<uint32_t, std::string>> host_functions() {
    std::shared_lock lk(g_other_mutex);
    std::vector<std::pair<uint32_t, std::string>> v(g_host_names.begin(), g_host_names.end());
    std::sort(v.begin(), v.end());
    return v;
}

uint32_t register_host(PpcFunc fn, const char* name) {
    uint32_t a = g_next_host.fetch_add(8);
    set(a, fn);
    std::unique_lock lk(g_other_mutex);
    g_host_names[a] = name;
    return a;
}
}  // namespace dispatch

extern "C" void ppc_host_call(Cpu* c, PpcFunc fn) {
    exception_report::boundary<GuestExit>("native game callback", [&] { fn(c); });
}

// checking build of the recompiler's register locals (WWHD_RECOMP_NONLEAF_CHECK=1): a callee changed
// a callee-saved register (reg 32+n: f n), which the Switch build assumes never happens
extern "C" void ppc_keep_failed(Cpu* c, int reg, uint32_t fn) {
    fatal("callee-saved %s%d changed across a call in %08X (lr=%08X)", reg < 32 ? "r" : "f", reg % 32, fn, c->lr);
}

// (scbl-nx) a call through a pointer that is no function, mostly a virtual call on a freed object: what the
// registers point to and the game's call chain go into the log first
[[noreturn]] static void bad_branch(Cpu* c, uint32_t pc) {
    auto readable = [](uint32_t a, uint32_t bytes) {
        return !(a & 3) && a >= mem::kMem2Start && a < mem::kMem2End && bytes <= mem::kMem2End - a;
    };
    auto dump = [&](const char* what, uint32_t a, uint32_t lines) {
        if (!readable(a, lines * 32)) return;
        LOG("[bad call] %s", what);
        for (uint32_t i = 0; i < lines; i++, a += 32)
            LOG("[bad call]   %08X: %08X %08X %08X %08X %08X %08X %08X %08X", a, ld32(a), ld32(a + 4), ld32(a + 8),
                ld32(a + 12), ld32(a + 16), ld32(a + 20), ld32(a + 24), ld32(a + 28));
    };
    for (int i = 0; i < 32; i += 8)
        LOG("[bad call] r%-2d %08X %08X %08X %08X %08X %08X %08X %08X", i, c->r[i], c->r[i + 1], c->r[i + 2], c->r[i + 3],
            c->r[i + 4], c->r[i + 5], c->r[i + 6], c->r[i + 7]);
    dump("object (r3)", c->r[3], 10);
    // the engine's objects keep their vtable at +0x28, other classes mostly at +0
    for (uint32_t at : {0x28u, 0u})
        if (readable(c->r[3] + at, 4)) dump(at ? "vtable (r3+28)" : "vtable (r3+0)", ld32(c->r[3] + at), 8);
    if (c->r[31] != c->r[3]) dump("r31", c->r[31], 4);
    uint32_t sp = c->r[1];
    for (int i = 0; i < 24 && readable(sp, 8); i++) {
        const uint32_t next = ld32(sp);
        if (next <= sp || !readable(next, 8)) break;
        LOG("[bad call] called from %08X (frame %08X)", ld32(next + 4), next);
        sp = next;
    }
    fatal("indirect branch to unknown address %08X (lr=%08X ctr=%08X)", pc, c->lr, c->ctr);
}

extern "C" void ppc_dispatch(Cpu* c) {
    if (mainprof::on(c)) mainprof::bump(mainprof::g_dispatches);
    PpcFunc f = dispatch::lookup(c->pc);
    if (!f) bad_branch(c, c->pc);
    if (c->pc - dispatch::kSlotBase < dispatch::kSlotSize ||
        c->pc - mem::kHleFuncBase < dispatch::kHostSize) {
        ppc_host_call(c, f);
        return;
    }
    MUSTTAIL return f(c);
}

// (this fork) host targets (imports, HLE, native callbacks) go through ppc_host_call like ppc_dispatch's,
// and are not remembered: a call site's cache would skip that boundary
static bool host_target(uint32_t pc) {
    return pc - dispatch::kSlotBase < dispatch::kSlotSize || pc - mem::kHleFuncBase < dispatch::kHostSize;
}
static void ppc_return_now(Cpu*) {}

// PPC_IJUMP's slow path: look the target up and remember it in the jump site's entry
extern "C" PpcFunc ppc_ijump_resolve(Cpu* c, uint64_t* slot) {
    const uint32_t pc = c->pc;
    PpcFunc f = dispatch::lookup(pc);
    if (!f) bad_branch(c, pc);
    if (host_target(pc)) {  // a tail jump: the call, then straight back to the jump site's caller
        ppc_host_call(c, f);
        return ppc_return_now;
    }
    const intptr_t off = (intptr_t)f - (intptr_t)&ppc_dispatch;
    if (off == (intptr_t)(int32_t)off) {  // the newest target first, the previous one second (ppc.h)
        __atomic_store_n(&slot[1], __atomic_load_n(&slot[0], __ATOMIC_RELAXED), __ATOMIC_RELAXED);
        __atomic_store_n(&slot[0], (uint64_t)pc << 32 | (uint32_t)(int32_t)off, __ATOMIC_RELAXED);
    }
    return f;
}

// PPC_ICALL's slow path: look the target up, remember it in the call site's entry, call it
extern "C" void ppc_icall_miss(Cpu* c, uint64_t* slot) {
    const uint32_t pc = c->pc;
    PpcFunc f = dispatch::lookup(pc);
    if (!f) bad_branch(c, pc);
    if (host_target(pc)) {
        ppc_host_call(c, f);
        return;
    }
    const intptr_t off = (intptr_t)f - (intptr_t)&ppc_dispatch;
    if (off == (intptr_t)(int32_t)off) {  // the newest target first, the previous one second (ppc.h)
        __atomic_store_n(&slot[1], __atomic_load_n(&slot[0], __ATOMIC_RELAXED), __ATOMIC_RELAXED);
        __atomic_store_n(&slot[0], (uint64_t)pc << 32 | (uint32_t)(int32_t)off, __ATOMIC_RELAXED);
    }
    f(c);
}

#if defined(__SWITCH__) && defined(PPC_BASE_REG)
// WWHD_SWITCH_BASE_REG: game code finds the guest memory base in x28 (ppc.h). Every way from host
// code into game code passes here (thread entries, alarms, audio and other callbacks, mods); the
// previous x28 comes back afterwards, also when an exception (GuestExit) leaves, so a library that
// calls the runtime back gets its own value again.
struct GuestBaseScope {
    uint64_t old;
    GuestBaseScope() { __asm__ volatile("mov %0, x28\n\tmov x28, %1" : "=&r"(old) : "r"(ppc_mem_base_var)); }
    ~GuestBaseScope() { __asm__ volatile("mov x28, %0" : : "r"(old)); }
};
#else
struct GuestBaseScope {};
#endif

// checking builds of the recompiler (tools/recomp/recomp.py): WWHD_RECOMP_CR_CHECK=1 poisons the CR
// bits the liveness pass drops, and reading one stops here
extern "C" void ppc_cr_poisoned(Cpu* c, int bit, uint32_t addr) {
    fatal("CR liveness: bit %d read at %08X without a live store (lr=%08X)", bit, addr, c->lr);
}

uint32_t guest_call(Cpu* c, uint32_t fn, std::initializer_list<uint32_t> args) {
    GuestBaseScope base;
    uint32_t save_lr = c->lr, save_ctr = c->ctr, save_sp = c->r[1];
    // open a minimal frame so the callee's LR save slot doesn't clobber our caller's frame
    c->r[1] -= 0x40;
    st32(c->r[1], save_sp);
    int i = 3;
    for (uint32_t a : args) c->r[i++] = a;
    c->lr = 0;
    c->pc = fn;
    ppc_dispatch(c);
    c->r[1] = save_sp;
    c->lr = save_lr;
    c->ctr = save_ctr;
    return c->r[3];
}

extern "C" void ppc_unimplemented(Cpu* c, uint32_t addr, uint32_t insn) {
    fatal("unimplemented instruction %08X at %08X (lr=%08X)", insn, addr, c->lr);
}

extern "C" void ppc_trap(Cpu* c, uint32_t addr) {
    // (scbl-nx) every register and the guest call chain, for the game's asserts
    for (int i = 0; i < 32; i += 4)
        LOG("[trap] r%-2d %08X %08X %08X %08X", i, c->r[i], c->r[i + 1], c->r[i + 2], c->r[i + 3]);
    char chain[256];
    int n = snprintf(chain, sizeof chain, "[trap] calls: %08X", c->lr);
    for (uint32_t sp = c->r[1], k = 0; k < 10 && sp >= 0x10000; k++) {
        uint32_t prev = ld32(sp);
        if (!prev || prev <= sp) break;
        n += snprintf(chain + n, sizeof chain - n, " <- %08X", ld32(prev + 4));
        sp = prev;
    }
    LOG("%s", chain);
    log_flush();
    fatal("guest trap at %08X (lr=%08X r3=%08X)", addr, c->lr, c->r[3]);
}

// ---------------------------------------------------------------- HLE registry
static std::vector<HleReg*>& hle_registry() {
    static std::vector<HleReg*> r;
    return r;
}
HleReg::HleReg(const char* l, const char* n, PpcFunc f) : lib(l), name(n), fn(f) { hle_registry().push_back(this); }

PpcFunc hle_find(const char* lib, const char* name) {
    std::string l = lib;
    if (l.size() > 4 && l.substr(l.size() - 4) == ".rpl") l.resize(l.size() - 4);
    for (HleReg* r : hle_registry())
        if (l == r->lib && strcmp(name, r->name) == 0) return r->fn;
    return nullptr;
}

PpcFunc hle_find_any(const char* name) {
    for (HleReg* r : hle_registry())
        if (strcmp(name, r->name) == 0) return r->fn;
    return nullptr;
}

extern "C" void hle_unimplemented(Cpu* c, const char* lib, const char* name) {
    static std::mutex m;
    static std::unordered_map<std::string, int> seen;
    {
        std::lock_guard<std::mutex> lk(m);
        int& n = seen[std::string(lib) + "." + name];
        if (n++ < 3)
            log_msg("[hle] unimplemented %s.%s(%08X, %08X, %08X, %08X) lr=%08X", lib, name, c->r[3], c->r[4], c->r[5],
                    c->r[6], c->lr);
    }
    c->r[3] = 0;
}

// (scbl-nx) the lwarx/stwcx. reservation generations (ppc.h)
extern "C" {
uint32_t g_ppc_res_gen[PPC_RES_BUCKETS];
uint8_t g_ppc_res_lock[PPC_RES_BUCKETS];
}
