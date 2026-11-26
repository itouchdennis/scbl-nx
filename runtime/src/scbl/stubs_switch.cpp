// scbl-nx: answers for the parts of SwitchWakerHD's Switch host this port does not build: Wind Waker's settings
// menu and overlay, Prepare graphics and background shaders, the debug server, the performance test, SaltyNX,
// lockstep runs, mods, motion and rumble. Each answers as "off" (filled from the linker's list).
#include <cstddef>
#include <cstdint>
#include <vector>

#include "runtime.h"
#include "input.h"
#include "imgui.h"
#include "lockstep.h"
#include "mods/guest_builtin.h"
#include "platform/background_shaders_switch.h"
#include "platform/debug_server.h"

namespace background_shaders {
CardState card() { return {}; }
bool paused() { return false; }
bool running() { return false; }
}  // namespace background_shaders
namespace prepare_graphics { bool running() { return false; } }
namespace bench {
void present(uint64_t, bool, double, uint64_t, float, uint64_t) {}
}
namespace debugsrv {
Injected injected() { return {}; }
void log_tap(const char*, size_t) {}
bool running() { return false; }
}  // namespace debugsrv
namespace debug_switch { bool quit_requested() { return false; } }
namespace gfx::depth_peek {
uint64_t next_ticket() { return 0; }
void publish(uint64_t, const std::vector<uint32_t>&, const std::vector<uint32_t>&) {}
}  // namespace gfx::depth_peek
namespace guestbuiltin { Region memory() { return {}; } }
namespace hostui { void run_posted() {} }
namespace lockstep {
bool dump_wanted() { return false; }
uint64_t hash_bytes(const void*, size_t, uint64_t seed) { return seed; }
void record(const Record&) {}
bool take_tag(Record&) { return false; }
}  // namespace lockstep
namespace mods {
bool fast_forward_mute() { return false; }
void filter_pad(input::PadState&) {}
}  // namespace mods
namespace motion {
void controller_sample(uint64_t, uint64_t, const float*, const float*) {}
void set_gyro_controllers(int) {}
bool wants_controller_sensors() { return false; }
}  // namespace motion
namespace overlay {
bool blocks_input() { return false; }
ImDrawData* frame(float, float, void (*)()) { return nullptr; }
bool is_open() { return false; }
}  // namespace overlay
namespace rumble {
float host_level(uint64_t) { return 0.0f; }
bool log_enabled() { return false; }
}  // namespace rumble
namespace saltynx { void frame(uint32_t, uint32_t, uint32_t, uint32_t) {} }
// the console has one screen: the game's picture (the TV's, in Pro Controller mode)
namespace screen_mode { bool single_screen() { return true; } }
namespace switch_settings {
bool capture_combo() { return false; }
void tick() {}
}  // namespace switch_settings
namespace thread_heap { bool attach(size_t) { return false; } }
namespace thread_sampler {
void mark_frame(uint64_t, uint64_t, uint64_t) {}
void set_guest_stack(const uint32_t*) {}
void start_flagged() {}
}  // namespace thread_sampler
