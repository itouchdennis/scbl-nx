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
