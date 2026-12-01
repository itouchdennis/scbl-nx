// (scbl-nx) GX2 occlusion queries. The game thread begins and ends a query (GX2QueryBegin/End) and polls its result
// (GX2QueryGetOcclusionResult); the render thread counts the samples of the draws between begin and end (the Vulkan
// renderer wraps each such draw in a query of its own, as a Vulkan query cannot span render passes) and adds them
// up once their submissions have completed. Blacklist hides its light coronas and lens flares with them: answering
// "visible" lit every corona, also behind walls.
#pragma once
#include <cstddef>
#include <cstdint>

namespace occlusion {

// a query as the render thread sees it: the guest's GX2QueryData address and which begin it belongs to
struct Token {
    uint32_t data = 0, generation = 0;
    explicit operator bool() const { return data != 0; }
};

// the renderer counts samples (set by a backend that does; otherwise every query answers "visible" as before)
void set_supported(bool on);
bool supported();

// game thread
uint32_t guest_begin(uint32_t data);                 // returns the generation to send with the op
bool guest_result(uint32_t data, uint64_t& samples, bool* first_miss = nullptr);  // false: not ready yet

// a renderer that counts whole queries (deko3d: the GPU's samples-passed counter at begin and end) instead of
// draw by draw (Vulkan: active() around each draw); called on the render thread at OP_QUERY
struct Backend {
    void (*begin)(const Token& t) = nullptr;
    void (*end)(const Token& t) = nullptr;
    void (*describe)(uint32_t data, char* out, size_t size) = nullptr;  // (scbl-nx, diagnosis) its state there
};
void set_backend(const Backend& b);

// render thread (OP_QUERY)
void render_op(uint32_t begin, uint32_t data, uint32_t generation);
Token active();                                       // the query open now, if any
void add_pending(const Token& t);                     // a draw of t was wrapped in a query
void add_result(const Token& t, uint64_t samples);    // ... and its submission completed (any thread)

}  // namespace occlusion
