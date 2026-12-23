# Havok MOPP ray queries as host code (plan)

## Why
In fights the game's main thread spends ~19% of its time (console profile, 2026-11-30, PGO build) in three Havok MOPP
virtual machines that walk the static geometry's MOPP trees: AI line-of-sight checks, shots, character and ragdoll
collision (bodies on the floor keep costing frames).

| Function | Address | Size | Main thread (self) |
|---|---|---|---|
| `hkpMoppLongRayVirtualMachine::queryRayOnTree` | 041B4548 | 0x1660 (1432 insns) | ~10% |
| `hkpMoppAabbCastVirtualMachine::queryRayOnTree` | 041B21C8 | 0x1A64 (1689 insns) | ~5% |
| `hkpMoppObbVirtualMachine::queryAabbOnTree` | 041BEDAC | 0xB40 (720 insns) | ~4% |

The translation is already structured C (the opcode switch is a jump table, `switch (c->ctr)`), so the gain has to come
from host code: guest memory reads without byte swaps per field, floats as floats (paired singles are doubles with a
rounding per operation in the translation), no CR emulation, no register write-backs around the recursive calls.

## Interface (from the translation)
- Recursive: each function calls itself for the second child of a split node.
- Terminal nodes are reported through virtual calls (PPC_ICALL: the query's collector, `+0x34` of the query int struct,
  vtable `+0x58` / `+0x5C`), so the hits and their order are the observable result, plus the query float struct's
  early-out fraction that the collector may lower between hits.
- Scratch from hkLifoAllocator (`allocateFromNewSlab`, `slowBlockFree`) and `hkArrayUtil::_reserveMore`.

## Plan
1. Smallest first: `hkpMoppObbVirtualMachine::queryAabbOnTree` (720 insns, no ray math, only AABB tests).
2. A hook per function (tools/recomp/hooks.txt) with `SCBL_NATIVE_MOPP=1|0|check`.
3. Check mode: the native walk runs first and records the terminal keys it would report (no collector calls), then the
   game's code runs as usual and its reports are recorded by hooking the collector entry points; the two lists must be
   equal (keys, order, early-out values). Run on Linux (save in a fight) and on the console before the native walk
   replaces the game's.
4. Then the AABB cast, then the long ray (the hot one), each with the same check.

Floats: the native code must reproduce the translation's rounding exactly (each single-precision operation rounded to
single; `fmadds` / `ps_madd` as the translation computes them), or the node choices can differ at boundaries.

## Status
- `hkpMoppObbVirtualMachine::queryAabbOnTree` (041BEDAC): done, `runtime/src/scbl/havok_native.cpp`, default on since
  v0.6.0. Linux check: 160000 calls, no difference.

- `hkpMoppLongRayVirtualMachine::queryRayOnTree` (041B4548) and `hkpMoppAabbCastVirtualMachine::queryRayOnTree`
  (041B21C8): the walk is native (`runtime/src/scbl/havok_rays.h`, hooks in `havok_rays.cpp`, 2026-12-23). A leaf goes
  to the game's own function, started at that node with the same query, key offset and chunk: a leaf has no children, so
  that call does the shape lookup, the filter, the collector and the early-out as always, and returns. The native walk
  reads the early-out back after each child, where the game's code does.
  `tools/scbl/check_havok_rays.py` runs both on random trees and segments (every opcode, nested rescales and chunk jumps,
  the early-out lowered at random) and compares the leaves, their order, the segment and the fractions bit for bit:
  38 million queries, no difference. About twice as fast on a PC; not measured on the console yet.
  The file must be built with `-ffp-contract=off`: with fused multiply-adds both walks take other branches.

## Small functions (tools/recomp/nativefn.py)
A console profile of the rain level (2026-12-22) also showed small helpers: `__gh_udiv64` (a 64-bit division as a shift
loop, ~3% of core 1), `FBox::Intersect`, the particle buffer's getter, and the linker's long-branch thunks (1749 of them,
25000 direct call sites, each looking its constant target up at run time). A hook would make all their callers reload their
registers, so the recompiler replaces only the function's body, and only when the game's instructions are the expected
ones (CRC). `tools/recomp/check_nativefn.py` compares each body with the translation.

What the same profile ruled out: single/double conversions are 3.5% of the hot functions' instructions, while nearly half
of the samples stand on a load. The main thread mostly waits for memory, so float locals would gain little.

## What the long ray's leaves do (notes, 2026-11-30)
Unlike the OBB walk, a leaf is handled inside the function, through the game's virtual functions:
1. the child shape: `shapeContainer->getChildShape(key, buffer)` (vtable +0x34 of `*(query+0x64)`); the 512-byte
   buffer comes from the thread's hkLifoAllocator (`allocateFromNewSlab` when the slab is full, `slowBlockFree` after)
2. the collision filter, if `query+0x48` is set: `filter->isCollisionEnabled(input, ..., container, key)` (vtable +0x0C),
   result byte tested
3. without a collector (`query+0x58` zero): `shape->castRay(input, output)` (vtable +0x3C) into `query+0x5C`; the
   output's hit fraction is copied to `query+0x54` (the ray's early-out for the rest of the walk)
4. with a collector: `shape->castRayWithCollector(input, cdBody, collector)` (vtable +0x34), with the cdBody's shape
   key path at `collector+0x20+4*depth` (`+0x40` the depth, raised around the call); on a hit `query+0x50` = 1 and
   `query+0x54` = the collector's early-out (`+0x10`)
So a native walk must make these guest calls itself, at the same moments and with the same arguments, and read the
early-out back after each one. A check mode cannot run both walks for real (the collector's state changes); the plan is
to record the guest calls (target, arguments, early-out before) of the native walk in a dry run that answers each
call from the game's real run recorded first, or to compare per leaf on Linux in a debugger-like replay.
