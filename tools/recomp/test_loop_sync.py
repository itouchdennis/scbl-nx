"""leaflocal.transform_nonleaf: what the edges into a loop write back (WWHD_RECOMP_LOOP_SYNC)."""
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import leaflocal  # noqa: E402

START = 0x02000000


def run(stmts):
    addrs = [START + 4 * i for i in range(len(stmts))]
    return leaflocal.transform_nonleaf(stmts, START, addrs, frozenset(), None, None)[1]


class LoopSync(unittest.TestCase):
    # r5 is set, an inner loop at +8 counts r6 without a call, then a call reads the registers from the struct
    NO_CALL = ["c->r[5] = 7u;", "c->r[6] = 0u;", "c->r[6] = c->r[6] + 1u;",
               "if (c->r[6] != 9u) { goto L_02000008; }", "imp_test(c);", "return;"]
    # the same with the call inside the loop
    CALL = ["c->r[5] = 7u;", "c->r[6] = 0u;", "imp_test(c);", "c->r[6] = c->r[6] + 1u;",
            "if (c->r[6] != 9u) { goto L_02000008; }", "return;"]

    def test_loop_without_a_call_is_entered_dirty(self):
        out = run(self.NO_CALL)
        self.assertNotIn("c->r[", out[1])
        # and the call after the loop still gets both registers
        self.assertIn("c->r[5] = r5;", out[4][:out[4].index("imp_test")])
        self.assertIn("c->r[6] = r6;", out[4][:out[4].index("imp_test")])

    def test_loop_with_a_call_writes_back_before_it(self):
        out = run(self.CALL)
        self.assertIn("c->r[5] = r5;", out[1])
        # r5 does not change in the loop: not stored again at the call
        self.assertNotIn("c->r[5] = r5;", out[2][:out[2].index("imp_test")])

    # an outer loop with a call around an inner one with a call: the inner head is reached on every round of the outer
    NESTED = ["c->r[5] = 7u;", "c->r[6] = 0u;", "c->r[7] = 0u;", "imp_test(c);", "c->r[7] = c->r[7] + 1u;",
              "if (c->r[7] != 3u) { goto L_0200000C; }", "c->r[6] = c->r[6] + 1u;",
              "if (c->r[6] != 9u) { goto L_02000008; }", "return;"]

    def test_inner_loop_does_not_write_back_on_every_round(self):
        out = run(self.NESTED)
        self.assertIn("c->r[5] = r5;", out[1])  # entering the outer loop
        self.assertNotIn("c->r[", out[2])       # falling into the inner one
        self.assertIn("c->r[7] = r7;", out[3][:out[3].index("imp_test")])

    def test_switch_back(self):
        leaflocal.LOOP_SYNC_ALL = True
        try:
            self.assertIn("c->r[5] = r5;", run(self.NO_CALL)[1])
        finally:
            leaflocal.LOOP_SYNC_ALL = False


if __name__ == "__main__":
    unittest.main()
