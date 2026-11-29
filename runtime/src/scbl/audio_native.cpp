// (scbl-nx) Parts of the game's audio engine (Dare::AudioRenderer, emulated core 2) as host code.
//
// A fight's profile (2026-11-29): the audio renderer held about 20% of emulated core 2, the core that limits fights
// (particles, animation and the audio renderer share it), and its largest single function was the IMA ADPCM decoder
// below: the dialogue and music streams, so it grows with every line spoken. The translation stores each sample on
// the guest stack and loads it back through a quantized paired-single load (GQR5), one out-of-line call per sample;
// here the same arithmetic runs in host registers. SCBL_NATIVE_AUDIO=0: the game's code.
#include <atomic>
#include <cstdlib>
#include <vector>

#include "runtime.h"

extern "C" void f_04E6A540_orig(Cpu* c);

namespace {

// SCBL_NATIVE_AUDIO: 1 (default) host code, 0 the game's, check: both, the game's result kept and every difference
// logged (the first 20 calls that differ, and a count every 2000 calls)
int mode() {
    static const int v = [] {
        const char* e = getenv("SCBL_NATIVE_AUDIO");
        if (!e || !*e) return 1;
        if (*e == '0') return 0;
        if (*e == 'c') return 2;
        return 1;
    }();
    return v;
}
bool on() { return mode() != 0; }

// the decoder's tables in the game's data (read once: constant data of the RPX)
constexpr uint32_t kIndexTable = 0x10A2D3B4;  // int32[16]: index change per nibble
constexpr uint32_t kStepTable = 0x10A2D3F4;   // int32[89]: step per index

struct Tables {
    int32_t index[16];
    int32_t step[89];
};
const Tables& tables() {
    static const Tables t = [] {
        Tables r{};
        for (int i = 0; i < 16; i++) r.index[i] = int32_t(ld32(kIndexTable + 4 * i));
        for (int i = 0; i < 89; i++) r.step[i] = int32_t(ld32(kStepTable + 4 * i));
        return r;
    }();
    return t;
}

struct Channel {
    int32_t pred, index, step;
};

// one nibble, exactly as the game's code: the index moves first (clamped to 0..88), the difference uses the step
// from before that move, the predictor is clamped to 16 bits
inline int32_t decode(Channel& ch, uint32_t nibble, const Tables& t) {
    int32_t idx = ch.index + t.index[nibble];
    if (idx < 0) idx = 0;
    else if (idx > 88) idx = 88;
    ch.index = idx;
    const int32_t diff = int32_t(uint32_t(nibble & 7) * uint32_t(ch.step) * 2u + uint32_t(ch.step)) >> 3;
    int32_t p = (nibble & 8) ? ch.pred - diff : ch.pred + diff;
    if (p > 32767) p = 32767;
    else if (p < -32768) p = -32768;
    ch.pred = p;
    ch.step = t.step[idx];
    return p;
}

}  // namespace

// f_04E6A540(src bytes, float* dst, count, state): stereo IMA ADPCM, two channels interleaved by nibble (high nibble
// the first channel, low nibble the second), count samples written to dst as floats (GQR5's s16 dequantization).
// state: +0 s16 predictor and +2 u8 index of the first channel, +4 and +6 of the second
static void adpcm_native(Cpu* c);
static void adpcm_check(Cpu* c);
extern "C" void hook_04E6A540(Cpu* c) {
    if (mode() == 2) adpcm_check(c);
    else adpcm_native(c);
}

// both decoders on the same input: the game's output and state are kept, the host code's compared with them
static void adpcm_check(Cpu* c) {
    const uint32_t dst = c->r[4], count = c->r[5], state = c->r[6];
    if (int32_t(count) <= 0 || count > (1u << 20)) {
        f_04E6A540_orig(c);
        return;
    }
    std::vector<uint8_t> dstBefore(count * 4), stateBefore(8), dstGame(count * 4), stateGame(8);
    for (uint32_t i = 0; i < count * 4; i++) dstBefore[i] = uint8_t(ld8(dst + i));
    for (uint32_t i = 0; i < 8; i++) stateBefore[i] = uint8_t(ld8(state + i));
    const uint32_t r3 = c->r[3], r4 = c->r[4], r5 = c->r[5], r6 = c->r[6];  // (the game's code restores r1 and lr)
    f_04E6A540_orig(c);
    for (uint32_t i = 0; i < count * 4; i++) dstGame[i] = uint8_t(ld8(dst + i));
    for (uint32_t i = 0; i < 8; i++) stateGame[i] = uint8_t(ld8(state + i));
    // again from the same start with the host code
    for (uint32_t i = 0; i < count * 4; i++) st8(dst + i, dstBefore[i]);
    for (uint32_t i = 0; i < 8; i++) st8(state + i, stateBefore[i]);
    Cpu saved = *c;
    c->r[3] = r3, c->r[4] = r4, c->r[5] = r5, c->r[6] = r6;
    adpcm_native(c);
    uint32_t firstDiff = ~0u, diffs = 0;
    for (uint32_t i = 0; i < count * 4; i++)
        if (uint8_t(ld8(dst + i)) != dstGame[i]) {
            if (firstDiff == ~0u) firstDiff = i;
            diffs++;
        }
    bool stateDiff = false;
    for (uint32_t i = 0; i < 8; i++) stateDiff |= uint8_t(ld8(state + i)) != stateGame[i];
    // the game's result stays
    for (uint32_t i = 0; i < count * 4; i++) st8(dst + i, dstGame[i]);
    for (uint32_t i = 0; i < 8; i++) st8(state + i, stateGame[i]);
    *c = saved;
    static std::atomic<uint64_t> calls{0}, bad{0};
    const uint64_t n = calls.fetch_add(1) + 1;
    if (diffs || stateDiff) {
        const uint64_t b = bad.fetch_add(1) + 1;
        if (b <= 20)
            LOG("[audio] ADPCM check: call %llu differs: %u of %u output bytes (first at %u), state %s; count %u, "
                "state before %02X%02X %02X %02X%02X %02X",
                (unsigned long long)n, diffs, count * 4, firstDiff, stateDiff ? "differs" : "equal", count,
                stateBefore[0], stateBefore[1], stateBefore[2], stateBefore[4], stateBefore[5], stateBefore[6]);
    }
    if (n % 2000 == 0)
        LOG("[audio] ADPCM check: %llu calls, %llu differ", (unsigned long long)n, (unsigned long long)bad.load());
}

static void adpcm_native(Cpu* c) {
    const uint32_t gqr = c->gqr[5], type = (gqr >> 16) & 7, scale = (gqr >> 24) & 0x3F;
    if (!on() || type != 7) {  // (only the s16 load the decoder sets up is done here)
        f_04E6A540_orig(c);
        return;
    }
    uint32_t src = c->r[3], dst = c->r[4];
    const uint32_t count = c->r[5], state = c->r[6];
    if (count == 0) return;  // (nothing written, as the game's early return)
    if (int32_t(count) < 0) {  // (never from the engine; the game's code then only rewrites the state)
        f_04E6A540_orig(c);
        return;
    }
    const Tables& t = tables();
    Channel a{int32_t(int16_t(ld16(state + 0))), int32_t(ld8(state + 2)), 0};
    Channel b{int32_t(int16_t(ld16(state + 4))), int32_t(ld8(state + 6)), 0};
    a.step = t.step[a.index > 88 ? 88 : a.index];
    b.step = t.step[b.index > 88 ? 88 : b.index];
    // (the game's step loads index the table without a clamp; an index above 88 never comes from this decoder)
    if (a.index > 88 || b.index > 88) {
        f_04E6A540_orig(c);
        return;
    }
    // the game zeroes dst's whole cache lines first (DCZeroRange): every one of them is written below
    for (uint32_t n = count >> 1; n; n--) {
        const uint32_t byte = ld8(src++);
        stf32(dst, psq_dequant(uint32_t(uint16_t(decode(a, byte >> 4, t))), 7, scale));
        stf32(dst + 4, psq_dequant(uint32_t(uint16_t(decode(b, byte & 15, t))), 7, scale));
        dst += 8;
    }
    if (count & 1) stf32(dst, psq_dequant(uint32_t(uint16_t(decode(a, ld8(src) >> 4, t))), 7, scale));
    st8(state + 2, uint32_t(a.index));
    st16(state + 4, uint32_t(b.pred) & 0xFFFF);
    st16(state + 0, uint32_t(a.pred) & 0xFFFF);
    st8(state + 6, uint32_t(b.index));
}
