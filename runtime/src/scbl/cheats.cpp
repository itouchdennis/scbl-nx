// (scbl-nx) The cheats (SCBL_CHEATS=1: rows on the pause menu's Extras page, settings_menu.cpp) and test aids.
//
// The cheats use the game's own switches, on the local player only, in the story and co-op, never in Spies vs. Mercs:
// - invincible: ACharacterControl::ToggleInvincible sets 0x20000000 at AEPawn+0x4EC (UHealthSystem::TakeDamage leaves)
// - invisible: AEPlayerPawn::SetIsValidEnemy(false), as the missions' scripts do: the enemies also forget a Sam they had
//   seen. (AEPawn::SetInvisible, the console's ToggleInvisible, is read only by Spies vs. Mercs: the guards kept shooting)
// - ammo: ABasicWeapon::SetAmmoUnlimited sets 0x2000 at UWeaponFiringComponent+0xF0 (the spare ammo is never used up);
//   the second step also keeps the magazine full
// - gadgets: UPlayerInventory::RefillGadgets, what the weapon stash does
// - Mark & Execute: the always-available bit of UEPLMarkManager, and a full UEPLExecuteGauge
// - money: EchelonUtils::GiveGoodProfileMoney (it stays in the save)
// They are applied after ACharacterControl::Tick (02E018F4): on the game's main thread, once a frame.
// SCBL_INVINCIBLE=1: invincible from the start, without the menu rows.
//
// SCBL_TEST_RELOAD_S=<n>: loads the last checkpoint again every n seconds of play, through the game's own
// request bit (UGameEngine::Tick looks at 0x1000 in UGameEngine+0x1E8 and 0x80000000 in +0x340).
#include "cheats.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <string>
#include <vector>

#include "runtime.h"

namespace cheats {
uint32_t g_main_thread = 0;
namespace {
constexpr uint32_t kEngine = 0x10AB2A0C;  // -> UGameEngine
constexpr uint32_t kIsLocalPlayer = 0x0253234C;       // APlayerController::IsLocalPlayer()
constexpr uint32_t kSetIsValidEnemy = 0x02F65154;     // AEPlayerPawn::SetIsValidEnemy(int): 0x10000000 at +0xA84
constexpr uint32_t kSetGaugeLevel = 0x03603ADC;       // UEPLExecuteGauge::SetGaugeLevel(float)
constexpr uint32_t kRefillGadgets = 0x02F80398;       // UPlayerInventory::RefillGadgets()
constexpr uint32_t kGiveMoney = 0x02EC25D0;           // EchelonUtils::GiveGoodProfileMoney(int)
constexpr uint32_t kClipCapacity = 0x02AB3CB8;        // UWeaponFiringComponent::GetModifiedClipCapacity()
constexpr uint32_t kPawn = 0x530, kPlayerPawn = 0x534;  // in ACharacterControl: its AEPawn, the same as an AEPlayerPawn
constexpr uint32_t kMarkManager = 0x1420, kInventory = 0x1424;  // in AEPlayerPawn
constexpr uint32_t kFiring = 0x758;                   // in ABasicWeapon: its UWeaponFiringComponent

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
    static std::atomic<uint32_t> count{0};
    const uint32_t n = count.fetch_add(1, std::memory_order_relaxed);
    reload_tick(n);
    collect_tick(c, n);
    unload_tick(c, n);
}

// ---- the cheats ----
bool menu_enabled() {
    static const bool on = getenv("SCBL_CHEATS") && *getenv("SCBL_CHEATS") == '1';
    return on;
}

namespace {
struct State {
    int level[kCount] = {};
    State() {
        const char* e = getenv("SCBL_INVINCIBLE");
        if (e && *e == '1') level[kInvincible] = 1;
        // SCBL_TEST_CHEATS=<one digit per cheat, as in the enum>: these from the start
        if (const char* t = getenv("SCBL_TEST_CHEATS"))
            for (int i = 0; i < kCount && t[i]; i++)
                if (t[i] > '0') level[i] = t[i] - '0';
    }
};
// (made at the first use: on the Switch env.txt is read after the static constructors)
State& state() {
    static State s;
    return s;
}

// A bit the cheat keeps set while it is on. Turned off, it is cleared only where the cheat set it: the game's own scripts
// use the same switches.
struct Bit {
    uint32_t offset, mask;
    std::vector<uint32_t> set{};  // the objects

    void apply(uint32_t object_, bool on) {
        const uint32_t v = ld32(object_ + offset);
        auto it = set.begin();
        while (it != set.end() && *it != object_) ++it;
        if (on && !(v & mask)) {
            st32(object_ + offset, v | mask);
            if (it == set.end()) {
                if (set.size() >= 32) set.erase(set.begin());  // (long gone levels' weapons)
                set.push_back(object_);
            }
        } else if (!on && it != set.end()) {
            st32(object_ + offset, v & ~mask);
            set.erase(it);
        }
    }
};
Bit g_invincible{0x4EC, 0x20000000}, g_ammo{0xF0, 0x2000}, g_execute{0x38, 0x00800000};

// the game mode allows them: AGameInfo::IsAdversarialGameMode is true for modes 6 to 10; 1 is the plane between the missions,
// where Sam carries no equipment
bool mode_allows(uint32_t pawn) {
    const uint32_t world = ld32(pawn + 0x148);
    const uint32_t game = object(world) ? ld32(world + 0x6D8) : 0;
    if (!object(game)) return false;
    const uint32_t mode = ld8(game + 0x384);
    return mode != 1 && (mode < 6 || mode > 10);
}

void apply(Cpu* c, uint32_t pawn, bool player, uint32_t n) {
    g_invincible.apply(pawn, state().level[kInvincible]);
    if (!player) return;
    static uint32_t hidden = 0;  // the pawn the cheat took from the enemies' list
    const bool valid = ld32(pawn + 0xA84) & 0x10000000;
    if (state().level[kInvisible] ? valid : hidden == pawn && !valid) {
        hidden = valid ? pawn : 0;
        guest_call(c, kSetIsValidEnemy, {pawn, uint32_t(!valid)});
        LOG("[cheat] %s for the enemies", valid ? "invisible" : "visible");
    }
    const uint32_t inventory = ld32(pawn + kInventory);
    if (object(inventory)) {
        for (uint32_t slot = 0x54; slot <= 0x5C; slot += 4) {
            const uint32_t weapon = ld32(inventory + slot);
            const uint32_t firing = object(weapon) ? ld32(weapon + kFiring) : 0;
            if (!object(firing)) continue;
            g_ammo.apply(firing, state().level[kAmmo]);
            if (state().level[kAmmo] < 2) continue;
            const uint32_t ammo = ld32(firing + 0x158), num = ld32(firing + 0x15C);  // FAmmoCount: ?, magazine, spare
            if (!object(ammo) || num > 16) continue;
            const uint32_t capacity = guest_call(c, kClipCapacity, {firing});
            if (capacity && capacity < 1000)
                for (uint32_t i = 0; i < num; i++)
                    if (ld32(ammo + i * 12 + 4) < capacity) st32(ammo + i * 12 + 4, capacity);
        }
        if (state().level[kGadgets] && n % 60 == 0) guest_call(c, kRefillGadgets, {inventory});
    }
    const uint32_t marks = ld32(pawn + kMarkManager);
    if (object(marks)) {
        g_execute.apply(marks, state().level[kExecute]);
        const uint32_t gauge = ld32(marks + 0x174);
        if (state().level[kExecute] && object(gauge) && ldf32(gauge + 0x30) < 1.0) {
            c->f[1].ps0 = c->f[1].ps1 = 1.0;
            guest_call(c, kSetGaugeLevel, {gauge});
        }
    }
}
}  // namespace

int level(int cheat) { return state().level[cheat]; }

void set_level(Cpu* c, int cheat, int value) {
    static const char* const names[kCount] = {"invincible", "invisible", "ammo", "gadgets", "mark & execute", "money"};
    state().level[cheat] = value;
    LOG("[cheat] %s: %d", names[cheat], value);
    if (cheat == kMoney && value) guest_call(c, kGiveMoney, {100000});
}
}  // namespace cheats

extern "C" void f_02E018F4_orig(Cpu* c);
// ACharacterControl::Tick(float, ELevelTick)
extern "C" void hook_02E018F4(Cpu* c) {
    const uint32_t control = c->r[3];
    f_02E018F4_orig(c);
    using namespace cheats;
    static bool used = false;  // once a cheat was on (off has to be applied too)
    for (int i = 0; i < kMoney; i++) used |= state().level[i] != 0;
    if (!used) return;
    const Cpu saved = *c;
    c->r[1] = (c->r[1] - 0x200) & ~0xFu;
    static uint32_t n = 0, last = 0;
    if (guest_call(c, kIsLocalPlayer, {control})) {
        const uint32_t pawn = ld32(control + kPawn);
        if (object(pawn) && mode_allows(pawn)) {
            const bool player = ld32(control + kPlayerPawn) == pawn;
            if (pawn != last) LOG("[cheat] the player is %08X%s", pawn, player ? "" : " (not Sam)");
            last = pawn;
            apply(c, pawn, player, n++);
        }
    }
    const uint8_t preempt = c->preempt;  // the scheduler's request may have come meanwhile
    *c = saved;
    c->preempt = preempt;
}
