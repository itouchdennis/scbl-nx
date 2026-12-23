"""nativefn.py: which functions are replaced (the bodies themselves: check_nativefn.py, with your generated code)."""
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import nativefn  # noqa: E402

HEAD = "void f_%08X(Cpu* __restrict c) {\n    PPC_ENTER_FN(0x%08Xu, f_%08X);\n"


def function(addr, words, last="MUSTTAIL return PPC_IJUMP(c)(c);"):
    lines = ["    %s /* %08X: %08X */" % (last if i == len(words) - 1 else ";", addr + 4 * i, w) for i, w in enumerate(words)]
    return HEAD % (addr, addr, addr) + "\n".join(lines) + "\n    __builtin_unreachable();\n}"


def thunk(hi, lo):
    return [0x9421FFF0, 0x93E1000C, 0x3FE00000 | hi, 0x3BFF0000 | lo, 0x7FE903A6, 0x83E1000C, 0x38210010, 0x4E800420]


class NativeFn(unittest.TestCase):
    def test_thunk(self):
        out = nativefn.transform(function(0x02000000, thunk(0x04EE, 0x4CD4)), lambda a: "f_%08X" % a)
        self.assertIn("MUSTTAIL return f_04EE4CD4(c);", out)
        self.assertNotIn("PPC_IJUMP", out)

    def test_thunk_low_half_is_signed(self):
        out = nativefn.transform(function(0x02000000, thunk(0x0210, 0xF000)), lambda a: "f_%08X" % a)
        self.assertIn("f_020FF000(c)", out)

    def test_unknown_target_stays(self):
        text = function(0x02000000, thunk(0x04EE, 0x4CD4))
        self.assertIs(nativefn.transform(text, lambda a: None), text)

    def test_other_jump_stays(self):
        words = thunk(0x04EE, 0x4CD4)
        words[4] = 0x7D8903A6  # another register goes to ctr
        text = function(0x02000000, words)
        self.assertIs(nativefn.transform(text, lambda a: "f_%08X" % a), text)

    def test_body_needs_the_same_code(self):
        text = function(0x04EE5CB4, [0x38600001, 0x4E800020], "return;")
        self.assertIs(nativefn.transform(text, lambda a: None), text)


if __name__ == "__main__":
    unittest.main()
