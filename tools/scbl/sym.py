#!/usr/bin/env python3
"""Names of game addresses, from the RPX's own symbol table (your copy of the game; nothing is stored).

  sym.py RPX ADDR...          the function (or data object) each address is in, with the offset
  sym.py RPX --find TEXT      symbols whose name holds TEXT
"""
import bisect
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
from rpx import Rpx  # noqa: E402

r = Rpx(sys.argv[1])
syms = sorted((s.value, s.size, s.name) for s in r.symbols if s.name and s.section is not None and s.type in (1, 2))
starts = [a for a, _, _ in syms]
if sys.argv[2] == "--find":
    for a, size, name in syms:
        if sys.argv[3] in name:
            print("%08X %6X %s" % (a, size, name))
    sys.exit()
for text in sys.argv[2:]:
    addr = int(text, 16)
    i = bisect.bisect_right(starts, addr) - 1
    if i < 0:
        print("%08X ?" % addr)
        continue
    a, size, name = syms[i]
    print("%08X %s+0x%X%s" % (addr, name, addr - a, "" if addr < a + max(size, 1) else " (past its end)"))
