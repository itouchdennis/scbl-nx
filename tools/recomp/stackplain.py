"""(scbl-nx) Stack accesses as plain memory accesses (runtime/include/ppc.h ld32s/st32s/...).

Every guest load and store is a volatile access (ppc.h: other threads may change guest memory), so the compiler can
neither keep a value just stored in a register nor merge or reorder the accesses. Those whose address is r1 plus a
constant are the thread's own stack frame (44% of the accesses in Blacklist's code: callee-saved spills, locals, the
int -> float conversions through r1+8): this pass gives them the plain helpers. WWHD_RECOMP_STACKPLAIN=0: off.
"""
import re

_FN = r"(ld8|ld16|ld32|ld64|st8|st16|st32|st64|ldf32|ldf64|stf32|stf64)"
_R1 = r"(?:\br1|c->r\[1\])"
_EA_BLOCK = re.compile(r"\{ uint32_t ea = " + _R1 + r" \+ 0x[0-9A-F]+u; ")
_EA_CALL = re.compile(r"\b" + _FN + r"\(ea\b")
_DIRECT = re.compile(r"\b" + _FN + r"\((" + _R1 + r") \+ 0x")


def transform(s):
    """One statement's C text with its stack accesses made plain."""
    if "r1 + 0x" not in s and "r[1] + 0x" not in s:
        return s
    s = _DIRECT.sub(lambda m: m.group(1) + "s(" + m.group(2) + " + 0x", s)
    m = _EA_BLOCK.search(s)
    if m:
        # the block's accesses through ea (and ea + n): all in this frame
        start = m.end()
        depth, i = 1, start
        while i < len(s) and depth:
            if s[i] == "{":
                depth += 1
            elif s[i] == "}":
                depth -= 1
            i += 1
        s = s[:start] + _EA_CALL.sub(lambda m2: m2.group(1) + "s(ea", s[start:i]) + s[i:]
    return s
