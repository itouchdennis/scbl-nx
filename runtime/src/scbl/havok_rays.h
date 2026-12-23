// (scbl-nx) Havok's MOPP ray walks as host code (docs/havok-mopp-native.md), used by havok_rays.cpp and by the
// comparison with the game's code (tools/scbl/check_havok_rays.py). Needs ppc.h only.
//
// Only the walk down the tree is here. A leaf (and any opcode the game's code stops on) goes to the callback, which
// starts the game's own function at that node: the shape lookup, the collision filter, the collector and the early-out
// fraction stay the game's code, called at the same moments in the same order.
//
// Rounding: the game computes in singles. a+b, a-b, a*b and a/b of singles rounded to double and then to single equal
// the single operation, so those are plain float operations; a*b+c is rounded once as a double and once as a single by
// the translation, so madd() does the same.
#pragma once
#include <cstdint>
#include <cstring>

#include "ppc.h"

namespace havok_rays {

// the tree is constant data: plain loads
inline uint32_t b8(uint32_t a) { return *ppc_ptr(a); }
inline uint32_t b16(uint32_t a) { return (b8(a) << 8) | b8(a + 1); }
inline uint32_t b24(uint32_t a) { return (b8(a) << 16) | b16(a + 1); }
inline uint32_t b32(uint32_t a) { return (b16(a) << 16) | b16(a + 2); }
inline float lf(uint32_t a) { return u32_as_f32(ld32(a)); }
inline void sf(uint32_t a, float f) { st32(a, f32_as_u32(f)); }
inline float madd(float a, float b, float c) { return float(double(a) * double(b) + double(c)); }
inline float msub(float a, float b, float c) { return float(double(a) * double(b) - double(c)); }

struct Vec {
    float v[4];
    float operator[](int i) const { return v[i]; }
    static Vec load(uint32_t a) { return {{lf(a), lf(a + 4), lf(a + 8), lf(a + 12)}}; }
    void store(uint32_t a) const { for (int i = 0; i < 4; i++) sf(a + 4 * i, v[i]); }
};
// from + (to - from) * t
inline Vec lerp(const Vec& from, const Vec& to, float t) {
    Vec r;
    for (int i = 0; i < 4; i++) r.v[i] = madd(to.v[i] - from.v[i], t, from.v[i]);
    return r;
}

// the query-float struct, changed on the way down (rescales, key offsets). Box: hkpMoppAabbCastVirtualMachine's, with
// the cast box's half extents and their sum; the leaf's property (its last word) is not kept, nothing reads it
template <bool Box>
struct Scale {
    static constexpr uint32_t kShift = Box ? 0x24 : 0x10, kSize = Box ? 0x40 : 0x20;
    Vec offset;                    // +0x00
    Vec extent;                    // Box: +0x10
    float extentSum;               // Box: +0x20
    uint32_t shift;                // +0x10 / +0x24
    float scale;                   // +0x14 / +0x28
    uint32_t key;                  // +0x18 / +0x2C: the key offset
    static Scale load(uint32_t a) {
        Scale s;
        s.offset = Vec::load(a);
        if (Box) {
            s.extent = Vec::load(a + 0x10);
            s.extentSum = lf(a + 0x20);
        }
        s.shift = ld32(a + kShift);
        s.scale = lf(a + kShift + 4);
        s.key = ld32(a + kShift + 8);
        return s;
    }
    void store(uint32_t a) const {
        offset.store(a);
        if (Box) {
            extent.store(a + 0x10);
            sf(a + 0x20, extentSum);
        }
        st32(a + kShift, shift);
        sf(a + kShift + 4, scale);
        st32(a + kShift + 8, key);
        st32(a + kShift + 12, 0);
    }
};

// Box false: hkpMoppLongRayVirtualMachine::queryRayOnTree (041B4548). The query (guest struct at q): +0x10 the code
//   info (+0x10 its offset, +0x20 the code), +0x14 its scale, +0x20 / +0x30 the ray, +0x54 the early-out fraction.
// Box true: hkpMoppAabbCastVirtualMachine::queryRayOnTree (041B21C8): the same walk with every plane moved out by the
//   box; +0x1C the early-out fraction, +0x20 the one last applied, +0x2C the ray's place.
template <bool Box, class Leaf>
struct Walk {
    using S = Scale<Box>;
    uint32_t q;
    Leaf& leaf;  // leaf(node, chunk, const S&): the game's function at that node

    // after a child: whether the early-out fraction asks for a shorter segment
    bool earlier(float& t) const {
        t = lf(q + (Box ? 0x1C : 0x54));
        if (!Box) return t < 1.0f;
        if (!(t < lf(q + 0x20))) return false;
        st32(q + 0x20, ld32(q + 0x1C));
        return true;
    }
    // the segment's end pulled in to that fraction, in the tree's present scale
    Vec shortened(const S& s, float t) const {
        const uint32_t info = ld32(q + 0x10), at = Box ? ld32(q + 0x2C) : q + 0x20;
        const Vec from = Vec::load(at), to = Vec::load(at + 0x10), origin = Vec::load(info + 0x10);
        Vec r = lerp(from, to, t);
        for (int i = 0; i < 4; i++) r.v[i] = (r.v[i] - origin.v[i]) * s.scale - s.offset.v[i];
        return r;
    }

    void walk(const S* s, Vec ray[2], uint32_t p, uint32_t chunk) {
        S own;
        const auto mine = [&]() -> S& {
            if (s != &own) {
                own = *s;
                s = &own;
            }
            return own;
        };
        for (;;) {
            const uint32_t op = b8(p), b1 = b8(p + 1), b2 = b8(p + 2), b3 = b8(p + 3);
            int axis = 999;
            float hi, lo;      // a point above hi is only in the upper child, below lo only in the lower
            float d0, d1;      // the segment's ends along the split's direction
            uint32_t lower = 0, upper = b3;  // the children, from the node's end
            const Vec &r0 = ray[0], &r1 = ray[1];
            switch (op) {
            case 0x01: case 0x02: case 0x03: case 0x04: {
                const float f = float(1 << op), o[4] = {float(b1), float(b2), float(b3), 0.0f};
                S n;
                for (int i = 0; i < 4; i++) {
                    const float fi = Box && i == 3 ? 0.0f : f;  // (the box cast clears the fourth component)
                    ray[0].v[i] = (ray[0].v[i] - o[i]) * fi;
                    ray[1].v[i] = (ray[1].v[i] - o[i]) * fi;
                    n.offset.v[i] = (s->offset.v[i] + o[i]) * fi;
                    if (Box) n.extent.v[i] = fi * s->extent.v[i];
                }
                if (Box) n.extentSum = s->extentSum * f;
                n.shift = s->shift + op;
                n.scale = s->scale * f;
                n.key = s->key;
                own = n;
                s = &own;
                p += 4;
                continue;
            }
            case 0x05: p += 2 + b1; continue;
            case 0x06: p += 3 + b16(p + 1); continue;
            case 0x07: p += 4 + b24(p + 1); continue;
            case 0x08: p += 5 + b32(p + 1); continue;
            case 0x09: mine().key += b1; p += 2; continue;
            case 0x0A: mine().key += b16(p + 1); p += 3; continue;
            case 0x0B: mine().key = b32(p + 1); p += 5; continue;
            case 0x0C: chunk = b16(p + 1) << 9; p = ld32(ld32(q + 0x10) + 0x20) + chunk; continue;
            case 0x70: chunk = b32(p + 1); p = ld32(ld32(q + 0x10) + 0x20) + chunk; continue;
            case 0x0D: p += 5; continue;
            // the leaf's properties: nothing in the walk or its leaves reads them
            case 0x60: case 0x61: case 0x62: case 0x63: p += 2; continue;
            case 0x64: case 0x65: case 0x66: case 0x67: p += 3; continue;
            case 0x68: case 0x69: case 0x6A: case 0x6B: p += 5; continue;

            case 0x10: case 0x11: case 0x12:
                axis = int(op - 0x10);
                hi = float(b1); lo = float(b2); d0 = r0[axis]; d1 = r1[axis];
                if (Box) { hi += s->extent[axis]; lo -= s->extent[axis]; }
                p += 4;
                break;
#define SPLIT_(expr0, expr1, factor, minus, ext) \
                d0 = expr0; d1 = expr1; hi = float(int(b1) * factor - minus); lo = float(int(b2) * factor - minus); \
                if (Box) { const Vec& e = s->extent; const float x = ext; hi += x; lo -= x; (void)e; } \
                p += 4; break
            case 0x13: SPLIT_(r0[1] + r0[2], r1[1] + r1[2], 2, 0, (e[1] + e[2]) * 2.0f);
            case 0x14: SPLIT_(r0[1] - r0[2], r1[1] - r1[2], 2, 255, (e[1] + e[2]) * 2.0f);
            case 0x15: SPLIT_(r0[0] + r0[2], r1[0] + r1[2], 2, 0, (e[0] + e[2]) * 2.0f);
            case 0x16: SPLIT_(r0[0] - r0[2], r1[0] - r1[2], 2, 255, (e[0] + e[2]) * 2.0f);
            case 0x17: SPLIT_(r0[0] + r0[1], r1[0] + r1[1], 2, 0, (e[0] + e[1]) * 2.0f);
            case 0x18: SPLIT_(r0[0] - r0[1], r1[0] - r1[1], 2, 255, (e[0] + e[1]) * 2.0f);
            case 0x19: SPLIT_((r0[0] + r0[1]) + r0[2], (r1[0] + r1[1]) + r1[2], 3, 0, s->extentSum);
            case 0x1A: SPLIT_((r0[0] + r0[1]) - r0[2], (r1[0] + r1[1]) - r1[2], 3, 255, s->extentSum);
            case 0x1B: SPLIT_((r0[0] - r0[1]) + r0[2], (r1[0] - r1[1]) + r1[2], 3, 255, s->extentSum);
            case 0x1C: SPLIT_((r0[0] - r0[1]) - r0[2], (r1[0] - r1[1]) - r1[2], 3, 510, s->extentSum);
#undef SPLIT_
            case 0x20: case 0x21: case 0x22:
                axis = int(op - 0x20);
                lo = float(b1); hi = float(b1 + 1); d0 = r0[axis]; d1 = r1[axis];
                if (Box) { hi += s->extent[axis]; lo -= s->extent[axis]; }
                upper = b2;
                p += 3;
                break;
            case 0x23: case 0x24: case 0x25:
                axis = int(op - 0x23);
                hi = float(b1); lo = float(b2); d0 = r0[axis]; d1 = r1[axis];
                if (Box) { hi += s->extent[axis]; lo -= s->extent[axis]; }
                lower = b16(p + 3); upper = b16(p + 5);
                p += 7;
                break;

            case 0x26: case 0x27: case 0x28: case 0x29: case 0x2A: case 0x2B: {  // the segment cut to a slab
                if (op < 0x29) {
                    axis = int(op - 0x26);
                    lo = float(b1); hi = float(b2);
                    p += 3;
                } else {
                    axis = int(op - 0x29);
                    const float s0 = lf(q + 0x14), off = s->offset[axis];
                    lo = msub(float(b24(p + 1)) * s0, s->scale, off);
                    hi = msub(float(b24(p + 4)) * s0, s->scale, off);
                    p += 7;
                }
                if (Box) { hi += s->extent[axis]; lo -= s->extent[axis]; }
                d0 = r0[axis]; d1 = r1[axis];
                const bool up = d0 < d1;
                if (up ? d1 < lo || d0 > hi : d0 < lo || d1 > hi) return;
                const Vec from = r0, to = r1;
                const float h0 = d0 - hi, h1 = d1 - hi, l0 = d0 - lo, l1 = d1 - lo;
                if (h0 * h1 < 0.0f) ray[up ? 1 : 0] = lerp(from, to, h0 / (h0 - h1));
                if (l0 * l1 < 0.0f) ray[up ? 0 : 1] = lerp(from, to, l0 / (l0 - l1));
                continue;
            }
            case 0x00: return;
            default:  // a leaf (0x30-0x53), or an opcode the game's code stops on
                leaf(p, chunk, *s);
                return;
            }

            if (d1 < lo && d0 < lo) {
                p += lower;
                continue;
            }
            if (d0 > hi && d1 > hi) {
                p += upper;
                continue;
            }
            // both children, the one the segment starts in first
            const float h0 = d0 - hi, h1 = d1 - hi, l0 = d0 - lo, l1 = d1 - lo;
            Vec child[2] = {r0, r1};
            float t;
            if (h0 < h1) {
                if (h0 * h1 < 0.0f) child[1] = lerp(r0, r1, h0 / (h0 - h1));
                walk(s, child, p + lower, chunk);
                if (l0 * l1 < 0.0f) ray[0] = lerp(r0, r1, l0 / (l0 - l1));
                if (earlier(t)) {
                    ray[1] = shortened(*s, t);
                    if (axis < 3 && ray[1][axis] < lo) return;
                }
                p += upper;
            } else {
                if (l0 * l1 < 0.0f) child[1] = lerp(r0, r1, l0 / (l0 - l1));
                walk(s, child, p + upper, chunk);
                if (h0 * h1 < 0.0f) ray[0] = lerp(r0, r1, h0 / (h0 - h1));
                if (earlier(t)) {
                    ray[1] = shortened(*s, t);
                    if (axis < 3 && ray[1][axis] > hi) return;
                }
                p += lower;
            }
        }
    }

    // the whole query: the query-float struct and the ray (two points, left as the game's code leaves them) in guest memory
    void run(uint32_t scale, uint32_t ray, uint32_t node, uint32_t chunk) {
        const S s = S::load(scale);
        Vec r[2] = {Vec::load(ray), Vec::load(ray + 0x10)};
        walk(&s, r, node, chunk);
        r[0].store(ray);
        r[1].store(ray + 0x10);
    }
};

}  // namespace havok_rays
