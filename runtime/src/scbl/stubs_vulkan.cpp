// Placeholders for the Vulkan renderer's ties to SwitchWakerHD parts this port leaves out (Wind Waker's overlay, mods,
// frame interpolation, its depth peek and clouds). Generated from the linker's list; each answers as "off".
#include <string>
#include <type_traits>
#include <vector>
#include <filesystem>
#include <functional>
#include "aspect.h"
#include "audio_out.h"
#include "cloud_proto.h"
#include "dsweep.h"
#include "file_select_quit.h"
#include "gfx/depth_peek.h"
#include "gfx/display_modes.h"
#include "interp.h"
#include "mods/cemu_pack.h"
#include "mods/climb.h"
#include "mods/fast_forward.h"
#include "mods/mods.h"
#include "mods/save_folder.h"
#include "mods/save_folder_writes.h"
#include "mods/story_lyt_states.h"
#include "mods/story_native_restore_resume.h"
#include "overlay/guest_hud.h"
#include "overlay/overlay.h"
#include "overlay/text_entry.h"
#include "perf_metrics.h"
#include "platform/perf_hint.h"
#include "rumble.h"
#include "savestate.h"
#include "true60.h"
namespace aspect { bool content_clip() { return {}; } }
namespace aspect { void set_window_aspect(float a) {  } }
namespace cloud_proto { int mode() { return {}; } }
namespace cloud_proto { const Snapshot* snapshot(uint32_t) { return nullptr; } }
namespace cloud_proto { int tier() { return {}; } }
namespace dsweep { bool exit_requested() { return {}; } }
namespace dsweep { uint32_t pad_buttons(uint64_t frame) { return {}; } }
namespace dsweep { int tag() { return {}; } }
namespace file_select_quit { void filter(input::PadState &pad) {  } }
namespace gfx { namespace depth_peek { void answered() {  } }}
namespace gfx { namespace depth_peek { void force_mode_for_test(int m) {  } }}
namespace gfx { namespace depth_peek { int mode() { return {}; } }}
namespace gfx { namespace depth_peek { uint64_t next_ticket() { return {}; } }}
namespace gfx { namespace depth_peek { void publish(uint64_t, const std::vector<uint32_t>&, const std::vector<uint32_t>&) {} }}
namespace gfx { namespace depth_peek { bool synchronous() { return {}; } }}
namespace gfx { bool wheel_on_mod_claim(float nx, float ny, float* px, float* py, float* aspect) { return {}; } }
namespace interp { int fps() { return {}; } }
namespace interp { void load_paced_interpolation_at(int fps, bool on) {  } }
namespace interp { int mode() { return {}; } }
namespace interp { const char* mode_name() { return {}; } }
namespace interp { int output_fps() { return {}; } }
namespace interp { bool paced_interpolation_at(int fps) { return {}; } }
namespace interp { void set_display_hz(int hz) {  } }
namespace interp { void set_fps(int f) {  } }
namespace interp { void set_mode(int m) {  } }
namespace interp { void set_present_vsync(bool on) {  } }
namespace interp { void toggle_fps(int f) {  } }
namespace mods { namespace archive { void stage(const std::filesystem::path&, const std::filesystem::path&) {} }}
namespace mods { namespace cemu { bool has_shaders() { return {}; } }}
namespace mods { namespace cemu { bool legacy_pixel_uniforms(uint64_t base) { return {}; } }}
namespace mods { namespace cemu { void report_shader(uint64_t base,uint64_t aux,bool vertex,bool accepted,const std::string& reason) {  } }}
namespace mods { namespace cemu { std::string shader_source(uint64_t base,uint64_t aux,bool vertex) { return {}; } }}
namespace mods { namespace cemu { bool texture_extent(uint32_t width,uint32_t height,uint32_t format,uint32_t depth,uint32_t tile,uint32_t& out_width,uint32_t& out_height) { return {}; } }}
namespace mods { bool climb_enabled() { return {}; } }
namespace mods { ClimbHud climb_hud_drawn() { return {}; } }
namespace mods { void fast_forward_reset() {  } }
namespace mods { void filter_pad(input::PadState& s) {  } }
namespace mods { bool first_person_wheel() { return {}; } }
namespace mods { double game_time() { return {}; } }
namespace mods { float game_ui_hud_alpha() { return {}; } }
namespace mods { void lock_on_reset() {  } }
namespace mods { void mouse_add(float dx, float dy) {  } }
namespace mods { void mouse_button(int button, bool down) {  } }
namespace mods { bool mouse_camera() { return {}; } }
namespace mods { void mouse_wheel(float dy) {  } }
namespace mods { MoveHud move_hud_drawn() { return {}; } }
namespace mods { void quick_use_filter_pad(input::PadState& s) {  } }
namespace mods { void quick_use_reset() {  } }
namespace overlay { bool blocks_input() { return {}; } }
namespace overlay { bool captures() { return {}; } }
namespace overlay { void focus_lost() {  } }
namespace overlay { ImDrawData* frame(float, float, void (*)()) { return nullptr; } }
namespace overlay { namespace guesthud { void backend_destroyed() {  } }}
namespace overlay { namespace guesthud { void blend_callback(const ImDrawList*,const ImDrawCmd*) {  } }}
namespace overlay { namespace guesthud { ImDrawData* gamepad_frame(float width,float height) { return {}; } }}
namespace overlay { namespace guesthud { ImDrawData* gamepad_region(float target_width,float target_height,float x,float y,float width,float height,float opacity) { return {}; } }}
namespace overlay { namespace guesthud { bool image_texture(uint64_t id) { return {}; } }}
namespace overlay { namespace guesthud { void set_regions(float tv_x,float tv_y,float tv_width,float tv_height,bool tv_visible,
                 float x,float y,float width,float height,bool visible) {  } }}
namespace overlay { bool is_open() { return {}; } }
namespace overlay { bool key(int, bool, bool, int, KeyOrigin) { return false; } }
namespace overlay { bool mouse_button(int, bool, bool) { return false; } }
namespace overlay { bool mouse_move(float nx, float ny, bool touch) { return {}; } }
namespace overlay { bool mouse_wheel(float, float) { return false; } }
namespace overlay { void offer_controller_setup(const std::string& guid, const std::string& name) {  } }
namespace overlay { bool pointer_layer_active() { return {}; } }
namespace overlay { bool pointer_shortcut(int code, bool down) { return {}; } }
namespace overlay { void poll_controller_shortcuts(const float* values) {  } }
namespace overlay { void set_clipboard_text(const char* utf8) {  } }
namespace overlay { void set_density(float pixels_per_point) {  } }
namespace overlay { void set_stereo_pointer_visible(bool visible) {  } }
namespace overlay { bool shortcut_took_input() { return {}; } }
namespace overlay { bool text(const char*) { return false; } }
namespace overlay { bool wants_text() { return {}; } }
namespace perf_hint { void frame_done() {  } }
namespace perf_hint { void remove_current_thread() {  } }
namespace save_folder { void release_lock() {  } }
namespace ss { uint64_t last_arrival_frame() { return {}; } }
namespace ss { void notice(const std::string& text) {  } }
namespace ss { bool save_last_session(int timeout_ms) { return {}; } }
namespace text_entry { bool active() { return false; } }
namespace text_entry { void preedit(const char* utf8) {  } }
namespace text_entry { void text(const char*) {} }
namespace true60 { uint64_t link_steps() { return {}; } }
namespace true60 { bool state_loaded() { return {}; } }
namespace true60_test { void tick(double, bool) {} }
namespace overlay { void set_open(bool, OpenReason, KeyOrigin) {} }
namespace true60_test { void set_origin_step(uint64_t) {} }
// the build's identity (SwitchWakerHD generates it from git; here fixed until the port has releases)
namespace build {
const char* version() { return "0.0.1"; }
const char* commit() { return "dev"; }
}
#include "mods/fast_forward.h"
namespace mods { bool fast_forward_mute() { return false; } }
