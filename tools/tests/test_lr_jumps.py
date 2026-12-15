"""Tests for tools/recomp.py's blr used as a jump (FuncGen.lr_jump_kind, find_lr_jumps and the
code insn emits for it): a blr whose LR the code before it set to a constant outside the
function or to an argument jumps there (ppc_lr_jump) instead of returning; every real return
(LR put back from the stack or from mflr, a leaf that never touched it, a value the walk can't
follow) stays a plain return. On made-up code shaped like the games' (Wii apploader, Batman
Begins' profiler hooks, Zero Gravity's and Call of Duty 2's epilogues).

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import sys
import types
import unittest

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, TOOLS)
os.environ.setdefault('RECOMP_GAME', 'brawl')
from recomp import FuncGen     # noqa: E402
from ppc import decode         # noqa: E402

START = 0x80001000
BLR = 0x4E800020
MFLR_R0, MTLR_R0 = 0x7C0802A6, 0x7C0803A6


def dform(op, d, a, imm):
    return (op << 26) | (d << 21) | (a << 16) | (imm & 0xFFFF)


def lis(d, imm):
    return dform(15, d, 0, imm)


def addi(d, a, imm):
    return dform(14, d, a, imm)


def ori(a, s, imm):
    return dform(24, s, a, imm)


def lwz(d, off, a):
    return dform(32, d, a, off)


def stw(s, off, a):
    return dform(36, s, a, off)


def stwu(s, off, a):
    return dform(37, s, a, off)


def mtlr(s):
    return 0x7C0803A6 | (s << 21)


def mflr(d):
    return 0x7C0802A6 | (d << 21)


def mr(a, s):
    return (31 << 26) | (s << 21) | (a << 16) | (s << 11) | (444 << 1)


def lwzx(d, a, b):
    return (31 << 26) | (d << 21) | (a << 16) | (b << 11) | (23 << 1)


def bl(frm, to):
    return (18 << 26) | ((to - frm) & 0x03FFFFFC) | 1


def at(k):
    return START + 4 * k


class FakeDol:
    def __init__(self, words):
        self.words = words

    def read32(self, a):
        return self.words.get(a)


def func(words, labels=(), code_jump=False, **rc):
    """A FuncGen over words at START, with the labels gen would find, ready for find_lr_jumps
    and insn (only what those paths read)."""
    g = FuncGen.__new__(FuncGen)
    g.dol = FakeDol({at(k): w for k, w in enumerate(words)})
    g.start, g.end = START, at(len(words))
    g.labels = set(labels)
    g.ins, g.sw, g.ps, g.caves, g.jt = {}, {}, set(), [], {}
    g.local_rets, g.save_rets, g.cave_returns = set(), [], set()
    g.mmu = False
    g.out = []
    g.rc = types.SimpleNamespace(probes={}, patches={}, stack_jumps=(), dyn={}, **rc)
    g.is_code_jump = lambda a, i: code_jump
    return g


def kind(words, labels=()):
    """lr_jump_kind of the blr that ends words."""
    g = func(words, labels)
    return FuncGen.lr_jump_kind(g.dol.read32, START, at(len(words) - 1), set(labels))


def emit(g, k):
    """The C++ for the instruction at index k."""
    g.out = []
    g.insn(at(k), decode(g.dol.read32(at(k))))
    return '\n'.join(s.strip() for s in g.out)


class Jumps(unittest.TestCase):
    def test_wii_apploader(self):
        # init/main/close of a Wii apploader: frame, work, then "lis r5,0x8133; subi r5,r5,
        # 0x80; mtlr r5; blr" into the stub its entry copied to 8132FF80 (Metroid Prime Trilogy)
        words = [stwu(1, -8, 1), MFLR_R0, stw(0, 12, 1), addi(3, 0, 0), lis(5, 0x8133), addi(5, 5, -0x80),
                 mtlr(5), BLR]
        self.assertEqual(kind(words), ('const', 0x8132FF80))
        g = func(words)
        g.lr_jumps = g.find_lr_jumps()
        self.assertEqual(g.lr_jumps, {at(7): ('const', 0x8132FF80)})
        self.assertIn('ppc_lr_jump(ctx, base, entry_lr_); return;', emit(g, 7))

    def test_lis_ori(self):
        self.assertEqual(kind([lis(12, 0x8000), ori(12, 12, 0x3100), mtlr(12), BLR]), ('const', 0x80003100))

    def test_argument(self):
        # "mtlr r3; blr" with r3 as the function was called: a jump to the code it was given
        self.assertEqual(kind([mtlr(3), BLR]), ('entry', 3))
        self.assertEqual(kind([mr(31, 4), addi(3, 0, 0), mtlr(31), BLR]), ('entry', 4))
        g = func([mtlr(3), BLR])
        g.lr_jumps = g.find_lr_jumps()
        self.assertIn(at(1), g.lr_jumps)

    def test_code_jump_wins(self):
        # the SDK's Run() ("sync; isync; mtlr r3; blr"): is_code_jump's GameStackJump, not this
        g = func([0x7C0004AC, 0x4C00012C, mtlr(3), BLR], code_jump=True)
        self.assertEqual(g.find_lr_jumps(), {})


class Returns(unittest.TestCase):
    def test_leaf(self):
        self.assertIsNone(kind([addi(3, 0, 1), BLR]))
        g = func([addi(3, 0, 1), BLR])
        g.lr_jumps = g.find_lr_jumps()
        self.assertEqual(emit(g, 1), 'return;')

    def test_epilogue(self):
        # lwz r0,20(r1); mtlr r0; addi r1,r1,16; blr
        self.assertIsNone(kind([stwu(1, -16, 1), MFLR_R0, stw(0, 20, 1), bl(at(3), 0x80000000), lwz(0, 20, 1),
                                MTLR_R0, addi(1, 1, 16), BLR]))

    def test_mflr_pair_around_calls(self):
        # the multi pack loader's 813001CC: "mflr r31; bl; bl; mtlr r31; blr", a real return
        self.assertIsNone(kind([mflr(31), bl(at(1), 0x80000000), bl(at(2), 0x80000000), mtlr(31), BLR]))
        # and with no call in between
        self.assertIsNone(kind([mflr(5), addi(3, 0, 0), mtlr(5), BLR]))

    def test_big_frame_back_chain(self):
        # "lwz r11,0(r1); lwz r0,4(r11); mtlr r0; mr r1,r11; blr"
        self.assertIsNone(kind([lwz(11, 0, 1), lwz(0, 4, 11), MTLR_R0, mr(1, 11), BLR]))
        # Zero Gravity (8011F28C): a psq_lx between the back chain load and the LR load
        psq_lx = (4 << 26) | (31 << 21) | (10 << 16) | (0 << 11) | (6 << 1)
        self.assertIsNone(kind([lwz(10, 0, 1), addi(0, 0, -8), psq_lx, lwz(0, 4, 10), MTLR_R0, mr(1, 10), BLR]))

    def test_loads_are_not_jumps(self):
        # Batman Begins' profiler exit hook (802C8CF8): LR popped from a stack of its own (a
        # return), and Call of Duty 2's _restfpr (r11 from its caller): loads, never compiled
        # as jumps
        batman = [lis(11, 0x802D), addi(11, 11, -29536), lwz(10, 24, 11), addi(10, 10, -4), stw(10, 24, 11),
                  addi(10, 10, 28), lwzx(12, 10, 11), mtlr(12), BLR]
        self.assertEqual(kind(batman)[0], 'load')
        restfpr = [lwz(0, 4, 11), MTLR_R0, mr(1, 11), BLR]
        self.assertEqual(kind(restfpr), ('load', 11, 4))
        for words in (batman, restfpr):
            self.assertEqual(func(words).find_lr_jumps(), {})

    def test_split_tail(self):
        # a function analysed from the middle of another: "mtlr r0; addi r1,r1,16; blr" (Sonic
        # Heroes): r0 there is the saved LR from before the start
        self.assertIsNone(kind([MTLR_R0, addi(1, 1, 16), BLR]))

    def test_another_way_in(self):
        # a branch target between the constant and the blr: another path may set LR otherwise
        words = [lis(5, 0x8133), addi(5, 5, -0x80), mtlr(5), BLR]
        self.assertIsNone(kind(words, labels={at(2)}))
        self.assertIsNone(kind(words, labels={at(3)}))
        # a hot_entry piece entered there (hot_entries) is a way in too
        g = func(words, hot_entries={at(2)})
        self.assertEqual(g.find_lr_jumps(), {})

    def test_call_after_mtlr(self):
        self.assertIsNone(kind([lis(5, 0x8133), mtlr(5), bl(at(2), 0x80000000), BLR]))

    def test_local_routine(self):
        # LR set to an address in the function itself: find_local_routines' return point
        words = [lis(31, 0x8000), addi(31, 31, 0x1010), mtlr(31), BLR, addi(3, 0, 0), BLR]
        self.assertEqual(kind(words[:4]), ('const', at(4)))
        self.assertEqual(func(words).find_lr_jumps(), {})

    def test_r1_from_elsewhere(self):
        # a longjmp: r1 loaded through another register (task switches and longjmp have rules
        # of their own)
        self.assertIsNone(kind([lis(5, 0x8000), lwz(1, 4, 3), mtlr(5), BLR]))

    def test_gpr_written(self):
        self.assertTrue(FuncGen.gpr_written(lwz(5, 0, 3), 5))
        self.assertFalse(FuncGen.gpr_written(stw(5, 0, 3), 5))
        self.assertTrue(FuncGen.gpr_written(stwu(1, -16, 1), 1))
        self.assertFalse(FuncGen.gpr_written(mr(3, 5), 5))     # (rS of an or is read)
        self.assertTrue(FuncGen.gpr_written(mr(3, 5), 3))
        self.assertTrue(FuncGen.gpr_written(dform(46, 28, 1, 8), 30))   # lmw r28: r28-r31
        self.assertFalse(FuncGen.gpr_written(MTLR_R0, 0))


if __name__ == '__main__':
    unittest.main()
