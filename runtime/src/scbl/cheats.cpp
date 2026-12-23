// (scbl-nx) Test aids. SCBL_TEST_RELOAD_S=<n>: loads the last checkpoint again every n seconds of play, through the game's own
// request bit (UGameEngine::Tick looks at 0x1000 in UGameEngine+0x1E8 and 0x80000000 in +0x340).
// SCBL_INVINCIBLE=1: the player takes no damage, for testing a level's later parts. The game has the switch itself:
// ACharacterControl::ToggleInvincible sets 0x20000000 at AEPawn+0x4EC, and UHealthSystem::TakeDamage leaves when it is set.
#include "cheats.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <string>

#include "runtime.h"

namespace cheats {
uint32_t g_main_thread = 0;
namespace {
constexpr uint32_t kGetLocalPlayerACharCtrl = 0x027B1C44;  // UI::GetLocalPlayerACharCtrl()
constexpr uint32_t kEngine = 0x10AB2A0C;  // -> UGameEngine
constexpr uint32_t kPawn = 0x530, kFlags = 0x4EC, kInvincible = 0x20000000;

bool object(uint32_t p) { return !(p & 3) && p >= mem::kMem2Start && p < mem::kMem2End - 0x1000; }
}  // namespace

// SCBL_TEST_GC_S=<n>: a garbage collection every n seconds, started as UObject::StaticProcessAsyncWork does after a load
static void collect_tick(Cpu* c, uint32_t n) {
    static const char* const e = getenv("SCBL_TEST_GC_S");
    if (!e || n % 64 || threads::current_thread() != g_main_thread) return;
    static auto next = std::chrono::steady_clock::now();
    if (std::chrono::steady_clock::now() < next || ld32(0x10AB2998)) return;  // (one is running, or a load is)
    next = std::chrono::steady_clock::now() + std::chrono::milliseconds((int64_t)(atof(e) * 1000));
    const Cpu saved = *c;
    c->r[1] = (c->r[1] - 0x200) & ~0xFu;
    guest_call(c, 0x0212834C, {0, 0x0C000100, 1, 0});  // UObject::CollectGarbageAsync
    const uint8_t preempt = c->preempt;
    *c = saved;
    c->preempt = preempt;
}

// SCBL_TEST_UNLOAD_S=<n>: unloads another part of the level every n seconds, as a level's scripts do
// (ULevel::AsyncLevelUnload), for the crash after it (scbl/gc.cpp)
static void unload_tick(Cpu* c, uint32_t n) {
    static const char* const e = getenv("SCBL_TEST_UNLOAD_S");
    if (!e || n % 64 || threads::current_thread() != g_main_thread) return;
    static auto next = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    if (std::chrono::steady_clock::now() < next || ld32(0x10AB2998)) return;
    next = std::chrono::steady_clock::now() + std::chrono::milliseconds((int64_t)(atof(e) * 1000));
    const uint32_t engine = ld32(kEngine);
    const uint32_t level = object(engine) ? ld32(engine + 0x190) : 0;
    if (!object(level) || !(ld32(level + 0x520) & 0x00800000)) return;
    constexpr uint32_t kStatus = 0x1107A958, kStatusSize = 0x28;  // by sublevel number: +0 state, +8 its ULevel
    std::string states;
    int pick = -1;
    for (int i = 0; i < 64; i++) {
        const uint32_t s = kStatus + i * kStatusSize, state = ld32(s), sub = ld32(s + 8);
        if (!state && !sub) continue;
        states += " " + std::to_string(i) + ":" + std::to_string(state) + (sub ? "+" : "");
        if (pick < 0 && state && state != 3 && object(sub)) pick = i;
    }
    LOG("[test] level parts (number:state, + = in memory):%s; unloading %d", states.c_str(), pick);
    if (pick < 0) return;
    const Cpu saved = *c;
    c->r[1] = (c->r[1] - 0x200) & ~0xFu;
    guest_call(c, 0x02648D18, {level, (uint32_t)pick, 0, 0});
    const uint8_t preempt = c->preempt;
    *c = saved;
    c->preempt = preempt;
}

static void reload_tick(uint32_t n) {
    static const char* const e = getenv("SCBL_TEST_RELOAD_S");
    if (!e || n % 64) return;
    using clock = std::chrono::steady_clock;
    static std::atomic<int64_t> next{0};
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(clock::now().time_since_epoch()).count();
    int64_t due = next.load();
    if (now < due || !next.compare_exchange_strong(due, now + (int64_t)(atof(e) * 1000)) || !due) return;
    const uint32_t engine = ld32(kEngine);
    if (!object(engine)) return;
    static int count = 0;
    LOG("[test] checkpoint reload %d", ++count);
    st32(engine + 0x1E8, ld32(engine + 0x1E8) | 0x1000);  // the last checkpoint (RestartMapAtLastCheckpoint)
    st32(engine + 0x340, ld32(engine + 0x340) | 0x80000000u);
}

void tick(Cpu* c) {
    static const bool on = getenv("SCBL_INVINCIBLE") && *getenv("SCBL_INVINCIBLE") == '1';
    static std::atomic<uint32_t> count{0};
    const uint32_t n = count.fetch_add(1, std::memory_order_relaxed);
    reload_tick(n);
    collect_tick(c, n);
    unload_tick(c, n);
    if (!on || n % 64) return;
    const Cpu saved = *c;
    c->r[1] = (c->r[1] - 0x200) & ~0xFu;
    const uint32_t control = guest_call(c, kGetLocalPlayerACharCtrl, {});
    const uint8_t preempt = c->preempt;  // the scheduler's request may have come meanwhile
    *c = saved;
    c->preempt = preempt;
    if (!object(control)) return;
    const uint32_t pawn = ld32(control + kPawn);
    if (!object(pawn)) return;
    const uint32_t flags = ld32(pawn + kFlags);
    if (flags & kInvincible) return;
    st32(pawn + kFlags, flags | kInvincible);
    LOG("[cheat] the player (%08X) is invincible", pawn);
}
}  // namespace cheats
