// scbl-nx: the boot of Splinter Cell Blacklist's recompiled code. For now headless: the guest's main thread runs
// on this thread and every call into a system function the runtime does not have yet is logged (imports.c's weak
// defaults), so a run shows how far the game gets.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "recomp_table.h"
#include "runtime.h"
#include <thread>
#ifdef __SWITCH__
#include <switch.h>
#include <sys/stat.h>
#include <unistd.h>
namespace render { void register_deko3d(); }  // gfx/deko/backend.cpp
void scbl_install_crash_handler();  // scbl/crash_switch.cpp
#endif
#if defined(WWHD_HAS_VULKAN) || defined(WWHD_HAS_DEKO3D)
#define SCBL_HAS_RENDERER 1
#include "gfx/renderer.h"
#include "input.h"
#include "scbl/pad.h"
#endif

void mem_setup_heaps(uint32_t data_end);
void mem_init_data_imports(uint32_t alloc_slot, uint32_t alloc_ex_slot, uint32_t free_slot);
extern "C" const char g_guest_build_name[];
extern "C" const char g_guest_build_title_id[];

namespace {

constexpr const char* kRpx = "Blacklist.rpx";

void init_data_imports() {
    uint32_t alloc = 0, alloc_ex = 0, free_ = 0;
    for (unsigned i = 0; i < g_recomp_import_count; i++) {
        const RecompImport& im = g_recomp_imports[i];
        if (im.is_func) continue;
        std::string n = im.name;
        if (n == "MEMAllocFromDefaultHeap") alloc = im.addr;
        else if (n == "MEMAllocFromDefaultHeapEx") alloc_ex = im.addr;
        else if (n == "MEMFreeToDefaultHeap") free_ = im.addr;
        else if (n == "__gh_FOPEN_MAX") st32(im.addr, 20);
        else if (n == "environ") st32(im.addr, im.addr + 0x10);  // an empty environment list
    }
    mem_init_data_imports(alloc, alloc_ex, free_);
}

}  // namespace

#ifdef __SWITCH__
// env.txt: KEY=VALUE lines into the environment (the renderer's and the runtime's switches, for diagnosis), before
// any static initialiser reads them (priority 101: libnx has mounted the SD card; the lines are logged in main)
// (a function static: a global would be constructed after this constructor and lose the lines)
static std::string& env_lines() {
    static std::string s;
    return s;
}
__attribute__((constructor(101))) static void read_env_txt() {
    FILE* f = fopen("sdmc:/switch/scbl/env.txt", "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char* e = strchr(line, '=');
        if (!e || line[0] == '#') continue;
        *e = 0;
        char* v = e + 1;
        v[strcspn(v, "\r\n")] = 0;
        setenv(line, v, 1);
        env_lines() += std::string("[env] ") + line + "=" + v + "\n";
    }
    fclose(f);
}
// everything lives in sdmc:/switch/scbl: game/ (your extracted game), save/, logs/
static void switch_start() {
    mkdir("sdmc:/switch/scbl", 0777);
    chdir("sdmc:/switch/scbl");
    mkdir("logs", 0777);
    const time_t now = time(nullptr);
    struct tm t{};
    localtime_r(&now, &t);
    char name[64];
    snprintf(name, sizeof name, "logs/scbl-%04d%02d%02d-%02d%02d%02d.log", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
             t.tm_hour, t.tm_min, t.tm_sec);
    // (fully buffered: core_switch.cpp's writer thread flushes it four times a second, the crash handler at once)
    if (freopen(name, "w", stderr)) setvbuf(stderr, nullptr, _IOFBF, 64 * 1024);
    scbl_install_crash_handler();
    if (!env_lines().empty()) fputs(env_lines().c_str(), stderr);
    render::register_deko3d();
}
#endif

int main(int argc, char** argv) {
#ifdef __SWITCH__
    switch_start();
#endif
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--game") && i + 1 < argc) config::game_dir = argv[++i];
        else if (!strcmp(argv[i], "--save") && i + 1 < argc) config::save_dir = argv[++i];
        else if (!strcmp(argv[i], "--trace")) g_trace_hle = true;
        else if (!strcmp(argv[i], "--missing")) {
            // the imported functions the runtime does not implement yet, one "lib name" a line
            unsigned n = 0;
            for (unsigned k = 0; k < g_recomp_import_count; k++) {
                const RecompImport& im = g_recomp_imports[k];
                if (im.is_func && !hle_find(im.lib, im.name)) printf("%s %s\n", im.lib, im.name), n++;
            }
            fprintf(stderr, "%u of %u imported functions missing\n", n, g_recomp_import_count);
            return 0;
        }
        else {
            fprintf(stderr, "usage: %s --game <extracted game: code/ content/ meta/> [--save <dir>] [--trace] [--missing]\n", argv[0]);
            return 2;
        }
    }
    if (config::game_dir.empty()) config::game_dir = "game";
    if (config::save_dir.empty()) config::save_dir = "save";

    mem::init();
    LoadedModule m{};
    std::string rpx = config::game_dir + "/code/" + kRpx;
    if (!load_rpx(rpx, m)) fatal("cannot load %s", rpx.c_str());
    if (m.entry != g_recomp_entry_point) fatal("%s does not match the recompiled code", rpx.c_str());
    LOG("[boot] loaded %s (%s build, title %s): entry %08X sda %08X sda2 %08X data end %08X", rpx.c_str(),
        g_guest_build_name, g_guest_build_title_id, m.entry, m.sda_base, m.sda2_base, m.data_end);
    dispatch::init();
    // the Green Hills C library's syscall stub (.syscall, outside .text): "nop; blr" on the console, so every
    // __ghs_syscall returns at once and takes its error path
    dispatch::set(0x02000000, [](Cpu*) {});
    init_data_imports();
    mem_setup_heaps(m.data_end);
    threads::init(m);

    uint32_t argv_arr = mem::runtime_alloc(16);
    uint32_t arg0 = mem::runtime_alloc(16);
    mem::write_cstr(arg0, kRpx, 16);
    st32(argv_arr, arg0);
#ifdef SCBL_HAS_RENDERER
    // the window belongs to this thread (SDL); the game's main thread runs on its own
    // the host's controllers and keyboard (SDL, input_map) are the game's controller
    pad::set_source([] {
        input::PadState p = input::read();
        return pad::State{p.buttons, p.lx, p.ly, p.rx, p.ry};
    });
    input::set_pro_controller(pad::pro_controller());  // the host's GamePad window stays hidden then
    render::choose(argc, argv);
    render::init();
    static LoadedModule mod = m;
    static uint32_t args = argv_arr;
    std::thread([] {
        threads::run_main(mod, 1, args);
        LOG("[boot] game main thread returned");
        log_flush();
        std::exit(0);
    }).detach();
    render::run_main_loop();
#else
    threads::run_main(m, 1, argv_arr);
    LOG("[boot] game main thread returned");
#endif
    log_flush();
    return 0;
}
