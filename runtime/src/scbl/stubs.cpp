// Placeholders for SwitchWakerHD parts this port does not have (Wind Waker's 60 fps interpolation, its story and
// mod systems, language packs, the overlay) or does not have yet (audio output, text entry). The runtime's core
// still asks them; each answers as "off". They go once the core no longer calls them.
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

#include "runtime.h"
#include "audio_out.h"
#include "console_language.h"
#include "crash_context.h"
#include "crashrec.h"
#include "fan_translation.h"
#include "game_languages.h"
#include "input.h"
#include "mods/fast_forward.h"
#include "mods/story_native_event_game_thread.h"
#include "mods/story_native_stage_owner.h"
#include "overlay/hostui.h"
#include "overlay/text_entry.h"
#include "platform/perf_hint.h"
#include "platform/thread_sampler.h"
#include "render_prof.h"
#include "savestate.h"
#include "true60.h"

// Wind Waker's 60 fps passes: never on
namespace interp {
const char* phase_name() { return "interp off"; }
uint64_t logic_steps() { return 0; }
}  // namespace interp
namespace true60 {
uint32_t exec_proc() { return 0; }
bool half_pass() { return false; }
bool enabled() { return false; }
float dt() { return 1.0f; }
}  // namespace true60
void true60_nan_probe(uint32_t) {}
void guest_capture_enter(uint32_t) {}

// story and mods: none
namespace mods {
bool fast_forward() { return false; }
}
namespace story_native_event_game_thread {
bool verify(const Cpu*, Ticket) noexcept { return true; }
}
namespace story_native_stage_owner {
bool current_thread_holds_lifetime_pin() noexcept { return false; }
}

// savestates: none
namespace ss {
uint32_t snap_ld32(uint32_t ea) { return ld32(ea); }
}

// diagnostics and the host's platform extras
#ifndef WWHD_SDL_HOST  // (the SDL host has them)
namespace hostui {
bool get(const char*, std::string&) { return false; }
}
#endif
namespace perf_hint {
void add_current_thread() {}
}
#ifndef __SWITCH__  // (the Switch builds the sampler)
namespace thread_sampler {
void add_current_thread(const char*) {}
}
#endif
namespace crash_context {
void redact(int fd, std::string_view text, Output out) { out(fd, text.data(), text.size()); }
void note(int, Output) {}
}  // namespace crash_context
namespace crashrec {
void crash_note(int, void (*)(int, const char*, size_t)) {}
}

// languages: the console's language is English until the settings choose one; Blacklist reads its own
// language files, no language packs
int system_language() { return 1; }
int default_console_language() { return 1; }
namespace game_lang {
const char* name(int language) {
    static const char* names[] = {"Japanese", "English", "French", "German", "Italian", "Spanish",
                                  "Chinese", "Korean", "Dutch", "Portuguese", "Russian", "Taiwanese"};
    return language >= 0 && language < kLanguages ? names[language] : "?";
}
const char* region_name(int region) { return region == kJapan ? "Japan" : region == kUsa ? "USA" : region == kEurope ? "Europe" : ""; }
int region_from_code(const std::string&) { return kEurope; }
const std::string& region() { static const std::string eu = "eu"; return eu; }
std::string sources_dir() { return ""; }
Start choose(int language, int region) { Start s; s.language = language; s.region = region; return s; }
void begin(const Start&) {}
}  // namespace game_lang
namespace fan_translation {
bool present() { return false; }
int game_language(int wanted) { return wanted; }
int default_language(int fallback) { return fallback; }
}  // namespace fan_translation

// text entry (the software keyboard): cancelled until the overlay has one
namespace text_entry {
bool start(const Request&, Done) { return false; }
void dismiss() {}
}  // namespace text_entry
#if !defined(WWHD_SDL_HOST) && !defined(__SWITCH__)  // (the hosts' input has it)
namespace input {
void prompt_text(const std::u16string&, int, std::function<void(bool, std::u16string)> done) { done(false, u""); }
}
#endif

#if !defined(WWHD_SDL_HOST) && !defined(__SWITCH__)  // (the SDL and Switch builds have audio_out.cpp)
// audio output: silent until the platform layer has a device (SDL, libnx audren)
namespace audio {
void init() {}
int channels() { return 2; }
int target_frames() { return 1024; }
int buffered_frames() { return 0; }
void push(const int16_t*, int) {}
void flush() {}
void stats(uint64_t& underrun, uint64_t& dropped) { underrun = dropped = 0; }
bool gamepad_sounds() { return false; }
float gamepad_sounds_volume() { return 0.0f; }
}  // namespace audio
#endif


// ---- for gx2: Wind Waker's frame pacing (interpolation off: one vsync granule is a quarter of a vsync)
#include "aspect.h"
#include "cloud_proto.h"
#include "gfx/depth_peek.h"
#include "gfx/display_modes.h"
#include "interp.h"
#include "lockstep.h"
#include "mods/mod_actor_shadow_proof.h"
namespace interp {
uint32_t vsync_granule_ticks() { return 4; }
bool paced_step_schedule() { return false; }
uint32_t effective_swap_interval(uint32_t game) { return game; }
uint64_t step_ticks(uint32_t game) { return uint64_t(game) * 4; }
int64_t frame_interval_ns() { return 0; }
}  // namespace interp
namespace mods {
bool fast_forward_active() { return false; }
}
namespace ss {
uint64_t last_load_frame() { return 0; }
uint64_t last_load_step() { return 0; }
uint32_t last_load_counter() { return 0; }
uint64_t seeded_arrival_frame() { return 0; }
uint64_t seeded_arrival_step() { return 0; }
uint32_t seeded_arrival_counter() { return 0; }
}  // namespace ss
namespace lockstep {
bool armed() { return false; }
bool game_swap(uint64_t, uint32_t*) { return false; }
void render_tag(const uint32_t*, uint32_t) {}
}  // namespace lockstep
namespace dtrace {
void on_swap(uint64_t, uint64_t) {}
}
namespace mod_actor_shadow_proof {
void draw_submitted(uint32_t) {}
}
// Wind Waker's 16:9 HUD handling and its cloud renderer
namespace aspect {
float on_swap() { return 16.0f / 9.0f; }  // Blacklist draws 16:9 itself
bool tagged_projection() { return false; }
void layout_root_target(uint32_t, bool) {}
void set_content_clip(bool) {}
}  // namespace aspect
namespace cloud_proto {
uint32_t g_active_seq = 0;
bool g_drawn = false;
void (*g_on_end)() = nullptr;
}  // namespace cloud_proto
namespace gfx {
void display_read_gamepad_ui() {}
namespace depth_peek {
bool wanted() { return false; }
void wait_answered() {}
void set_render_wake(void (*)()) {}
}  // namespace depth_peek
}  // namespace gfx
