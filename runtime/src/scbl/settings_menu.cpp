// (scbl-nx) The port's settings as rows of the game's own pause menu: Options > Video and UI (docs/settings-menu.md).
//
// The game builds that screen in UI::ScenePause::SetupScreenVideoAndUI (028C8A9C): ListBox::AddItem for each row,
// ListBox::EndUpdate, then for each cycler row its values (MenuCyclerData: a text and a number) and its selection.
// While the game's function runs, the hook on ListBox::EndUpdate (02761FB4) adds the port's rows after the game's;
// after it, the port gives them their values the way the game does. A change (left / right: the cycler's
// IncrementSelection 02789464 / DecrementSelection 027893C8) is applied at once and written to env.txt.
// With SCBL_CHEATS=1 the settings page gets a row "CHEATS", which opens the game's Extras page (SetupScreenExtras 028C95EC;
// the game itself offers it only on the plane). That page gets the cheats' rows the same way (cheats.cpp); in a mission they
// are its only ones. They are not written to env.txt.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "cheats.h"
#include "runtime.h"

extern "C" void f_028C8A9C_orig(Cpu* c);  // UI::ScenePause::SetupScreenVideoAndUI(int)
extern "C" void f_028C95EC_orig(Cpu* c);  // UI::ScenePause::SetupScreenExtras(int)
extern "C" void f_02761FB4_orig(Cpu* c);  // UI::ListBox::EndUpdate()
extern "C" void f_02789464_orig(Cpu* c);  // UI::ListItemMenuCycler::IncrementSelection()
extern "C" void f_027893C8_orig(Cpu* c);  // UI::ListItemMenuCycler::DecrementSelection()

uint32_t mem_default_alloc(uint32_t size, int32_t align);  // hle/coreinit_mem.cpp
void set_game_fxaa(bool on);                               // scbl/graphics_options.cpp
#ifdef __SWITCH__
namespace gfxdk {  // gfx/deko/backend.cpp
void set_fps_counter(int mode);
void set_dynamic_res(bool on);
}
namespace frame_pacing { void set_mode(int m); }  // gfx/deko/frame_pacing.cpp
namespace gfxsw { void set_fsr(bool on); }        // gfx/deko/backend.cpp
#define SCBL_LIVE(x) x
#else
#define SCBL_LIVE(x)  // (the Vulkan renderer: at the next start)
#endif

namespace {

constexpr uint32_t kGetListBox = 0x0278A6FC;   // UI::TieredListBox::GetListBox(int)
constexpr uint32_t kAddItem = 0x02760C6C;      // UI::ListBox::AddItem(const wchar*, void*, eListItemStyles)
constexpr uint32_t kGetListItemWithData = 0x027616E8;  // UI::ListBox::GetListItemWithData(void*)
constexpr uint32_t kCyclerEmpty = 0x028C5074;  // TArray<UI::MenuCyclerData>::Empty(int)
constexpr uint32_t kCyclerAdd = 0x028C5180;    // TArray<UI::MenuCyclerData>::AddZeroedItem(const MenuCyclerData&)
constexpr uint32_t kTStringCtor = 0x02847794;  // TString<wchar>::TString(const wchar*)
constexpr uint32_t kTStringDtor = 0x02845C60;  // TString<wchar>::~TString()
constexpr uint32_t kCyclerStyle = 0x10;        // the game's cycler rows
constexpr uint32_t kButtonStyle = 0x0D;        // and its buttons (user data: the address of the option's number)
constexpr uint32_t kClearItems = 0x027604C4;   // UI::ListBox::ClearItems()
constexpr uint32_t kGetGameMode = 0x027AF690;  // UI::GetGameMode()
constexpr uint32_t kValues = 0x22C, kSelection = 0x24C;  // in a UI::ListItemMenuCycler

bool german() {
    const char* e = getenv("WWHD_LANGUAGE");
    return e && atoi(e) == 3;
}

struct Setting {
    const char* key;                 // env.txt
    const char* de;                  // the row's text
    const char* en;
    std::vector<std::pair<const char*, const char*>> values;  // de, en
    std::vector<const char*> envValues;  // what env.txt gets for each
    int current = 0;
    void (*apply)(int index) = nullptr;  // at once (nullptr: at the next start)
    const char* key2 = nullptr;          // a second env.txt line the row sets (the resolution row: FSR 1)
    std::vector<const char*> env2Values;
};

std::vector<Setting>& settings() {
    static std::vector<Setting> s = [] {
        std::vector<Setting> v;
        v.push_back({"SCBL_SHOW_FPS", "FPS-ANZEIGE", "FPS COUNTER",
                     {{"AUS", "OFF"}, {"AN", "ON"}, {"DETAILS", "DETAILS"}}, {"0", "1", "2"}, 0,
                     [](int i) { (void)i; SCBL_LIVE(gfxdk::set_fps_counter(i)); }});
        v.push_back({"SCBL_FPS", "BILDRATE", "FRAME RATE", {{"30 FPS", "30 FPS"}, {"60 FPS", "60 FPS"}}, {"30", "60"}, 0,
                     [](int i) { (void)i; SCBL_LIVE(frame_pacing::set_mode(i == 1 ? 0 : 1)); }});
        // (at most four rows of the port's: the screen's list has about twelve places, and a longer list scrolled,
        // after which the game put every row's values one place off, its own rows' too, 2026-12-01)
        Setting res{"WWHD_DYNAMIC_RES", "AUFLÖSUNG", "RESOLUTION",
                    {{"NATIV", "NATIVE"}, {"DYNAMISCH", "DYNAMIC"}, {"DYNAMISCH + FSR 1", "DYNAMIC + FSR 1"}}, {"0", "1", "1"}, 2,
                    [](int i) {
                        (void)i;
                        SCBL_LIVE(gfxdk::set_dynamic_res(i >= 1));
                        SCBL_LIVE(gfxsw::set_fsr(i == 2));
                    }};
        res.key2 = "SCBL_FSR";
        res.env2Values = {"0", "0", "1"};
        v.push_back(res);
        v.push_back({"SCBL_FXAA", "KANTENGLÄTTUNG", "ANTI-ALIASING", {{"AUS", "OFF"}, {"AN", "ON"}}, {"0", "1"}, 0,
                     [](int i) { set_game_fxaa(i == 1); }});
        // the current values: from the environment (env.txt)
        for (Setting& st : v) {
            const char* e = getenv(st.key);
            if (!strcmp(st.key, "WWHD_DYNAMIC_RES")) {  // unset: dynamic with FSR 1 (the runtime's defaults)
                const bool dyn = !(e && *e && atof(e) <= 0.0);
                const char* f = getenv("SCBL_FSR");
                const bool fsr = !(f && *f && atoi(f) == 0);
                st.current = !dyn ? 0 : fsr ? 2 : 1;
                continue;
            }
            if (!e || !*e) continue;  // (the row's default index stays)
            for (size_t i = 0; i < st.envValues.size(); i++)
                if (atoi(e) == atoi(st.envValues[i])) st.current = int(i);
        }
        return v;
    }();
    return s;
}

// the cheats' rows, in the order of cheats::Cheat
std::vector<Setting>& cheat_rows() {
    static std::vector<Setting> s = [] {
        const std::vector<std::pair<const char*, const char*>> offOn{{"AUS", "OFF"}, {"AN", "ON"}};
        std::vector<Setting> v;
        v.push_back({nullptr, "CHEAT: UNVERWUNDBAR", "CHEAT: INVINCIBLE", offOn, {}});
        v.push_back({nullptr, "CHEAT: UNSICHTBAR", "CHEAT: INVISIBLE", offOn, {}});
        v.push_back({nullptr, "CHEAT: MUNITION", "CHEAT: AMMO",
                     {{"NORMAL", "NORMAL"}, {"UNENDLICH", "UNLIMITED"}, {"OHNE NACHLADEN", "NO RELOADING"}}, {}});
        v.push_back({nullptr, "CHEAT: GADGETS IMMER VOLL", "CHEAT: GADGETS ALWAYS FULL", offOn, {}});
        v.push_back({nullptr, "CHEAT: AUSFÜHREN IMMER BEREIT", "CHEAT: EXECUTE ALWAYS READY", offOn, {}});
        v.push_back({nullptr, "CHEAT: GELD +100.000", "CHEAT: MONEY +100,000", {{"NEIN", "NO"}, {"JA", "YES"}}, {}});
        return v;
    }();
    return s;
}

// a guest wide string (UTF-16, big-endian), made once per text
uint32_t wide(const char* utf8) {
    static std::vector<std::pair<std::string, uint32_t>> made;
    for (auto& [t, a] : made)
        if (t == utf8) return a;
    std::vector<uint16_t> units;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(utf8); *p;) {
        uint32_t ch = *p++;
        if (ch >= 0xC0 && *p) ch = ((ch & 0x1F) << 6) | (*p++ & 0x3F);  // (two-byte UTF-8: the umlauts)
        units.push_back(uint16_t(ch));
    }
    units.push_back(0);
    const uint32_t a = mem_default_alloc(uint32_t(units.size() * 2), 4);
    if (!a) return 0;
    for (size_t i = 0; i < units.size(); i++) st16(a + uint32_t(2 * i), units[i]);
    made.emplace_back(utf8, a);
    return a;
}

void save_env() {
#ifdef __SWITCH__
    const char* path = "sdmc:/switch/scbl/env.txt";
    std::vector<std::string> lines;
    if (FILE* f = fopen(path, "r")) {
        char line[512];
        while (fgets(line, sizeof line, f)) {
            std::string l = line;
            while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
            bool ours = false;
            for (const Setting& st : settings())
                if (l.rfind(std::string(st.key) + "=", 0) == 0 || (st.key2 && l.rfind(std::string(st.key2) + "=", 0) == 0))
                    ours = true;
            if (!ours) lines.push_back(l);
        }
        fclose(f);
    }
    for (const Setting& st : settings()) {
        lines.push_back(std::string(st.key) + "=" + st.envValues[size_t(st.current)]);
        if (st.key2) lines.push_back(std::string(st.key2) + "=" + st.env2Values[size_t(st.current)]);
    }
    if (FILE* f = fopen(path, "w")) {
        for (const std::string& l : lines) fprintf(f, "%s\n", l.c_str());
        fclose(f);
    }
#endif
}

// one of the game's pages with rows of the port
struct Page {
    std::vector<Setting>& (*rows)();
    void (*changed)(Cpu* c, size_t row);
    // each row's user data: a small guest block of its own (AddItem's void*), by which GetListItemWithData finds the
    // row again. (AddItem returns a counter of the list, not the row's index: after other screens had been opened the
    // rows' values went to the rows two further down, 2026-12-01.) Pressing A on a row makes the game read it as one of
    // its menu's options (PerformPauseOption, 0 to 0x24): it holds a number that is none.
    uint32_t tags[8] = {};
    uint32_t box = 0;       // the list box, while the page is built and after
    std::atomic<uint32_t> cyclers[8] = {};  // (0: none), for the selection hooks
};
constexpr uint32_t kNoOption = 0x7FFFFFFF;
constexpr uint32_t kExtrasOption = 0x1A;             // PerformPauseOption: PushScreen(Extras)
constexpr uint32_t kSettingsEndUpdate = 0x028C706C;  // where SetupScreenSettings (028C6CB0) calls ListBox::EndUpdate
constexpr uint32_t kHub = 1;                         // the game mode on the plane (UI::IsHUBGameMode)

void setting_changed(Cpu* c, size_t row);
void cheat_changed(Cpu* c, size_t row) { cheats::set_level(c, int(row), cheat_rows()[row].current); }

Page g_settingsPage{settings, setting_changed};
Page g_cheatsPage{cheat_rows, cheat_changed};
thread_local Page* t_building = nullptr;  // the page whose SetupScreen function runs
thread_local bool t_added = false;        // its rows are in the list

uint32_t vcall(Cpu* c, uint32_t obj, uint32_t slot, std::initializer_list<uint32_t> args) {
    const uint32_t fn = ld32(ld32(obj + 0x208) + slot);
    std::vector<uint32_t> a{obj};
    a.insert(a.end(), args.begin(), args.end());
    switch (a.size()) {
    case 1: return guest_call(c, fn, {a[0]});
    case 2: return guest_call(c, fn, {a[0], a[1]});
    default: return guest_call(c, fn, {a[0], a[1], a[2]});
    }
}

void setting_changed(Cpu* c, size_t row) {
    (void)c;
    Setting& st = settings()[row];
    const size_t sel = size_t(st.current);
    LOG("[settings] %s = %s (pause menu)", st.key, st.envValues[sel]);
    setenv(st.key, st.envValues[sel], 1);
    if (st.key2) setenv(st.key2, st.env2Values[sel], 1);
    if (st.apply) st.apply(int(sel));
    save_env();
}

void after_change(Cpu* c, uint32_t cycler) {
    if (!cycler) return;
    for (Page* page : {&g_settingsPage, &g_cheatsPage})
        for (size_t i = 0; i < page->rows().size(); i++) {
            if (page->cyclers[i].load() != cycler) continue;
            const Cpu saved = *c;
            // still that row? (the list may have been filled anew, and the cycler's memory be another one's)
            const uint32_t item = guest_call(c, kGetListItemWithData, {page->box, page->tags[i]});
            if (item && vcall(c, item, 0x28C, {}) == cycler) {
                Setting& st = page->rows()[i];
                const int sel = int(ld32(cycler + kSelection));
                if (sel >= 0 && sel < int(st.values.size()) && sel != st.current) {
                    st.current = sel;
                    page->changed(c, i);
                }
            }
            const uint8_t preempt = c->preempt;
            *c = saved;
            c->preempt = preempt;
            return;
        }
}

// runs the game's function that builds the page, then gives the port's rows (added in ListBox::EndUpdate) their values
void build_page(Cpu* c, Page& page, void (*orig)(Cpu*)) {
    for (Page* p : {&g_settingsPage, &g_cheatsPage})
        for (auto& g : p->cyclers) g.store(0);
    t_building = &page;
    t_added = false;
    orig(c);
    t_building = nullptr;
    if (!t_added) return;
    const bool de = german();
    const uint32_t tmp = mem_default_alloc(32, 8);  // one MenuCyclerData at a time (TString + value), 16 bytes
    if (!tmp) return;
    std::vector<Setting>& rows = page.rows();
    for (size_t i = 0; i < rows.size(); i++) {
        Setting& st = rows[i];
        const uint32_t item = guest_call(c, kGetListItemWithData, {page.box, page.tags[i]});
        if (!item) continue;
        const uint32_t cycler = vcall(c, item, 0x28C, {});  // (as the game: the row's cycler)
        if (!cycler) continue;
        vcall(c, cycler, 0x28C, {wide(de ? st.de : st.en)});  // its header
        guest_call(c, kCyclerEmpty, {cycler + kValues, 0});
        for (size_t v = 0; v < st.values.size(); v++) {
            guest_call(c, kTStringCtor, {tmp, wide(de ? st.values[v].first : st.values[v].second)});
            st32(tmp + 0xC, uint32_t(v));
            guest_call(c, kCyclerAdd, {cycler + kValues, tmp});
            guest_call(c, kTStringDtor, {tmp, 2});
        }
        vcall(c, cycler, 0x294, {uint32_t(st.current)});  // the selection (the game's call)
        page.cyclers[i].store(cycler);
    }
    LOG("[settings] %zu rows added to the pause menu's %s page", rows.size(), &page == &g_cheatsPage ? "Extras" : "Video and UI");
}

}  // namespace

// UI::ScenePause::SetupScreenVideoAndUI(int): the game's rows, then the port's
extern "C" void hook_028C8A9C(Cpu* c) { build_page(c, g_settingsPage, f_028C8A9C_orig); }

// UI::ScenePause::SetupScreenExtras(int): with SCBL_CHEATS=1 the cheats after the game's rows
extern "C" void hook_028C95EC(Cpu* c) {
    if (!cheats::menu_enabled()) return f_028C95EC_orig(c);
    for (int i = 0; i < cheats::kCount; i++) cheat_rows()[size_t(i)].current = i == cheats::kMoney ? 0 : cheats::level(i);
    build_page(c, g_cheatsPage, f_028C95EC_orig);
}

// UI::ListBox::EndUpdate(): while one of the two pages is built, the port's rows go in first; and the settings page's CHEATS
extern "C" void hook_02761FB4(Cpu* c) {
    if (Page* page = t_building; page && !t_added) {
        const uint32_t box = c->r[3];
        page->box = box;
        const bool de = german();
        std::vector<Setting>& rows = page->rows();
        for (size_t i = 0; i < rows.size(); i++) {
            if (page->tags[i]) continue;
            page->tags[i] = mem_default_alloc(16, 16);
            if (!page->tags[i]) return f_02761FB4_orig(c);
            st32(page->tags[i], kNoOption);
        }
        if (page == &g_cheatsPage && guest_call(c, kGetGameMode) != kHub) guest_call(c, kClearItems, {box});
        for (size_t i = 0; i < rows.size(); i++)
            guest_call(c, kAddItem, {box, wide(de ? rows[i].de : rows[i].en), page->tags[i], kCyclerStyle});
        t_added = true;
        c->r[3] = box;
    } else if (c->lr == kSettingsEndUpdate && cheats::menu_enabled()) {
        const uint32_t box = c->r[3], lr = c->lr;
        const uint32_t mode = guest_call(c, kGetGameMode);
        static uint32_t option = 0;
        if (!option && (option = mem_default_alloc(16, 16))) st32(option, kExtrasOption);
        if (option && (mode < 6 || mode > 10)) guest_call(c, kAddItem, {box, wide("CHEATS"), option, kButtonStyle});  // (not in Spies vs. Mercs)
        c->r[3] = box;
        c->lr = lr;
    }
    f_02761FB4_orig(c);
}

extern "C" void hook_02789464(Cpu* c) {
    const uint32_t cycler = c->r[3];
    f_02789464_orig(c);
    after_change(c, cycler);
}

extern "C" void hook_027893C8(Cpu* c) {
    const uint32_t cycler = c->r[3];
    f_027893C8_orig(c);
    after_change(c, cycler);
}
