// (scbl-nx) UObject::ProcessAsyncCollectGarbage(float seconds): the engine marks the objects still in use and frees the
// others in slices, one per frame, each as long as the frame has time left.
//
// One log line per collection (SCBL_GC_LOG=0: none).
//
// The crash on a freed object at a change of level parts (console, lr 02128AE0, three times on 2026-12-23): a collection
// freed objects still in use, the next one followed a reference to one of them. The cause is the game's: the collector
// shares its first pass over all objects (all marked unused, those always kept listed) with a helper thread and waits for
// its "done" event, but AsyncGCWorkerThread::Init creates that event signaled. Each wait then takes the signal of the job
// before and returns at once, so the marking may start while the helper is still working: always-kept objects are missing
// from the list, and what only they refer to is freed. It goes well as long as the helper gets a core at once. Shown on a PC
// with a helper made late (SCBL_TEST_GC_LATE_MS): 1439 objects missed, 31 references to freed objects in the next
// collection, or the game stopped; none with the real wait. Here the event is reset before a collection's first pass
// (SCBL_GC_WAIT=0: not).
//
// Each reference the collector follows is checked as well: an object still alive is at its index in the engine's object
// table (GObjects). One that is not is reported, cleared as the collector itself does for objects marked for deletion, and
// not followed. SCBL_GC_CHECK=0: not checked, 1: reported only.
//
// SCBL_GC_MARK_AT_ONCE=1: marking is finished in the frame it starts in, one frame of 114-130 ms on the console. It was
// thought to be the cause that marking in slices misses references the game moves meanwhile; the crash came with it too.
#include <chrono>
#include <cstdlib>
#include <string>
#include <thread>

#include "cheats.h"
#include "runtime.h"

namespace render {
uint64_t frame_count();
}

extern "C" void f_021283DC_orig(Cpu* c);
extern "C" void f_02119AF0_orig(Cpu* c);
extern "C" void f_02126FC4_orig(Cpu* c);

namespace {
constexpr uint32_t kState = 0x10AB2998;     // 3 from UObject::CollectGarbageAsync until the collection's last slice, then 0
constexpr uint32_t kVisited = 0x10ABA6B8;   // how many objects of the list below marking has visited
constexpr uint32_t kListed = 0x10DB6B70;    // the list's length; it grows while marking finds more
constexpr float kMarkSlice = 0.002f;        // seconds; the last one may run on into the next phase for that long

constexpr uint32_t kFirstPass = 0x10AB29A8;  // 1: the collection's first pass is still to come
constexpr uint32_t kWorker = 0x10ABA6E8;     // -> AsyncGCWorkerThread: +6B4 its "done" event
constexpr uint32_t kWorkerList = 0x10DB7B88; // the objects the helper found
constexpr uint32_t kList = 0x10DB6B6C;       // TArray<UObject*>: data, length
constexpr uint32_t kObjects = 0x10DB6AF8;    // GObjects, the same
constexpr uint32_t kFullName = 0x0211B024;   // UObject::GetFullName(char* buffer)
constexpr uint32_t kNames = 0x10D66AA4;      // the names' table: entries' characters at +8
// UObject: +4 index << 12 | flags, +18 outer, +1C flags, +20 name (index in the low 18 bits), +24 class, +28 vtable

// the objects destroyed lately, by address, for the report
struct Freed { uint32_t at, name, cls, outer; uint64_t frame; };
Freed g_freed[1 << 15];
Freed& freed_slot(uint32_t at) { return g_freed[(at >> 4 ^ at >> 19) & 0x7FFF]; }

uint32_t g_collections = 0;
uint32_t g_merged = 0;  // objects of the helper's list the main thread took over

bool in_ram(uint32_t a, uint32_t bytes) { return !(a & 3) && a >= 0x10000000 && a < mem::kMem2End && bytes <= mem::kMem2End - a; }
bool alive(uint32_t obj) {
    if (!in_ram(obj, 0x40)) return false;
    const uint32_t index = ld32(obj + 4) >> 12;
    return index < ld32(kObjects + 4) && ld32(ld32(kObjects) + index * 4) == obj;
}
uint32_t name_of(uint32_t obj) { return in_ram(obj, 0x40) ? ld32(obj + 0x20) & 0x3FFFF : 0; }
std::string text_at(uint32_t a) {
    std::string s;
    for (uint8_t ch; s.size() < 200 && (ch = ld8(a)); a++) s += ch >= 32 && ch < 127 ? char(ch) : '?';
    return s;
}
std::string name_text(uint32_t name) {
    const uint32_t entry = name < ld32(kNames + 4) ? ld32(ld32(kNames) + name * 4) : 0;
    return in_ram(entry, 12) ? text_at(entry + 8) : "?";
}
std::string full_name(Cpu* c, uint32_t obj) {
    if (!alive(obj)) return "(not an object)";
    Cpu saved = *c;
    const std::string s = text_at(guest_call(c, kFullName, {obj, 0}));
    *c = saved;
    return s;
}
void report(Cpu* c, uint32_t ref, uint32_t obj) {
    const uint32_t visited = ld32(kVisited), holder = visited ? ld32(ld32(kList) + (visited - 1) * 4) : 0;
    LOG("[gc] %s refers to a freed object: %08X at %08X (holder %08X%+d), object %u of %u visited", full_name(c, holder).c_str(),
        obj, ref, holder, int(ref - holder), visited, ld32(kListed));
    const Freed f = freed_slot(obj);
    if (f.at == obj)
        LOG("[gc]   it was %s %s in %s, destroyed in frame %llu, now %llu", name_text(f.cls).c_str(), name_text(f.name).c_str(),
            name_text(f.outer).c_str(), (unsigned long long)f.frame, (unsigned long long)render::frame_count());
}

void reset_done_event(Cpu* c) {
    const uint32_t worker = ld32(kWorker);
    if (!worker) return;
    const Cpu saved = *c;
    c->r[3] = ld32(worker + 0x6B4);
    hle_find("coreinit", "OSResetEvent")(c);
    *c = saved;
}

bool marking() { return ld32(kState) == 3 && (int32_t)ld32(kVisited) < (int32_t)ld32(kListed); }
double ms_since(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}
}  // namespace

extern "C" void hook_021283DC(Cpu* c) {
    static const char* const slice = getenv("SCBL_GC_SLICE_US");
    static const bool at_once = getenv("SCBL_GC_MARK_AT_ONCE") && *getenv("SCBL_GC_MARK_AT_ONCE") == '1';
    static const bool log = !getenv("SCBL_GC_LOG") || *getenv("SCBL_GC_LOG") != '0';
    static const bool wait_for_helper = !getenv("SCBL_GC_WAIT") || *getenv("SCBL_GC_WAIT") != '0';
    static uint32_t slices = 0;  // (only the game's main thread collects)
    static double total = 0, longest = 0, mark = 0;
    static uint64_t first = 0;
    if (!slices) first = render::frame_count();
    cheats::g_main_thread = threads::current_thread();
    if (slice && *slice) c->f[1].ps0 = c->f[1].ps1 = (float)(atof(slice) * 1e-6);
    const auto t0 = std::chrono::steady_clock::now();
    if (wait_for_helper && ld32(kFirstPass)) reset_done_event(c);
    f_021283DC_orig(c);
    if (at_once && marking()) {
        do {
            c->f[1].ps0 = c->f[1].ps1 = kMarkSlice;
            f_021283DC_orig(c);
        } while (marking());
        mark = ms_since(t0);
    }
    if (!log) return;
    const double ms = ms_since(t0);
    slices++, total += ms;
    if (ms > longest) longest = ms;
    // (the helper's objects missing from the list, and objects in use marked unused again, as the purge begins)
    static uint32_t missing = 0, unmarked = 0;
    static bool counted = false;
    if (!counted && ld32(kState) == 3 && !ld32(kFirstPass) && !marking()) {
        counted = true;
        missing = ld32(kWorkerList + 4) - g_merged;
        for (uint32_t i = 0, list = ld32(kList), n = ld32(kListed); i < n; i++) unmarked += ld32(ld32(list + i * 4) + 0x1C) >> 1 & 1;
    }
    if (!ld32(kState)) {
        LOG("[gc] a collection: %u slices in %llu frames, %.1f ms in all, longest %.1f ms, marking at once %.1f ms, objects of the helper missed %d, in use but marked unused %u", slices,
            (unsigned long long)(render::frame_count() - first + 1), total, longest, mark, (int)missing, unmarked);
        g_collections++;
        counted = false, g_merged = missing = unmarked = 0;
        slices = 0, total = longest = mark = 0;
    }
}

// UObject::~UObject
extern "C" void hook_02119AF0(Cpu* c) {
    if (const uint32_t obj = c->r[3]; in_ram(obj, 0x40))
        freed_slot(obj) = {obj, name_of(obj), name_of(ld32(obj + 0x24)), name_of(ld32(obj + 0x18)), render::frame_count()};
    f_02119AF0_orig(c);
}

// TArray<UObject*>::AddItem(this, UObject* const& reference), the collector's own copy of it
extern "C" void hook_02126FC4(Cpu* c) {
    // SCBL_TEST_GC_LATE_MS=<n>: in every second collection the helper pauses that long before every 500th object it lists,
    // from object SCBL_TEST_GC_LATE_FROM on, as on a busy console
    static const uint32_t late_from = getenv("SCBL_TEST_GC_LATE_FROM") ? atoi(getenv("SCBL_TEST_GC_LATE_FROM")) : 0;
    static const int late = getenv("SCBL_TEST_GC_LATE_MS") ? atoi(getenv("SCBL_TEST_GC_LATE_MS")) : 0;
    if (late && g_collections % 2 == 0 && c->r[3] == kWorkerList && ld32(kWorkerList + 4) >= late_from &&
        ld32(kWorkerList + 4) % 500 == 0)
        std::this_thread::sleep_for(std::chrono::milliseconds(late));
    static const int check = getenv("SCBL_GC_CHECK") ? atoi(getenv("SCBL_GC_CHECK")) : 2;
    if (check && c->r[3] == kList) {
        const uint32_t ref = c->r[4], obj = ld32(ref);
        if (ref - ld32(kWorkerList) < ld32(kWorkerList + 4) * 4) g_merged++;
        if (!alive(obj)) {
            static int reports = 0;
            if (reports++ < 40) report(c, ref, obj);
            if (check > 1) {
                st32(ref, 0);
                return;
            }
        }
    }
    f_02126FC4_orig(c);
}
