// SwitchWakerHD (this fork): audout, the console's sound output, behind audio_out.cpp's marked hook
// (audio_out_switch.h).
#include "audio_out_switch.h"

#include <switch.h>

#include <cstdlib>
#include <thread>

#include "../runtime.h"
#include "host.h"

namespace audio_switch {
namespace {
void (*g_pull)(int16_t*, uint32_t) = nullptr;

// audout plays 48 kHz stereo s16 natively: a thread keeps four page-aligned buffers queued
// (scbl-nx) SCBL_AUDOUT_FRAMES (64-1024, default 256): each buffer's size. Four queued buffers are this much latency
// on top of the ring's (WWHD_AUDIO_LATENCY_MS): with 1024 that was 85 ms, and every sound came ~200 ms after
// what it belongs to (Sam's landing, doors), 2026-12-01
const uint32_t kBufferFrames = [] {
    const char* e = getenv("SCBL_AUDOUT_FRAMES");
    const int n = e && atoi(e) > 0 ? atoi(e) : 256;
    return uint32_t(n < 64 ? 64 : n > 1024 ? 1024 : n) & ~15u;
}();
void audout_thread() {
    host::raise_thread_priority();
    AudioOutBuffer bufs[4]{};
    for (auto& b : bufs) {
        const size_t size = (kBufferFrames * 4 + 0xFFF) & ~size_t(0xFFF);  // (audout: address and size page-aligned)
        b.buffer = aligned_alloc(0x1000, size);
        b.buffer_size = size;
        b.data_size = kBufferFrames * 4;
        g_pull((int16_t*)b.buffer, kBufferFrames);
        armDCacheFlush(b.buffer, b.buffer_size);
        audoutAppendAudioOutBuffer(&b);
    }
    for (;;) {
        AudioOutBuffer* released = nullptr;
        u32 count = 0;
        if (R_FAILED(audoutWaitPlayFinish(&released, &count, UINT64_MAX)) || !released) continue;
        g_pull((int16_t*)released->buffer, kBufferFrames);
        armDCacheFlush(released->buffer, released->buffer_size);
        audoutAppendAudioOutBuffer(released);
    }
}
}  // namespace

bool start(void (*pull)(int16_t* out, uint32_t frames)) {
    if (R_FAILED(audoutInitialize()) || R_FAILED(audoutStartAudioOut())) {
        LOG("[audio] audout unavailable");
        return false;
    }
    g_pull = pull;
    std::thread(audout_thread).detach();
    LOG("[audio] audout started (%u Hz, %u channels; 4 buffers of %u frames: %.1f ms, SCBL_AUDOUT_FRAMES)",
        audoutGetSampleRate(), audoutGetChannelCount(), kBufferFrames, 4 * kBufferFrames / 48.0);
    return true;
}
}  // namespace audio_switch
