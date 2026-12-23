#!/usr/bin/env python3
"""(scbl-nx) Runs the host bodies of nativefn.py against the translation of the game's code, on this PC.

  check_nativefn.py GEN_DIR [--rounds N]

GEN_DIR: generated code made with WWHD_RECOMP_NATIVEFN=0 (it must hold the game's own bodies). Both versions get the
same registers and memory: random values, edge cases (0, 1, -1, the most negative number, NaN, infinities, equal
bounds). Compared: r3, r4, that no register is written which the game's code leaves alone, r1 and r14-r31, and the
memory outside the stack. Nothing is stored but the compiled test, in a temporary folder.
"""
import argparse
import glob
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import nativefn  # noqa: E402

MAIN = r"""
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#define STACK 0x0F000000u
#define DATA 0x20000000u
static uint64_t s_ = 88172645463325252ull;
static uint64_t rnd(void) { s_ ^= s_ << 13; s_ ^= s_ >> 7; s_ ^= s_ << 17; return s_; }
static uint64_t val64(void) {
    static const uint64_t e[] = {0, 1, 2, 3, 10, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0x100000000, 0x7FFFFFFFFFFFFFFF,
        0x8000000000000000, 0xFFFFFFFFFFFFFFFF, 0xFFFFFFFF80000000, 0xFFFFFFFF7FFFFFFF, 0xFFFFFFFF00000000, 1000000};
    switch (rnd() % 4) {
    case 0: return e[rnd() % 16];
    case 1: return e[rnd() % 16] + (rnd() % 5) - 2;
    default: { uint64_t v = rnd() >> (rnd() % 64); return rnd() & 1 ? v : 0 - v; }
    }
}
static uint32_t valf(void) {
    static const uint32_t e[] = {0, 0x80000000, 0x3F800000, 0xBF800000, 0x7F800000, 0xFF800000, 0x7FC00000, 0xFFC00001, 1, 0x80000001, 0x00800000};
    if (rnd() % 6 == 0) return e[rnd() % 11];
    float f = (float)(int)(rnd() % 41 - 20) * 0.5f; uint32_t u; memcpy(&u, &f, 4); return u;
}
static void prep(Cpu* c, uint32_t fn, uint64_t round) {
    for (int i = 0; i < 32; i++) c->r[i] = (uint32_t)rnd();
    c->r[1] = STACK; c->preempt = 0;
    switch (fn) {
    case 0x025CCB9C:
        c->r[3] = DATA; c->r[4] = DATA + 0x40;
        for (int i = 0; i < 0x60; i += 4) st32(DATA + i, valf());
        break;
    case 0x037F8D14:
        c->r[3] = DATA;
        for (int i = 0; i < 0x40; i += 4) st32(DATA + i, (uint32_t)rnd() % 50);
        for (int i = 4; i <= 10; i++) c->r[i] = rnd() % 3 ? DATA + 0x100 + 16 * i : 0;
        st16(0x10B17D88u, rnd() & 1);
        for (int k = 0; k < 2; k++) {
            st32(0x10B17D60u + 4 * k, (uint32_t)rnd() % 20 - 2);
            for (int a = 0; a < 8; a++) { st32(0x113B6C64u + 0x20 * a + 16 * k, DATA + 0x10000 * a + 0x1000 * k); st32(0x113B6C68u + 0x20 * a + 16 * k, 10); }
        }
        break;
    default: { uint64_t n = val64(), d = val64(); if (round % 64 == 0) d = 0;
        c->r[3] = n >> 32; c->r[4] = (uint32_t)n; c->r[5] = d >> 32; c->r[6] = (uint32_t)d; }
    }
}
int main(int argc, char** argv) {
    const uint64_t rounds = strtoull(argv[1], 0, 0);
    if (mmap(PPC_MEM_BASE, 0x40000000ull, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) == MAP_FAILED) return 2;
    int bad = 0;
    static uint8_t before[3][0x200], after[3][0x200];
    static const uint32_t area[3] = {DATA, 0x10B17D60u, 0x113B6C64u};
    for (unsigned k = 0; k < sizeof T / sizeof T[0]; k++) {
        uint64_t differ = 0;
        for (uint64_t i = 0; i < rounds; i++) {
            Cpu a, b; memset(&a, 0, sizeof a);
            prep(&a, T[k].addr, i); b = a; const Cpu in = a;
            for (int m = 0; m < 3; m++) memcpy(before[m], ppc_ptr(area[m]), 0x200);
            T[k].game(&a);
            for (int m = 0; m < 3; m++) { memcpy(after[m], ppc_ptr(area[m]), 0x200); memcpy(ppc_ptr(area[m]), before[m], 0x200); }
            T[k].host(&b);
            int ok = a.r[3] == b.r[3] && (T[k].two ? a.r[4] == b.r[4] : 1);
            for (int m = 0; m < 3; m++) ok &= !memcmp(after[m], ppc_ptr(area[m]), 0x200);
            for (int r = 0; r < 32; r++) if (r != 3 && r != 4) { if (r == 1 || r >= 13) ok &= a.r[r] == b.r[r]; else ok &= b.r[r] == in.r[r] || a.r[r] == b.r[r]; }
            if (!ok && differ++ < 3)
                printf("  %08X in r3-r6 %08X %08X %08X %08X game %08X %08X host %08X %08X\n", T[k].addr, in.r[3], in.r[4], in.r[5], in.r[6], a.r[3], a.r[4], b.r[3], b.r[4]);
        }
        printf("%08X %llu rounds, %llu differ\n", T[k].addr, (unsigned long long)rounds, (unsigned long long)differ);
        bad |= differ != 0;
    }
    return bad;
}
"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("gen")
    ap.add_argument("--rounds", type=int, default=3000000)
    a = ap.parse_args()
    src = {}
    pat = re.compile(r"^void (f_[0-9A-F]{8})\(Cpu\* __restrict c\) \{\n.*?^\}", re.S | re.M)
    texts = [open(p).read() for p in sorted(glob.glob(os.path.join(a.gen, "code_*.c")))]
    todo = ["f_%08X" % x for x in nativefn.BODIES]
    while todo:
        name = todo.pop()
        if name in src:
            continue
        for t in texts:
            i = t.find("void %s(Cpu* __restrict c) {\n" % name)
            if i >= 0:
                src[name] = pat.match(t, i).group(0)
                break
        else:
            sys.exit("%s is not in %s" % (name, a.gen))
        todo += re.findall(r"\b(f_[0-9A-F]{8})\(c\)", src[name])
    out = ['#include "ppc.h"\n#include <string.h>\nint g_ppc_trace; void ppc_trace_enter(uint32_t a) {} void ppc_preempt(Cpu* c) {}\n']
    out += ["void %s(Cpu* __restrict c); void h%s(Cpu* __restrict c);\n" % (n, n) for n in src]
    out += [t + "\n" for t in src.values()]
    rows = []
    for addr in nativefn.BODIES:
        n = "f_%08X" % addr
        new = nativefn.transform(src[n], lambda x: None)
        if new is src[n]:
            sys.exit("%s: not replaced (other code, or GEN_DIR already has the host body)" % n)
        out.append(new.replace("void %s(Cpu* __restrict c)" % n, "void h%s(Cpu* __restrict c)" % n) + "\n")
        rows.append("{0x%08Xu, %s, h%s, %d}" % (addr, n, n, addr >> 16 == 0x04EE))
    out.append("static const struct { uint32_t addr; void (*game)(Cpu* __restrict); void (*host)(Cpu* __restrict); int two; } T[] = {%s};\n" % ", ".join(rows))
    with tempfile.TemporaryDirectory() as d:
        c = os.path.join(d, "t.c")
        with open(c, "w") as f:
            f.write("".join(out) + MAIN)
        inc = os.path.join(HERE, "..", "..", "runtime", "include")
        subprocess.check_call([os.environ.get("CC", "gcc"), "-O2", "-w", "-I", inc, "-o", d + "/t", c, "-lm"])
        sys.exit(subprocess.call([d + "/t", str(a.rounds)]))


if __name__ == "__main__":
    main()
