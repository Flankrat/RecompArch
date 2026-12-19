# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/recomp.py's blr used as a jump (FuncGen.lr_jump_kind, find_lr_jumps and the
code gen() makes for it): a blr whose LR the code before it set to a constant outside the
function or to an argument jumps there (ppc_lr_jump) instead of returning; every real return
(LR put back from the stack or from mflr, a leaf that never touched it, a value the walk can't
follow) stays a plain return. On made-up code shaped like the games' (Wii apploader, Batman
Begins' profiler hooks, Zero Gravity's and Call of Duty 2's epilogues). Also the 'table' kind
(a handler picked from a table with a small masked index: Animal Crossing's NES CPU core, its
memory/I/O read jumps and its main loop's blrl, find_table_calls).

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


def b(frm, to):
    return (18 << 26) | ((to - frm) & 0x03FFFFFC)


def func(words, labels=(), **settings):
    """A FuncGen over words at START, built the way the generator builds one: a unit (the
    image, is_func and its settings such as hot_entries, unwinders_ft) and the function's
    entry. labels: addresses given another way in, by a "b" to each put after the words
    (after the last instruction tested, so it never runs before it)."""
    words = list(words)
    for target in labels:
        words.append(b(at(len(words)), target))
    unit = types.SimpleNamespace(dol=FakeDol({at(k): w for k, w in enumerate(words)}),
                                 is_func=lambda a: False, fname=lambda a: f'fn_{a:08X}', **settings)
    return FuncGen(unit, {'start': START, 'end': at(len(words))})


def kind(words, labels=()):
    """lr_jump_kind of the blr that ends words."""
    dol = FakeDol({at(k): w for k, w in enumerate(words)})
    return FuncGen.lr_jump_kind(dol.read32, START, at(len(words) - 1), set(labels))


def emit(g, k):
    """The C++ gen() makes for the instruction at index k (its lines, stripped, joined by
    spaces)."""
    return ' '.join(s.strip() for s in g.gen().entries[1 + k].splitlines())


class Jumps(unittest.TestCase):
    def test_wii_apploader(self):
        # init/main/close of a Wii apploader: frame, work, then "lis r5,0x8133; subi r5,r5,
        # 0x80; mtlr r5; blr" into the stub its entry copied to 8132FF80 (Metroid Prime Trilogy)
        words = [stwu(1, -8, 1), MFLR_R0, stw(0, 12, 1), addi(3, 0, 0), lis(5, 0x8133), addi(5, 5, -0x80),
                 mtlr(5), BLR]
        self.assertEqual(kind(words), ('const', 0x8132FF80))
        g = func(words)
        self.assertEqual(g.find_lr_jumps(), {at(7): ('const', 0x8132FF80)})
        # (incoming_lr: the LR the function was entered with, where ppc_lr_jump stops)
        self.assertIn('ppc_lr_jump(ctx, base, incoming_lr); return;', emit(g, 7))

    def test_lis_ori(self):
        self.assertEqual(kind([lis(12, 0x8000), ori(12, 12, 0x3100), mtlr(12), BLR]), ('const', 0x80003100))

    def test_argument(self):
        # "mtlr r3; blr" with r3 as the function was called: a jump to the code it was given
        self.assertEqual(kind([mtlr(3), BLR]), ('entry', 3))
        self.assertEqual(kind([mr(31, 4), addi(3, 0, 0), mtlr(31), BLR]), ('entry', 4))
        g = func([mtlr(3), BLR])
        self.assertIn(at(1), g.find_lr_jumps())

    def test_code_jump_wins(self):
        # the SDK's Run() ("sync; isync; mtlr r3; blr"): a code jump's GameStackJump, not this
        g = func([0x7C0004AC, 0x4C00012C, mtlr(3), BLR])
        self.assertEqual(g.find_lr_jumps(), {})
        self.assertEqual(emit(g, 3), 'ovr_GameStackJump(ctx, base); return;')


class Returns(unittest.TestCase):
    def test_leaf(self):
        self.assertIsNone(kind([addi(3, 0, 1), BLR]))
        g = func([addi(3, 0, 1), BLR])
        self.assertEqual(g.find_lr_jumps(), {})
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


BLRL, BLTLR = 0x4E800021, 0x4D800020   # blrl; blr if cr0 LT (bclr 12,0)


def rlwinm(a, s, sh, mb, me):
    return (21 << 26) | (s << 21) | (a << 16) | (sh << 11) | (mb << 6) | (me << 1)


def lbzx(d, a, b):
    return (31 << 26) | (d << 21) | (a << 16) | (b << 11) | (87 << 1)


def lwzux(d, a, b):
    return (31 << 26) | (d << 21) | (a << 16) | (b << 11) | (55 << 1)


def cmpwi(a, imm):
    return dform(11, 0, a, imm)


# Animal Crossing's NES CPU (ksNesInst_load8_abs, 8003B5F4): the operand's address, then its
# 8 KB page's read handler from the table at r29, jumped to with "mtlr r9; blr" (it goes on with
# bctr to the instruction's operation, never back here)
NES_LOAD8_ABS = [addi(7, 17, -1), rlwinm(8, 7, 21, 27, 29), lwzx(9, 27, 8), lbzx(8, 9, 7),
                 rlwinm(26, 8, 29, 27, 29), rlwinm(8, 8, 8, 0, 23), lwzx(9, 29, 26), (31 << 26) | (4 << 21) | (3 << 16)
                 | (8 << 11) | (444 << 1), mtlr(9), BLR]   # (the word before mtlr: or r3,r4,r8)
# ksNesLoadIO (8003BE64): an I/O register's own read handler from a 64-entry table, on a condition
NES_LOAD_IO = [addi(8, 29, 32), rlwinm(7, 3, 2, 24, 29), lwzx(0, 8, 7), cmpwi(3, 0x4018), MTLR_R0, BLTLR,
               cmpwi(3, 0x4034), 0x4080008C]   # (then "bge 8003BF0C", as in the game)
# ksNesMainLoop2 (8003ADAC): the opcode's 16-byte entry (handler, length/cycles, operation),
# its addressing handler called with blrl; frameless, it runs on into the next function
MTCTR_R9 = 0x7D2903A6
NES_MAIN_LOOP = [lbzx(12, 7, 17), rlwinm(7, 12, 4, 0, 27), lwzux(8, 7, 30), lwz(9, 8, 7), mtlr(8), MTCTR_R9,
                 BLRL, cmpwi(25, 0)]


class TableJumps(unittest.TestCase):
    """'table': a handler picked from a table with a small masked index (Animal Crossing's NES
    core) jumps there; the same loads without such an index stay 'load' (never a jump)."""

    def test_nes_read_handler(self):
        self.assertEqual(kind(NES_LOAD8_ABS), ('table', 29, 26))
        g = func(NES_LOAD8_ABS)
        self.assertEqual(g.find_lr_jumps(), {at(9): ('table', 29, 26)})
        self.assertEqual(emit(g, 9), 'ppc_lr_jump(ctx, base, incoming_lr); return;')

    def test_conditional_table_jump(self):
        # bltlr through the I/O handler table: the jump when cr0 LT holds, else on to the next
        g = func(NES_LOAD_IO)
        self.assertEqual(FuncGen.lr_jump_kind(g.unit.dol.read32, START, at(5)), ('table', 8, 7))
        self.assertEqual(set(g.find_lr_jumps()), {at(5)})
        out = emit(g, 5)
        self.assertTrue(out.startswith('if (ctx.cr[0]) { ppc_lr_jump(ctx, base, incoming_lr); return; }'), out)
        # (falls through when the condition fails: a function ending with that bltlr goes on
        # to the next address, where a plain blr's ends)
        tail = func(NES_LOAD_IO[:6]).gen().entries[-1]
        self.assertIn(f'PPC_CALL_INDIRECT(0x{at(6):08X}u);', tail)
        self.assertEqual(func(NES_LOAD8_ABS).gen().entries[-1], '')

    def test_conditional_only_takes_tables(self):
        # a conditional blr after a constant or an argument isn't taken (only tables are)
        g = func([lis(5, 0x8133), addi(5, 5, -0x80), mtlr(5), cmpwi(3, 0), BLTLR, BLR])
        self.assertIsNone(FuncGen.lr_jump_kind(g.unit.dol.read32, START, at(4)))
        g = func([mtlr(3), BLTLR, addi(3, 0, 0)])
        self.assertEqual(g.find_lr_jumps(), {})
        self.assertEqual(emit(g, 1), 'if (ctx.cr[0]) { return; }')

    def test_unmasked_index_is_a_load(self):
        # the index made some other way (an add, a wide rlwinm of a word) or the low bits not
        # cleared: an ordinary load, still a return
        for idx in (addi(26, 26, 28), rlwinm(26, 8, 2, 0, 29), rlwinm(26, 8, 29, 27, 31)):
            words = [idx, lwzx(9, 29, 26), mtlr(9), BLR]
            self.assertEqual(kind(words)[0], 'load', hex(idx))
            self.assertEqual(func(words).find_lr_jumps(), {})

    def test_byte_index(self):
        # a byte times 16 (the opcode table): bounded by the byte load; a word times 16 isn't
        self.assertEqual(kind([lbzx(12, 7, 17), rlwinm(7, 12, 4, 0, 27), lwzux(8, 7, 30), mtlr(8), BLR]),
                         ('table', 30, 7))
        # (None: a return, as before this kind; never a jump)
        self.assertIsNone(kind([lwz(12, 0, 7), rlwinm(7, 12, 4, 0, 27), lwzux(8, 7, 30), mtlr(8), BLR]))
        # (a byte shifted past 16 bits isn't small any more)
        self.assertEqual(kind([lbzx(12, 7, 17), rlwinm(7, 12, 12, 0, 19), lwzx(8, 30, 7), mtlr(8), BLR])[0], 'load')

    def test_stack_table_stays_return(self):
        # a masked index into the stack (r1, or a register made from r1): never a jump
        self.assertIsNone(kind([rlwinm(26, 8, 29, 27, 29), lwzx(0, 1, 26), MTLR_R0, BLR]))
        self.assertIsNone(kind([addi(29, 1, 64), rlwinm(26, 8, 29, 27, 29), lwzx(0, 29, 26), MTLR_R0, BLR]))

    def test_index_from_another_way_in(self):
        # a branch target between the rlwinm and the load: the index may be anything
        words = [rlwinm(26, 8, 29, 27, 29), lwzx(9, 29, 26), mtlr(9), BLR]
        self.assertIsNone(kind(words, labels={at(1)}))
        self.assertEqual(func(words, labels={at(1)}).find_lr_jumps(), {})

    def test_epilogue_unchanged(self):
        # the common epilogue stays a plain return, byte for byte
        words = [stwu(1, -16, 1), MFLR_R0, stw(0, 20, 1), bl(at(3), 0x80000000), lwz(0, 20, 1), MTLR_R0,
                 addi(1, 1, 16), BLR]
        g = func(words)
        self.assertEqual(g.find_lr_jumps(), {})
        self.assertEqual(emit(g, 7), 'return;')


class TableCalls(unittest.TestCase):
    """find_table_calls: a blrl through a handler table in a function that can return past its
    caller returns too when the callee comes back with another LR."""

    def test_nes_main_loop(self):
        g = func(NES_MAIN_LOOP, unwinders_ft={START})
        self.assertEqual(g.find_table_calls(), {at(6)})
        nxt = f'0x{at(7):08X}u'
        self.assertEqual(emit(g, 6), f'{{ const uint32_t target = ctx.lr & ~3u; ctx.lr = {nxt}; '
                         f'PPC_CALL_INDIRECT(target); if (ctx.lr != {nxt}) return; }}')

    def test_plain_blrl_unchanged(self):
        # the same call in an ordinary function, or an ordinary call (a pointer from an
        # object) in an unwinder: the call as before
        plain = (f'{{ const uint32_t target = ctx.lr & ~3u; ctx.lr = 0x{at(7):08X}u; '
                 'PPC_CALL_INDIRECT(target); }')
        g = func(NES_MAIN_LOOP)
        self.assertEqual(g.find_table_calls(), set())
        self.assertEqual(emit(g, 6), plain)
        words = [lwz(12, 8, 22), addi(3, 0, 0), mtlr(12), lwz(4, 0, 13), addi(5, 0, 0), addi(6, 0, 0), BLRL,
                 cmpwi(3, 0)]
        g = func(words, unwinders_ft={START})
        self.assertEqual(g.find_table_calls(), set())
        self.assertEqual(emit(g, 6), plain)

    def test_unwinders_fall_through(self):
        # a frameless function running into the next one, which pops a frame and returns: an
        # unwinder only when fall-through counts
        from recomp import find_unwinders
        words = [addi(3, 0, 0), cmpwi(3, 0), addi(1, 1, 16), BLR]
        funcs = [{'start': at(0), 'end': at(2)}, {'start': at(2), 'end': at(4)}]
        dol = FakeDol({at(k): w for k, w in enumerate(words)})
        self.assertEqual(find_unwinders(dol, funcs), {at(2)})
        self.assertEqual(find_unwinders(dol, funcs, fall_through=True), {at(0), at(2)})
        # a function ending with a jump doesn't run into the next one
        dol.words[at(1)] = 0x48000000 | 0x10   # b +0x10
        self.assertEqual(find_unwinders(dol, funcs, fall_through=True), {at(2)})


if __name__ == '__main__':
    unittest.main()
