# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests for tools/recomp.py's lowered hardware register accesses (FuncGen.hw_target and the
register constants it is built on): a load or store through a base register the function
built with lis 0xCC00 calls the block's accessor directly (PPC_HW->read32[PPC_HW_PI]...),
only where every way to it gives the register that value, and still checks the address at
run time; everything else (the Wii's 0xCD space, the EFB, the command port, an address not
proven) stays on the generic path.

These tests check which accesses the analysis lowers. What the lowered code does (the same
host call, value and register updates as the generic path) is checked by running recompiled
code, not by comparing the generated text.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import sys
import types
import unittest

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, TOOLS)
os.environ.setdefault('RECOMP_GAME', 'brawl')
import recomp                  # noqa: E402
from recomp import FuncGen     # noqa: E402

START = 0x80001000


# instruction words (D-form: opcode, rD/rS, rA, 16-bit immediate)
def dform(op, d, a, imm):
    return (op << 26) | (d << 21) | (a << 16) | (imm & 0xFFFF)


def lis(d, imm):
    return dform(15, d, 0, imm)


def addi(d, a, imm):
    return dform(14, d, a, imm)


def lwz(d, off, a):
    return dform(32, d, a, off)


def stw(s, off, a):
    return dform(36, s, a, off)


def lhz(d, off, a):
    return dform(40, d, a, off)


def lha(d, off, a):
    return dform(42, d, a, off)


def lhzu(d, off, a):
    return dform(41, d, a, off)


def sth(s, off, a):
    return dform(44, s, a, off)


def andi_(a, s, imm):
    return dform(28, s, a, imm)


def bl(frm, to):
    return (18 << 26) | ((to - frm) & 0x03FFFFFC) | 1


def b(frm, to):
    return (18 << 26) | ((to - frm) & 0x03FFFFFC)


def bne(frm, to):   # bc 4,2,to
    return (16 << 26) | (4 << 21) | (2 << 16) | ((to - frm) & 0xFFFC)


BLR = 0x4E800020


def ori(a, s, imm):
    return dform(24, s, a, imm)


def mtlr(s):
    return 0x7C0803A6 | (s << 21)


class FakeDol:
    def __init__(self, words):
        self.words = words

    def read32(self, a):
        return self.words.get(a)   # (None outside the words: no code there)


def func(words, **settings):
    """A FuncGen over words at START, built the way the generator builds one: a unit (the
    image, is_func, and its settings: switched = game options' words, patch_sites, ...) and
    the function's entry. Every way into the code (its labels) comes from the words
    themselves, as in a real build."""
    unit = types.SimpleNamespace(dol=FakeDol({START + 4 * k: w for k, w in enumerate(words)}),
                                 is_func=lambda a: False, fname=lambda a: f'fn_{a:08X}', **settings)
    return FuncGen(unit, {'start': START, 'end': START + 4 * len(words)})


def at(k):
    return START + 4 * k


def return_point_at(k, reg=5):
    """lis/ori/mtlr rN with rN = at(k): makes at(k) a local routine's return point (a way in
    from outside the function's own branches: R4.8.2's constant return addresses)."""
    return [lis(reg, at(k) >> 16), ori(reg, reg, at(k) & 0xFFFF), mtlr(reg)]


class Blocks(unittest.TestCase):
    def test_gamecube_register_space(self):
        self.assertEqual(recomp.hw_block(0xCC003004), 'PI')
        self.assertEqual(recomp.hw_block(0xCC00500A), 'DSP')
        self.assertEqual(recomp.hw_block(0xCC000000), 'CP')
        self.assertEqual(recomp.hw_block(0xCC001000), 'PE')
        self.assertEqual(recomp.hw_block(0xCC002034), 'VI')
        self.assertEqual(recomp.hw_block(0xCC004010), 'MI')
        self.assertEqual(recomp.hw_block(0xCC006000), 'DI')
        self.assertEqual(recomp.hw_block(0xCC006434), 'SI')
        self.assertEqual(recomp.hw_block(0xCC00680C), 'EXI')
        self.assertEqual(recomp.hw_block(0xCC006C00), 'AI')

    def test_left_generic(self):
        # the command port (its own inline path), the Wii's 0xCD mirror and Hollywood, the
        # EFB, anything else
        for ea in (0xCC008000, 0xCD003004, 0xCD006C00, 0xCD800000, 0xC8001000, 0xCC010000, 0xCC00F000):
            self.assertIsNone(recomp.hw_block(ea), hex(ea))


class Scan(unittest.TestCase):
    def test_rogue_leader_pager(self):
        # 800080D8: lis r3,0xCC00; lwz r5,-20704(r13); lwz r31,0x3004(r3); ...; stw r0,0x3004(r3)
        g = func([lis(3, 0xCC00), lwz(5, -20704, 13), lwz(31, 0x3004, 3), addi(0, 31, 0), stw(0, 0x3004, 3), BLR])
        self.assertEqual(g.hw_target(at(2), 'lwz', 3, 0x3004), ('PI', 0xCC003004))
        self.assertEqual(g.hw_target(at(4), 'stw', 3, 0x3004), ('PI', 0xCC003004))

    def test_through_addi_and_mr(self):
        mr = (31 << 26) | (3 << 21) | (30 << 16) | (3 << 11) | (444 << 1)   # mr r30,r3
        g = func([lis(3, 0xCC00), addi(3, 3, 0x6800), mr, lwz(0, 12, 30), BLR])
        self.assertEqual(g.hw_target(at(3), 'lwz', 30, 12), ('EXI', 0xCC00680C))

    def test_polling_loop(self):
        # lis r3,0xCC00; L: lhz r0,0x500A(r3); andi. r0,r0,0x20; bne L: the label's only other
        # way in is the loop, which keeps r3
        g = func([lis(3, 0xCC00), lhz(0, 0x500A, 3), andi_(0, 0, 0x20), bne(at(3), at(1)), BLR])
        self.assertEqual(g.hw_target(at(1), 'lhz', 3, 0x500A), ('DSP', 0xCC00500A))

    def test_ways_that_disagree(self):
        # one way builds 0xCC00, the other 0xCD00: not known at the join
        g = func([bne(at(0), at(3)), lis(3, 0xCC00), b(at(2), at(4)), lis(3, 0xCD00), lwz(0, 0x3004, 3), BLR])
        self.assertIsNone(g.hw_target(at(4), 'lwz', 3, 0x3004))

    def test_label_from_outside(self):
        # a label the function's own branches don't explain (a local routine's return point):
        # nothing known there
        g = func([lis(3, 0xCC00)] + return_point_at(4) + [lwz(0, 0x3004, 3), BLR])
        self.assertIsNone(g.hw_target(at(4), 'lwz', 3, 0x3004))
        # (the same code with the return point elsewhere, at the blr: lowered)
        g = func([lis(3, 0xCC00)] + return_point_at(5) + [lwz(0, 0x3004, 3), BLR])
        self.assertEqual(g.hw_target(at(4), 'lwz', 3, 0x3004), ('PI', 0xCC003004))

    def test_calls(self):
        # a call loses r3 (volatile) but keeps r31 (the EABI)
        g = func([lis(3, 0xCC00), lis(31, 0xCC00), bl(at(2), 0x80002000), lwz(0, 0x3004, 3), lwz(0, 0x3004, 31), BLR])
        self.assertIsNone(g.hw_target(at(3), 'lwz', 3, 0x3004))
        self.assertEqual(g.hw_target(at(4), 'lwz', 31, 0x3004), ('PI', 0xCC003004))

    def test_redefined(self):
        g = func([lis(3, 0xCC00), lwz(3, 0, 4), lwz(0, 0x3004, 3), BLR])
        self.assertIsNone(g.hw_target(at(2), 'lwz', 3, 0x3004))

    def test_update_form(self):
        # Pokemon XD's VI code: lhzu r4,0x2034(r3) leaves r3 = 0xCC002034, then sth r0,0(r3)
        g = func([lis(3, 0xCC00), lhzu(4, 0x2034, 3), sth(0, 0, 3), BLR])
        self.assertEqual(g.hw_target(at(1), 'lhz', 3, 0x2034), ('VI', 0xCC002034))
        self.assertEqual(g.hw_target(at(2), 'sth', 3, 0), ('VI', 0xCC002034))

    def test_not_lowered(self):
        lbz = dform(34, 0, 4, 0x3004)
        g = func([lis(3, 0xCD00), lwz(0, 0x3004, 3), lis(4, 0xCC00), lbz, lwz(0, 0x3006, 4), lwz(0, 0x8000, 4), BLR])
        self.assertIsNone(g.hw_target(at(1), 'lwz', 3, 0x3004))   # the Wii's 0xCD space
        self.assertIsNone(g.hw_target(at(3), 'lbz', 4, 0x3004))   # a byte: generic
        self.assertIsNone(g.hw_target(at(4), 'lwz', 4, 0x3006))   # unaligned
        self.assertIsNone(g.hw_target(at(5), 'lwz', 4, 0x8000))   # the command port

    def test_game_option_or_patch_site(self):
        words = [lis(3, 0xCC00), lwz(0, 0x3004, 3), BLR]
        self.assertIsNone(func(words, switched={at(1): [(0, 0)]}).hw_target(at(1), 'lwz', 3, 0x3004))
        # (a patch site's next word is a way in: the patched code may come back there)
        self.assertIsNone(func(words, patch_sites={at(0)}).hw_target(at(1), 'lwz', 3, 0x3004))
        self.assertEqual(func(words).hw_target(at(1), 'lwz', 3, 0x3004), ('PI', 0xCC003004))

    def test_switch_off(self):
        g = func([lis(3, 0xCC00), lwz(0, 0x3004, 3), BLR])
        old, recomp.MMIO_LOWER = recomp.MMIO_LOWER, False
        try:
            self.assertIsNone(g.hw_target(at(1), 'lwz', 3, 0x3004))
        finally:
            recomp.MMIO_LOWER = old


if __name__ == '__main__':
    unittest.main()
