// A renderer that draws nothing: GX2 runs as with a real one (registers, command list, swaps), the frames go nowhere.
// For booting the game before the Vulkan and deko3d renderers take over; also the CI's headless runs.
#include <atomic>
#include <string>

#include "gfx/renderer.h"
#include "gfx/renderer_ext.h"
#include "runtime.h"

namespace {
std::atomic<uint64_t> g_frames{0};
void none() {}
void draw(const uint32_t*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {}
void clear_color(const uint32_t*, uint32_t, const float*) {}
void clear_ds(const uint32_t*, uint32_t, float, uint32_t, uint32_t) {}
void copy_surface(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {}
void copy_to_scan(uint32_t, uint32_t) {}
void swap() {
    uint64_t n = ++g_frames;
    if (n == 1 || n % 300 == 0) LOG("[null] frame %llu", (unsigned long long)n);  // the game swaps: it runs
}
void peek_z(const uint32_t*, uint32_t) {}
void set_aspect(float) {}
bool aspect_factors(uint32_t, uint32_t, float& kx, float& ky) { kx = ky = 1.0f; return false; }
uint64_t frames() { return g_frames.load(); }
void pool(void (*fn)()) { fn(); }
void tv_format(uint32_t, bool) {}
void invalidate(uint32_t, uint32_t, uint32_t) {}
void dump(const std::string&, int) {}
float scale() { return 1.0f; }
void set_scale(float) {}
int ao() { return 0; }
void set_ao(int) {}
bool off() { return false; }
void set_off(bool) {}
bool feature(int) { return false; }
std::string device() { return "none"; }

const render::Backend kNull = {
    render::Api::Platform, none, none, draw, clear_color, clear_ds, copy_surface, copy_to_scan, swap, peek_z, none,
    set_aspect, aspect_factors, frames, pool, tv_format, invalidate, none, none, none, none, frames, dump, none, none,
    scale, set_scale, ao, set_ao, off, set_off, off, set_off, off, set_off, feature, device,
};
}  // namespace

namespace render {
const Backend* g_backend = &kNull;
Api active() { return Api::Platform; }
const char* api_name(Api) { return "none"; }
namespace ext {
const PlatformBackend* registered() { return nullptr; }
}
}  // namespace render
