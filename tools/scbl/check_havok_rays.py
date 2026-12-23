#!/usr/bin/env python3
"""Runs the native MOPP ray walks (runtime/src/scbl/havok_rays.h) against the game's code, on this PC.

  check_havok_rays.py GEN_DIR [--seconds N] [--cxx "g++ ..."] [--run "qemu-aarch64 ..."] [--time]

GEN_DIR: your generated code (tools/recomp/recomp.py). Both walk the same random trees (every opcode, nested rescales
and chunk jumps) with the same random segments; the game's leaves are cut short: they note the key and lower the early-out
fraction now and then. Compared bit for bit: the leaves and their order, the segment left behind, the fractions.
"""
import argparse
import glob
import os
import re
import shlex
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
# the label where the leaf's key is ready, and the function's end
FUNCS = {"041B4548": ("L_041B5558", "L_041B5AF8", "r24"), "041B21C8": ("L_041B34F0", "L_041B3BD4", "r27")}

HEAD = """
#include "ppc.h"
#ifdef __cplusplus
extern "C" {
#endif
void leaf_cb(uint32_t q, uint32_t key);
"""
MAIN = r"""
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <vector>
#include <sys/mman.h>
#include "funcs_t.h"
#include "scbl/havok_rays.h"
extern "C" {
int g_ppc_trace; void ppc_trace_enter(uint32_t) {} void ppc_preempt(Cpu*) {}
#ifdef __SWITCH__
#error host only
#endif
}
static uint64_t s_ = 88172645463325252ull;
static uint32_t rnd() { s_ ^= s_ << 13; s_ ^= s_ >> 7; s_ ^= s_ << 17; return uint32_t(s_ >> 16); }
static uint32_t rn(uint32_t n) { return rnd() % n; }
enum : uint32_t { STACK = 0x0F000000, CODE = 0x20000000, Q = 0x21000000, QF = 0x21000100, RAY = 0x21000200, INFO = 0x21000300, IN = 0x21000400 };
static bool g_box; static uint64_t g_seed; static std::vector<uint32_t> g_log; static uint64_t g_ops[256];
extern "C" void leaf_cb(uint32_t q, uint32_t key) {
    g_log.push_back(key);
    uint64_t h = (g_seed ^ (g_log.size() * 0x9E3779B97F4A7C15ull)) * 0xBF58476D1CE4E5B9ull; h ^= h >> 31;
    if (h % 3 == 0) { // a hit: the fraction only goes down
        const uint32_t a = q + (g_box ? 0x1C : 0x54);
        const float t = u32_as_f32(ld32(a)) * (float((h >> 8) % 1000) / 1000.0f);
        st32(a, f32_as_u32(t));
    }
}
static std::vector<uint8_t> chunks; // built bottom-up
typedef std::vector<uint8_t> Bytes;
static void add(Bytes& a, const Bytes& b) { a.insert(a.end(), b.begin(), b.end()); }
static uint32_t g_chunkEnd;
static Bytes node(int depth) {
    Bytes o;
    const auto by = [&](uint32_t v) { o.push_back(uint8_t(v)); };
    const uint32_t kind = depth <= 0 ? 90 + rn(10) : rn(100);
    if (kind < 62) {
        static const uint8_t ops[] = {0x10,0x11,0x12,0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,0x18,0x19,0x1A,0x1B,0x1C,0x20,0x21,0x22,0x23,0x24,0x25};
        uint32_t op = ops[rn(sizeof ops)];
        const Bytes l = node(depth - 1), r = node(depth - 1);
        if (l.size() > 255 && op < 0x23) op = 0x23 + rn(3);
        g_ops[op]++;
        uint32_t lo = rn(256), hi = lo + rn(24) > 255 ? 255 : lo + rn(24);
        if (rn(8) == 0) { lo = rn(256); hi = rn(256); }
        by(op);
        if (op < 0x20) { by(hi); by(lo); by(l.size()); }
        else if (op < 0x23) { by(lo); by(l.size()); }
        else { const uint32_t pad = rn(3); by(hi); by(lo); by(pad >> 8); by(pad); by((pad + l.size()) >> 8); by(pad + l.size()); for (uint32_t i = 0; i < pad; i++) by(0xFF); }
        add(o, l); add(o, r);
        return o;
    }
    uint32_t op;
    if (kind < 90) {
        static const uint8_t ops[] = {1,2,3,4,1,1,5,6,7,8,9,0xA,0xB,0xC,0x70,0xD,0x26,0x27,0x28,0x29,0x2A,0x2B,0x26,0x27,0x28,0x60,0x63,0x64,0x67,0x68,0x6B};
        op = ops[rn(sizeof ops)];
        g_ops[op]++;
        by(op);
        const uint32_t skip = rn(5);
        if (op <= 4) { for (int i = 0; i < 3; i++) by(rn(200)); }
        else if (op == 5) by(skip);
        else if (op == 6) { by(0); by(skip); }
        else if (op == 7) { by(0); by(0); by(skip); }
        else if (op == 8) { by(0); by(0); by(0); by(skip); }
        else if (op == 9 || (op >= 0x60 && op < 0x64)) by(rnd());
        else if (op == 0xA || (op >= 0x64 && op < 0x68)) { by(rnd()); by(rnd()); }
        else if (op == 0xB || op >= 0x68 && op < 0x6C) { by(0); for (int i = 0; i < 3; i++) by(rnd()); }
        else if (op == 0xD) for (int i = 0; i < 4; i++) by(rnd());
        else if (op == 0xC || op == 0x70) { // the rest in a chunk of its own
            const Bytes r = node(depth - 1);
            uint32_t at = (g_chunkEnd + 511) & ~511u; g_chunkEnd = at + uint32_t(r.size());
            for (size_t i = 0; i < r.size(); i++) *ppc_ptr(CODE + at + uint32_t(i)) = r[i];
            if (op == 0xC) { by(at >> 17); by(at >> 9); } else { by(at >> 24); by(at >> 16); by(at >> 8); by(at); }
            return o;
        }
        else if (op < 0x29) { uint32_t a = rn(200), b = a + rn(56); by(a); by(b); }
        else { uint32_t a = rn(150) << 16 | rnd() & 0xFFFF, b = a + (rn(100) << 16); for (uint32_t v : {a, b}) { by(v >> 16); by(v >> 8); by(v); } }
        if (op >= 5 && op <= 8) for (uint32_t i = 0; i < skip; i++) by(0xFF);
        add(o, node(depth - 1));
        return o;
    }
    static const uint8_t leaves[] = {0x30,0x3F,0x4F,0x35,0x50,0x51,0x52,0x53,0x00};
    op = leaves[rn(sizeof leaves)]; g_ops[op]++; by(op);
    if (op >= 0x50) for (uint32_t i = 0; i <= op - 0x50; i++) by(rnd());
    return o;
}
static float coord() { if (rn(12) == 0) return float(rn(256)); return float(int(rn(400000)) - 72000) / 1000.0f; }
static void setup() {
    g_chunkEnd = 512;
    Bytes c;
    do { g_chunkEnd = 512; c = node(4 + rn(9)); } while (c.size() < 8 || c.size() > 60000);
    // the root behind the chunks
    const uint32_t at = (g_chunkEnd + 511) & ~511u;
    for (size_t i = 0; i < c.size(); i++) *ppc_ptr(CODE + at + uint32_t(i)) = c[i];
    st32(INFO + 0x20, CODE); g_chunkEnd = at;
}
static void query() {
    const auto f = [](uint32_t a, float v) { st32(a, f32_as_u32(v)); };
    for (int i = 0; i < 4; i++) f(INFO + 0x10 + 4 * i, i < 3 ? float(int(rn(2000)) - 1000) * 0.13f : 0.0f);
    const float scale = 0.5f + float(rn(1000)) / 777.0f, s0 = 1.0f / 65536.0f / scale;
    st32(Q + 0x10, INFO); f(Q + 0x14, s0 * (rn(4) ? 1.0f : 1.7f));
    const uint32_t in = g_box ? uint32_t(IN) : Q + 0x20;
    st32(Q + 0x2C, 0);
    for (int i = 0; i < 4; i++) f(QF + 4 * i, 0.0f);
    for (int k = 0; k < 2; k++) for (int i = 0; i < 4; i++) {
        float v = i < 3 ? coord() : float(rn(3)); if (k && rn(6) == 0) v = u32_as_f32(ld32(RAY + 4 * i));
        f(RAY + 16 * k + 4 * i, v);
        f(in + 16 * k + 4 * i, v / scale + u32_as_f32(ld32(INFO + 0x10 + 4 * i)));
    }
    if (g_box) {
        st32(Q + 0x2C, IN); f(Q + 0x1C, 1.0f); f(Q + 0x20, 1.0f); st32(Q + 0x30, rn(2) ? 0xFFFFFFFF : 0);
        float sum = 0; for (int i = 0; i < 4; i++) { const float e = i < 3 ? float(rn(9000)) / 1000.0f : 0.0f; sum += e; f(QF + 0x10 + 4 * i, e); }
        f(QF + 0x20, sum); st32(QF + 0x24, 0); f(QF + 0x28, scale); st32(QF + 0x2C, rn(1000)); st32(QF + 0x30, 7);
        st32(IN + 0x38, 0x21000500); st32(0x21000500, 0x21000540); st32(0x21000574, 0);
    } else {
        f(Q + 0x54, 1.0f); st32(Q + 0x68, rn(2) ? 0xFFFFFFFF : 0);
        st32(QF + 0x10, 0); f(QF + 0x14, scale); st32(QF + 0x18, rn(1000)); st32(QF + 0x1C, 7);
    }
}
template <bool Box> struct Leaf {
    Cpu* c; void (*game)(Cpu* __restrict);
    void operator()(uint32_t p, uint32_t chunk, const havok_rays::Scale<Box>& s) {
        const uint32_t sp = c->r[1], at = (sp - 0x80) & ~15u;
        s.store(at + 0x10); c->r[1] = at; c->r[3] = Q; c->r[4] = at + 0x10; c->r[5] = p; c->r[6] = RAY; c->r[7] = chunk;
        game(c); c->r[1] = sp;
    }
};
template <bool Box> static void native(Cpu* c, void (*game)(Cpu* __restrict)) {
    Leaf<Box> leaf{c, game};
    havok_rays::Walk<Box, Leaf<Box>> w{c->r[3], leaf};
    w.run(c->r[4], c->r[6], c->r[5], c->r[7]);
}
int main(int argc, char** argv) {
    if (mmap(PPC_MEM_BASE, 0x40000000ull, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) == MAP_FAILED) return 2;
    g_box = argv[1][0] == 'b'; const double seconds = atof(argv[2]); s_ += strtoull(argv[3], 0, 0) * 0x9E3779B97F4A7C15ull;
    CONSTANTS
    *ppc_ptr(0x1241B8D4) = 1; *ppc_ptr(0x1241B8D8) = 1; *ppc_ptr(0x1241B8DC) = 1;
    const auto game = g_box ? f_041B21C8 : f_041B4548; const auto host = g_box ? native<true> : native<false>;
    uint64_t runs = 0, leaves = 0, bad = 0, multi = 0; double tg = 0, th = 0; using clk = std::chrono::steady_clock;
    const auto start = clk::now(); static uint8_t before[0x600], after[0x600];
    while (std::chrono::duration<double>(clk::now() - start).count() < seconds) {
        setup();
        for (int k = 0; k < 40; k++) {
            query(); g_seed = rnd();
            memcpy(before, ppc_ptr(Q), sizeof before);
            Cpu c; memset(&c, 0, sizeof c); c.r[1] = STACK; c.r[3] = Q; c.r[4] = QF; c.r[5] = CODE + g_chunkEnd; c.r[6] = RAY; c.r[7] = 0; Cpu d = c;
            g_log.clear(); auto t0 = clk::now(); game(&c); tg += std::chrono::duration<double>(clk::now() - t0).count();
            const std::vector<uint32_t> want = g_log; memcpy(after, ppc_ptr(Q), sizeof after); memcpy(ppc_ptr(Q), before, sizeof before);
            g_log.clear(); t0 = clk::now(); host(&d, game); th += std::chrono::duration<double>(clk::now() - t0).count();
            runs++; leaves += want.size(); multi += want.size() > 3;
            if (want != g_log || memcmp(after, ppc_ptr(Q), sizeof after)) {
                size_t i = 0; while (i < want.size() && i < g_log.size() && want[i] == g_log[i]) i++;
                size_t m = 0; while (m < sizeof after && after[m] == *ppc_ptr(Q + uint32_t(m))) m++;
                if (bad++ < 5) printf("  run %llu differs: %zu / %zu leaves, first difference at leaf %zu, memory at +%zX\n", (unsigned long long)runs, want.size(), g_log.size(), i, m);
            }
        }
    }
    int unused = 0; for (int op = 1; op < 0x6C; op++) if (!g_ops[op] && ((op < 0xE) || (op >= 0x10 && op < 0x1D) || (op >= 0x20 && op < 0x2C))) unused++;
    printf("%s seed %s: %llu runs, %llu leaves (%llu runs with more than 3), %llu differ; %d opcodes never used; game %.2f us, host %.2f us a run\n", g_box ? "box cast" : "long ray", argv[3],
           (unsigned long long)runs, (unsigned long long)leaves, (unsigned long long)multi, (unsigned long long)bad, unused, tg * 1e6 / double(runs), th * 1e6 / double(runs));
    return bad != 0;
}
"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("gen")
    ap.add_argument("rpx", help="the game's Blacklist.rpx: the constants the code reads")
    ap.add_argument("--seconds", type=float, default=10)
    ap.add_argument("--jobs", type=int, default=6, help="runs at the same time, each with its own seed")
    ap.add_argument("--cc", default="gcc")
    ap.add_argument("--cxx", default="g++")
    ap.add_argument("--flags", default="-O2 -ffp-contract=off")
    ap.add_argument("--run", default="", help="a command in front of the test, e.g. qemu-aarch64 -L ...")
    a = ap.parse_args()
    texts = [open(p).read() for p in sorted(glob.glob(os.path.join(a.gen, "code_28*.c")))]
    src = []
    names = set()
    for f, (leaf, end, q) in FUNCS.items():
        for name in ("f_%s_orig" % f, "f_" + f):
            t = next((t for t in texts if "\nvoid %s(Cpu* __restrict c) {\n" % name in t), None)
            if t:
                break
        i = t.index("\nvoid %s(Cpu* __restrict c) {\n" % name) + 1
        t = t[i:t.index("\n}\n", i) + 3].replace(name + "(", "f_%s(" % f)
        assert t.count(leaf + ": ;") == 1
        key = "r28" if f == "041B4548" else "r30"
        t = t.replace(leaf + ": ;", "%s: ;\n    leaf_cb(%s, %s); goto %s;" % (leaf, q, key, end))
        names |= set(re.findall(r"\b((?:f|imp|hook)_\w+)\(c\)", t)) - {"f_" + x for x in FUNCS}
        src.append(t)
    # the imported thread lookup before the long ray's leaf label: any thread block will do
    stubs = "".join("void %s(Cpu* c) { c->r[3] = 0x21000700u; }\n" % n for n in sorted(names))
    stubs += "void ppc_unimplemented(Cpu* c, uint32_t a, uint32_t i) { __builtin_trap(); }\nvoid ppc_trap(Cpu* c, uint32_t a) { __builtin_trap(); }\n" \
             "PpcFunc ppc_ijump_resolve(Cpu* c, uint64_t* s) { __builtin_trap(); }\nvoid ppc_icall_miss(Cpu* c, uint64_t* s) { __builtin_trap(); }\nvoid ppc_dispatch(Cpu* c) { __builtin_trap(); }\n"
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    from rpx import Rpx
    const = []
    for s in Rpx(a.rpx).sections:
        for lo in (0x108B1DD0, 0x108B1E00):
            if s.addr and s.addr <= lo < s.addr + s.size:
                d = bytes(s.data[lo - s.addr:][:0x30])
                const += ["st32(0x%Xu, 0x%Xu);" % (lo + i, int.from_bytes(d[i:i + 4], "big")) for i in range(0, 0x30, 4)]
    with tempfile.TemporaryDirectory() as d:
        protos = "".join("void %s(Cpu* __restrict c);\n" % n for n in sorted(names | {"f_" + x for x in FUNCS}))
        open(d + "/funcs_t.h", "w").write(HEAD + protos + "#ifdef __cplusplus\n}\n#endif\n")
        open(d + "/game.c", "w").write('#include "funcs_t.h"\n' + stubs + "\n".join(src))
        open(d + "/main.cpp", "w").write(MAIN.replace("CONSTANTS", " ".join(const)))
        inc = ["-I", ROOT + "/runtime/include", "-I", ROOT + "/runtime/src", "-I", d]
        fl = shlex.split(a.flags) + ["-fwrapv", "-fno-strict-aliasing", "-w"]
        one = subprocess.Popen(shlex.split(a.cc) + fl + inc + ["-c", d + "/game.c", "-o", d + "/game.o"])
        subprocess.check_call(shlex.split(a.cxx) + fl + ["-std=c++20"] + inc + ["-c", d + "/main.cpp", "-o", d + "/main.o"])
        if one.wait():
            sys.exit(1)
        subprocess.check_call(shlex.split(a.cxx) + ["-static-libstdc++", "-o", d + "/t", d + "/game.o", d + "/main.o"])
        runs = [subprocess.Popen(shlex.split(a.run) + [d + "/t", "box" if j % 2 else "ray", str(a.seconds), str(j + 1)]) for j in range(a.jobs)]
        sys.exit(any([r.wait() for r in runs]))


if __name__ == "__main__":
    main()
