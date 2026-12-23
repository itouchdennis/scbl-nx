// (scbl-nx) Havok MOPP queries as host code (docs/havok-mopp-native.md).
//
// hkpMoppObbVirtualMachine::queryAabbOnTree (041BEDAC): the integer walk of a MOPP tree for an AABB, which appends the
// keys of the leaves it reaches to an hkArray<hkUint32>. Transliterated from the game's code opcode by opcode (the
// comments name the game's labels); the keys are gathered on the host and appended at the end, in the same order and
// with the same hkArrayUtil::_reserveMore calls the game's code makes, so the array ends up the same.
// SCBL_NATIVE_MOPP: 1 (default) host code, 0 the game's, check: both (the game's result kept, differences logged).
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "ab_test.h"
#include "runtime.h"

extern "C" void f_041BEDAC_orig(Cpu* c);

namespace {

int mode() {
    static const int v = [] {
        const char* e = getenv("SCBL_NATIVE_MOPP");
        if (!e || !*e) return 1;
        if (*e == '0') return 0;
        if (*e == 'c') return 2;
        return 1;
    }();
    return ab::g_native_rays.load(std::memory_order_relaxed) ? v : 0;
}

constexpr uint32_t kInitFlag = 0x1241B8DC;   // the once-only initialisation's flag (f_05014554 when zero)
constexpr uint32_t kAllocator = 0x123D491C;  // the hkMemoryAllocator _reserveMore gets
constexpr uint32_t kReserveMore = 0x03C3C848;  // hkArrayUtil::_reserveMore(allocator, array, elementSize)

inline int32_t sraw(int32_t x, uint32_t n) {
    n &= 0x3F;
    return n > 31 ? x >> 31 : x >> n;
}

// one walk: the query-int struct's fields read once
struct Walk {
    uint32_t qi;          // hkpMoppObbVirtualMachineQueryInt*
    int32_t qiMin[3];     // +0x10..: the query's bounds before any rescale
    int32_t qiMax[3];     // +0x20..
    uint32_t codeBase;    // (+0x30)->+0x20: the MOPP code's start, for the chunk jumps
    uint32_t keyMask;     // +0x34
    std::vector<uint32_t>& keys;
    explicit Walk(std::vector<uint32_t>& k) : keys(k) { keys.clear(); }
    bool aborted = false;  // an opcode the game's code traps on: the game's code runs instead
};

// the query (0x40 bytes) as 16 words: min 0-2, max 4-6, offsets 8-10, key offset 11, shift 12, property 0 at 13
using Query = uint32_t[16];

// the MOPP code is constant data: plain loads (ld8's are volatile, for memory other threads change)
inline uint32_t b(uint32_t a) { return PPC_MEM_BASE[a]; }
inline uint32_t b16(uint32_t a) { return (uint32_t(PPC_MEM_BASE[a]) << 8) | PPC_MEM_BASE[a + 1]; }

void walk(Walk& w, const uint32_t* q, uint32_t p, uint32_t chunk) {
    // the game's frame: its own copy of the query (r1+0x10.., copied before the first change) and the properties
    // (r1+0x44.., property 0 being the copy's word 13)
    uint32_t F[20];
    F[13] = 0;  // (the rest is written before it is read)
    const auto copy = [&] {
        if (q != F) {
            memcpy(F, q, 16 * sizeof(uint32_t));
            q = F;
        }
    };
    for (;;) {
        if (w.aborted) return;
        const uint32_t op = b(p), b1 = b(p + 1), b2 = b(p + 2), b3 = b(p + 3);
        const int32_t* qs = reinterpret_cast<const int32_t*>(q);
        if (op < 0x29) {
            switch (op) {
            case 0x00: return;
            case 0x01: case 0x02: case 0x03: case 0x04: {  // L_041BF4B0: rescale
                const uint32_t o8 = (b1 + q[8]) << op, o9 = (b2 + q[9]) << op, o10 = (b3 + q[10]) << op;
                const uint32_t s = q[12] + op, n = 16u - s;
                const uint32_t q13 = q[13], q11 = q[11];
                F[8] = o8; F[9] = o9; F[10] = o10;
                F[12] = s;
                F[4] = uint32_t(sraw(w.qiMax[0], n)) - o8;
                F[5] = uint32_t(sraw(w.qiMax[1], n)) - o9;
                F[6] = uint32_t(sraw(w.qiMax[2], n)) - o10;
                F[0] = uint32_t(sraw(w.qiMin[0], n)) - o8 + 1;
                F[1] = uint32_t(sraw(w.qiMin[1], n)) - o9 + 1;
                F[2] = uint32_t(sraw(w.qiMin[2], n)) - o10 + 1;
                F[13] = q13;
                F[11] = q11;
                q = F;
                p += 4;
                continue;
            }
            case 0x05: p += 2 + b1; continue;                                   // L_041BF400
            case 0x06: p += 3 + ((b1 << 8) + b2); continue;                      // L_041BF40C
            case 0x07: p += 4 + ((b1 << 16) + (b2 << 8) + b3); continue;         // L_041BF420
            case 0x08: p += 5 + ((b1 << 24) + (b2 << 16) + (b3 << 8) + b(p + 4)); continue;  // L_041BF43C
            case 0x09: copy(); F[11] += b1; p += 2; continue;                    // L_041BF578
            case 0x0A: copy(); F[11] += (b1 << 8) | b2; p += 3; continue;        // L_041BF5DC
            case 0x0B: {                                                        // L_041BF644
                const uint32_t v = (b1 << 24) + (b2 << 16) + (b3 << 8) + b(p + 4);
                copy();
                F[11] = v;
                p += 5;
                continue;
            }
            case 0x0C: chunk = ((b1 << 8) | b2) << 9; p = w.codeBase + chunk; continue;  // L_041BF464
            case 0x0D: p += 5; continue;                                        // L_041BF4A8
            case 0x10: case 0x11: case 0x12: {                                  // L_041BF274
                const int a = int(op - 0x10);
                const int32_t mn = qs[a], mx = qs[4 + a];
                p += 4;
                if (mn > int32_t(b2)) {  // L_041BF2B4
                    p += b3;
                    if (mx < int32_t(b1)) walk(w, q, p - b3, chunk);
                    continue;
                }
                if (mx < int32_t(b1)) continue;
                return;
            }
            case 0x13: case 0x14: case 0x15: case 0x16: case 0x17: case 0x18: case 0x19: case 0x1A: case 0x1B:
            case 0x1C: {  // L_041BEFBC..L_041BF1DC: splits along diagonals
                const int32_t q0 = qs[0], q1 = qs[1], q2 = qs[2], q4 = qs[4], q5 = qs[5], q6 = qs[6];
                const int32_t B1 = int32_t(b1), B2 = int32_t(b2);
                int32_t lhs, hi, r6, r10;
                switch (op) {
                case 0x13: lhs = q1 + q2; hi = 2 * B2; r6 = q5 + q6; r10 = 2 * B1; break;
                case 0x14: lhs = q1 - q6; hi = 2 * B2 - 255; r6 = q5 - q2; r10 = 2 * B1 - 255; break;
                case 0x15: lhs = q0 + q2; hi = 2 * B2; r6 = q4 + q6; r10 = 2 * B1; break;
                case 0x16: lhs = q0 - q6; hi = 2 * B2 - 255; r6 = q4 - q2; r10 = 2 * B1 - 255; break;
                case 0x17: lhs = q0 + q1; hi = 2 * B2; r6 = q4 + q5; r10 = 2 * B1; break;
                case 0x18: lhs = q0 - q5; hi = 2 * B2 - 255; r6 = q4 - q1; r10 = 2 * B1 - 255; break;
                case 0x19: lhs = q0 + q1 + q2; hi = 3 * B2; r6 = q4 + q5 + q6; r10 = 3 * B1; break;
                case 0x1A: lhs = q0 + q1 - q6; hi = 3 * B2 - 255; r6 = q4 + q5 - q2; r10 = 3 * B1 - 255; break;
                case 0x1B: lhs = q0 - q5 + q2; hi = 3 * B2 - 255; r6 = q4 - q1 + q6; r10 = 3 * B1 - 255; break;
                default: lhs = q0 - q5 - q6; hi = 3 * B2 - 510; r6 = q4 - q1 - q2; r10 = 3 * B1 - 510; break;
                }
                p += 4;
                if (lhs > hi) {  // L_041BF248
                    if (r6 < r10) walk(w, q, p, chunk);
                    p += b3;
                    continue;
                }
                if (r6 < r10) continue;  // L_041BF228
                return;
            }
            case 0x20: case 0x21: case 0x22: {  // L_041BF2D8
                const int a = int(op - 0x20);
                p += 3;
                if (!(qs[a] > int32_t(b1))) continue;
                p += b2;
                if (qs[4 + a] > int32_t(b1)) continue;
                walk(w, q, p - b2, chunk);
                continue;
            }
            case 0x23: case 0x24: case 0x25: {  // L_041BF31C
                const int a = int(op - 0x23);
                const uint32_t r7 = (b3 << 8) + b(p + 4), r0 = b16(p + 5);
                p += 7;
                if (qs[a] > int32_t(b2)) {  // L_041BF35C
                    p += r0;
                    if (!(qs[4 + a] < int32_t(b1))) continue;
                    walk(w, q, p - r0 + r7, chunk);
                    continue;
                }
                if (!(qs[4 + a] < int32_t(b1))) return;
                p += r7;
                continue;
            }
            case 0x26: case 0x27: case 0x28: {  // L_041BF384
                const int a = int(op - 0x26);
                if (qs[a] < int32_t(b1)) return;
                if (!(qs[4 + a] < int32_t(b2))) return;
                p += 3;
                continue;
            }
            default: w.aborted = true; return;  // 0x0E, 0x0F, 0x1D-0x1F: the game's code traps
            }
        }
        uint32_t value;
        if (op < 0x52) {
            if (op <= 0x2B) {  // L_041BF3B0: the query's original bounds against a 24-bit range
                const int a = int(op - 0x29);
                const int32_t lo = int32_t((b1 << 16) + (b2 << 8) + b3);
                const int32_t hi = int32_t(((b(p + 4) << 16) | (b(p + 5) << 8)) + b(p + 6));
                if (w.qiMin[a] < lo) return;
                if (w.qiMax[a] > hi) return;
                p += 7;
                continue;
            }
            if (op < 0x30) { w.aborted = true; return; }
            if (op < 0x50) value = op - 0x30;          // L_041BF790
            else if (op == 0x50) value = b1;           // L_041BF6BC
            else value = (b1 << 8) | b2;               // 0x51
        } else if (op < 0x64) {
            if (op == 0x52) value = (b1 << 16) + ((b2 << 8) | b3);                     // L_041BF6F8
            else if (op == 0x53) value = (b1 << 24) + (b2 << 16) + b(p + 4) + (b3 << 8);  // L_041BF73C
            else if (op < 0x60) { w.aborted = true; return; }
            else {  // 0x60-0x63: a property, 8 bits (then L_041BF808)
                F[13 + (op - 0x60)] = b1;
                p += 2;
                const uint32_t keep = F[13];
                copy();
                F[13] = keep;
                continue;
            }
        } else if (op <= 0x67) {  // L_041BF864: 16 bits
            F[13 + (op - 0x64)] = (b1 << 8) | b2;
            p += 3;
            const uint32_t keep = F[13];
            copy();
            F[13] = keep;
            continue;
        } else if (op <= 0x6B) {  // L_041BF888: 32 bits
            F[13 + (op - 0x68)] = (b1 << 24) + (b2 << 16) + (b3 << 8) + b(p + 4);
            p += 5;
            const uint32_t keep = F[13];
            copy();
            F[13] = keep;
            continue;
        } else if (op == 0x70) {  // L_041BF47C: a jump to another chunk
            chunk = (b1 << 24) + (b2 << 16) + (b3 << 8) + b(p + 4);
            p = w.codeBase + chunk;
            continue;
        } else {
            w.aborted = true;
            return;
        }
        // a leaf (L_041BF7C8 / L_041BF7DC): its key, then this walk ends
        const uint32_t hiBits = (uint32_t(sraw(int32_t(chunk), 9)) << 8) & w.keyMask;
        w.keys.push_back(hiBits | (value + q[11]));
        return;
    }
}

bool run_native(Cpu* c, Walk& w) {
    if (!ld8(kInitFlag)) return false;  // (the game's code initialises first)
    w.qi = c->r[3];
    for (int i = 0; i < 3; i++) {
        w.qiMin[i] = int32_t(ld32(w.qi + 0x10 + 4 * i));
        w.qiMax[i] = int32_t(ld32(w.qi + 0x20 + 4 * i));
    }
    w.codeBase = ld32(ld32(w.qi + 0x30) + 0x20);
    w.keyMask = ld32(w.qi + 0x34);
    Query q;
    for (int i = 0; i < 16; i++) q[i] = ld32(c->r[4] + 4 * i);
    walk(w, q, c->r[5], c->r[6]);
    return !w.aborted;
}

// the keys appended as the game's code does: _reserveMore whenever the array is full
void append(Cpu* c, uint32_t array, const std::vector<uint32_t>& keys) {
    for (uint32_t key : keys) {
        uint32_t size = ld32(array + 4);
        if (size == (ld32(array + 8) & 0x3FFFFFFF)) {
            guest_call(c, kReserveMore, {kAllocator, array, 4});
            size = ld32(array + 4);
        }
        st32(ld32(array) + 4 * size, key);
        st32(array + 4, size + 1);
    }
}

thread_local int t_inGame = 0;
thread_local std::vector<uint32_t> t_keys;  // the game's code runs (check mode): its own recursive calls stay the game's

}  // namespace

// hkpMoppObbVirtualMachine::queryAabbOnTree(const QueryInt*, const QueryFloat*?, const hkUint8* code, int chunkOffset)
extern "C" void hook_041BEDAC(Cpu* c) {
    const int m = mode();
    if (m == 0 || t_inGame) {
        f_041BEDAC_orig(c);
        return;
    }
    if (m == 2) {
        Walk w(t_keys);
        const uint32_t r3 = c->r[3], r4 = c->r[4], r5 = c->r[5], r6 = c->r[6];
        static std::atomic<uint64_t> hostNs{0}, gameNs{0};
        // (timed one after the other, in turns first, so neither gets the other's warm caches every time)
        static std::atomic<uint64_t> turn{0};
        const bool hostFirst = (turn.fetch_add(1) & 1) == 0;
        const uint32_t array = ld32(r3);
        const uint32_t before = ld32(array + 4);
        bool ok = false;
        uint64_t hNs = 0, gNs = 0;
        const auto host = [&] {
            const auto t0 = std::chrono::steady_clock::now();
            ok = run_native(c, w);
            hNs = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
            c->r[3] = r3, c->r[4] = r4, c->r[5] = r5, c->r[6] = r6;
        };
        const auto game = [&] {
            const auto t0 = std::chrono::steady_clock::now();
            t_inGame++;
            f_041BEDAC_orig(c);
            t_inGame--;
            gNs = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        };
        if (hostFirst) { host(); game(); }
        else {
            const Cpu saved = *c;
            game();
            const Cpu after = *c;
            *c = saved;
            host();
            *c = after;
        }
        hostNs += hNs;
        gameNs += gNs;
        const uint32_t after = ld32(array + 4), data = ld32(array);
        static std::atomic<uint64_t> calls{0}, bad{0}, skipped{0};
        const uint64_t n = calls.fetch_add(1) + 1;
        if (!ok) skipped++;
        else {
            bool same = after - before == w.keys.size();
            for (size_t i = 0; same && i < w.keys.size(); i++) same = ld32(data + 4 * (before + i)) == w.keys[i];
            if (!same && bad.fetch_add(1) < 20)
                LOG("[havok] OBB check: call %llu differs: game %u keys, host %zu (code %08X chunk %08X)",
                    (unsigned long long)n, after - before, w.keys.size(), r5, r6);
        }
        if (n % 5000 == 0)
            LOG("[havok] OBB check: %llu calls, %llu differ, %llu not done on the host; time: game %.2f us, host %.2f us a "
                "call (host walk without the appends)", (unsigned long long)n, (unsigned long long)bad.load(),
                (unsigned long long)skipped.load(), gameNs.load() / 1e3 / double(n), hostNs.load() / 1e3 / double(n));
        return;
    }
    Walk w(t_keys);
    if (!run_native(c, w)) {
        f_041BEDAC_orig(c);
        return;
    }
    append(c, w.qi ? ld32(w.qi) : 0, w.keys);
}
