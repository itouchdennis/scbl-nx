"""(scbl-nx) Functions whose translated body is replaced by a short host one (docs/havok-mopp-native.md, "Small functions").

Two kinds, both on the function's finished C text, so its callers' code does not change (a hook, tools/recomp/hooks.txt,
makes every caller reload its registers after the call: too dear for a helper with hundreds of call sites):

- the linker's long-branch thunks (__ghscallpatch_*, 1008 in Blacklist, 33000 call sites): they load a constant address
  and jump to it through ctr. The translation looks the target up at run time; here calls of one go to its target
  (thunks(), recomp.py) and the thunk itself, for indirect calls, is a direct tail call.
- BODIES: small hot functions written out as host C (64-bit division in one instruction instead of a loop, ...). Each
  is tied to the CRC of the game's instructions: another build of the game keeps the translation. The replaced code
  stays available to the new body as f_X_game where it needs it (a division by zero).

A host body writes no register the game's code does not write: callers may rely on that (the game's compiler keeps
values in volatile registers over calls to functions it knows). tools/recomp/check_nativefn.py compares each body with
the translation. WWHD_RECOMP_NATIVEFN=0: off.
"""
import re
import zlib

_WORDS = re.compile(r"/\* ([0-9A-F]{8}): ([0-9A-F]{8}) \*/$", re.M)
_HEAD = re.compile(r"void (f_[0-9A-F]{8})\(Cpu\* __restrict c\) \{\n")

# stwu r1,-16(r1); stw r31,12(r1); lis r31,hi; addi r31,r31,lo; mtctr r31; lwz r31,12(r1); addi r1,r1,16; bctr
_THUNK = (0x9421FFF0, 0x93E1000C, 0x3FE00000, 0x3BFF0000, 0x7FE903A6, 0x83E1000C, 0x38210010, 0x4E800420)

STATS = {"thunks": 0, "bodies": 0, "other_code": 0}

_D64 = """\
    const uint64_t n = ((uint64_t)c->r[3] << 32) | c->r[4], d = ((uint64_t)c->r[5] << 32) | c->r[6];
"""
_R64 = """\
    c->r[3] = (uint32_t)(v >> 32);
    c->r[4] = (uint32_t)v;
"""
# the l3d::LeadSpriteBuffer particle arrays: seven parallel arrays per frame parity, 16 bytes apart
_ARRAYS = """\
    const uint32_t a = %s, n = %s;
    if (%s) st32(%s, ld32(0x113B6C84u + a) + (n << 6));
    if (%s) st32(%s, ld32(0x113B6CA4u + a) + n);
    if (%s) st32(%s, ld32(0x113B6CE4u + a) + (n << 6));
    if (%s) st32(%s, ld32(0x113B6CC4u + a) + (n << 3));
    if (%s) st32(%s, ld32(0x113B6D04u + a) + (n << 2));
    if (%s) st32(%s, ld32(0x113B6D24u + a) + (n << 4));
    if (%s) st32(%s, ld32(0x113B6D44u + a) + n);
"""


def _arrays(a, n, regs):
    return _ARRAYS % ((a, n) + tuple(r for r in regs for _ in (0, 1)))


# canonical address: (CRC-32 of the instruction words, body, needs f_X_game)
BODIES = {
    # __gh_udiv64(u64 r3:r4, u64 r5:r6): shift and subtract, a bit a turn
    0x04EE5CB4: (0x962925AE, _D64 + """\
    if (__builtin_expect(!d, 0)) { f_04EE5CB4_game(c); return; }
    const uint64_t v = n / d;
""" + _R64, True),
    # __gh_urem64
    0x04EE5C14: (0xA74DCE6B, _D64 + """\
    if (__builtin_expect(!d, 0)) { f_04EE5C14_game(c); return; }
    const uint64_t v = n % d;
""" + _R64, True),
    # __gh_div64: the magnitudes divided, then the sign (the most negative number stays itself)
    0x04EE5F30: (0xFAFD1686, _D64 + """\
    if (__builtin_expect(!d, 0)) { f_04EE5F30_game(c); return; }
    const uint64_t un = (int64_t)n < 0 ? 0 - n : n, ud = (int64_t)d < 0 ? 0 - d : d;
    const uint64_t q = un / ud, v = (int64_t)(n ^ d) < 0 ? 0 - q : q;
""" + _R64, True),
    # __gh_rem64: the sign of the dividend
    0x04EE5E24: (0x01DE2D19, _D64 + """\
    if (__builtin_expect(!d || (n == 0xFFFFFFFF80000000ull && d == ~0ull), 0)) { f_04EE5E24_game(c); return; }
    const uint64_t un = (int64_t)n < 0 ? 0 - n : n, ud = (int64_t)d < 0 ? 0 - d : d;
    const uint64_t m = un % ud, v = (int64_t)n < 0 ? 0 - m : m;
""" + _R64, True),
    # FBox::Intersect(const FBox&): min xyz, max xyz; an unordered compare counts as touching, as fcmpu + bgt does
    0x025CCB9C: (0xC64D9008, """\
    const uint32_t a = c->r[3], b = c->r[4];
    #define F_(ea) u32_as_f32(ld32(ea))
    c->r[3] = !(F_(a) > F_(b + 12) || F_(b) > F_(a + 12) || F_(a + 4) > F_(b + 16) || F_(b + 4) > F_(a + 16) ||
                F_(a + 8) > F_(b + 20) || F_(b + 8) > F_(a + 20));
    #undef F_
""", False),
    # cmk_dcbi: two cache lines invalidated, nothing here
    0x021F5DA8: (0x83934F84, "    c->r[3] = 1;\n", False),
    # l3d::LeadSpriteBuffer::GetCurrentFrameParticle: the next particle's place in this frame's arrays
    0x037F8D14: (0xDE97EFE8, """\
    const uint32_t odd = (uint32_t)(int32_t)(int16_t)ld16(0x10B17D88u), count = 0x10B17D60u + (odd << 2);
    const uint32_t i = ld32(count);
    if (!((int32_t)ld32(0x113B6C68u + (odd << 4)) > (int32_t)i)) { c->r[3] = 0; return; }
""" + _arrays("odd << 4", "i", ["c->r[%d]" % r for r in range(4, 11)]) + """\
    const uint32_t mine = c->r[3] + 8 + (odd << 2);
    st32(mine, ld32(mine) + 1);
    st32(count, i + 1);
    c->r[3] = ld32(0x113B6C64u + a) + (n << 6);
""", False),
}


def crc_of(text):
    return zlib.crc32(b"".join(int(w, 16).to_bytes(4, "big") for _, w in _WORDS.findall(text)))


def _thunk_target(words):
    if len(words) != 8:
        return None
    for i, (w, t) in enumerate(zip(words, _THUNK)):
        if w != t and not (i in (2, 3) and w & 0xFFFF0000 == t):
            return None
    lo = words[3] & 0xFFFF
    return (((words[2] & 0xFFFF) << 16) + lo - (0x10000 if lo & 0x8000 else 0)) & 0xFFFFFFFF


def thunks(word, entries, end):
    """{thunk: its target} among the function entries; word(address) reads the game's code, which stops at `end`."""
    out = {}
    for a in entries:
        if a + 32 <= end and word(a) == _THUNK[0] and word(a + 28) == _THUNK[7]:
            t = _thunk_target([word(a + 4 * i) for i in range(8)])
            if t is not None:
                out[a] = t
    return out


def transform(text, call_name):
    """A function's C text as recomp.py wrote it, or its replacement. call_name(address) names the C function at a
    game address (f_X, an import) or gives None."""
    h = _HEAD.search(text)
    if not h or h.start() != 0:  # (hooked functions start with the hook's line)
        return text
    addr = int(h.group(1)[2:], 16)
    entry = BODIES.get(addr)
    if entry:
        crc, body, keep = entry
        if crc_of(text) != crc:
            STATS["other_code"] += 1
            return text
        STATS["bodies"] += 1
        enter = "    PPC_ENTER_FN(0x%08Xu, f_%08X);\n" % (addr, addr)
        game = ""
        if keep:
            name = "f_%08X_game" % addr
            game = "static __attribute__((noinline, cold)) " + text.replace(
                "PPC_ENTER_FN(0x%08Xu, f_%08X)" % (addr, addr), "PPC_ENTER(0x%08Xu)" % addr).replace(
                h.group(0), "void %s(Cpu* __restrict c) {\n" % name, 1) + "\n"
        return game + h.group(0) + enter + body + "}"
    if "PPC_IJUMP" in text and len(text) < 2000:
        target = _thunk_target([int(w, 16) for _, w in _WORDS.findall(text)])
        name = call_name(target) if target is not None else None
        if name:
            STATS["thunks"] += 1
            return h.group(0) + "    MUSTTAIL return %s(c); /* %08X: thunk to %08X */\n}" % (name, addr, target)
    return text
