# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/recomp.py's stack slot forwarding (FuncGen.find_forwards and the code gen()
makes from it): a load from the stack whose bytes the stores just before it wrote with another
size (two stw then lfd: CodeWarrior's int to double; stfd then lwz: double to int) takes its
value from the stored registers, only where the stores provably are the load's; the stores
themselves stay. And the value composed equals what memory would give, bit for bit (a model
of the big-endian stack).

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import random
import struct
import sys
import types
import unittest

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, TOOLS)
os.environ.setdefault('RECOMP_GAME', 'brawl')
import recomp                  # noqa: E402
from recomp import FuncGen     # noqa: E402

START = 0x80001000


def dform(op, d, a, imm):
    return (op << 26) | (d << 21) | (a << 16) | (imm & 0xFFFF)


def lis(d, imm):
    return dform(15, d, 0, imm)


def xoris(a, s, imm):
    return dform(27, s, a, imm)


def stw(s, off, a=1):
    return dform(36, s, a, off)


def stwu(s, off, a=1):
    return dform(37, s, a, off)


def stb(s, off, a=1):
    return dform(38, s, a, off)


def lwz(d, off, a=1):
    return dform(32, d, a, off)


def lfd(d, off, a=1):
    return dform(50, d, a, off)


def stfd(s, off, a=1):
    return dform(54, s, a, off)


def addi(d, a, imm):
    return dform(14, d, a, imm)


def fsub(d, a, b):
    return (63 << 26) | (d << 21) | (a << 16) | (b << 11) | (20 << 1)


def fctiwz(d, b):
    return (63 << 26) | (d << 21) | (b << 11) | (15 << 1)


def bl(frm, to):
    return (18 << 26) | ((to - frm) & 0x03FFFFFC) | 1


STWX = (31 << 26) | (0 << 21) | (3 << 16) | (4 << 11) | (151 << 1)   # stwx r0,r3,r4
BLR = 0x4E800020


def ori(a, s, imm):
    return dform(24, s, a, imm)


def mtlr(s):
    return 0x7C0803A6 | (s << 21)


def b(frm, to):
    return (18 << 26) | ((to - frm) & 0x03FFFFFC)


class FakeDol:
    def __init__(self, words):
        self.words = words

    def read32(self, a):
        return self.words.get(a)   # (None outside the words: no code there)


def func(words, labels=(), return_points=(), **settings):
    """A FuncGen over words at START, built the way the generator builds one (a unit: the
    image, is_func and its settings such as switched, patch_sites, mmu; and the function's
    entry), with g.fwd = its find_forwards(). labels: addresses given another way in, by a
    "b" to each put after the words; return_points: addresses made a local routine's return
    point, by "lis/ori/mtlr r5" put after the words (R4.8.2's constant return addresses).
    The added words come after the last blr, so they never run before the code tested."""
    words = list(words)
    for target in labels:
        words.append(b(at(len(words)), target))
    for target in return_points:
        words += [lis(5, target >> 16), ori(5, 5, target & 0xFFFF), mtlr(5)]
    unit = types.SimpleNamespace(dol=FakeDol({START + 4 * k: w for k, w in enumerate(words)}),
                                 is_func=lambda a: False, fname=lambda a: f'fn_{a:08X}', **settings)
    g = FuncGen(unit, {'start': START, 'end': START + 4 * len(words)})
    g.fwd = g.find_forwards()
    return g


def at(k):
    return START + 4 * k


def emit(g, k):
    """The C++ gen() makes for the instruction at index k (its lines, stripped)."""
    entry = g.gen().entries[1 + k]
    return '\n'.join(s.strip() for s in entry.splitlines())


def declarations(g):
    """The prologue's stack slot forwarding variables (gen's first entry)."""
    return [s.strip() for s in g.gen().entries[0].splitlines() if 'slot_' in s]


# the int to double idiom (signed): xoris r0,r3,0x8000; lis r4,0x4330; stw r0,12(r1); stw r4,8(r1);
# lfd f1,8(r1); fsub f1,f1,f2
INT_TO_DOUBLE = [xoris(0, 3, 0x8000), lis(4, 0x4330), stw(0, 12), stw(4, 8), lfd(1, 8), fsub(1, 1, 2), BLR]
# double to int: fctiwz f0,f1; stfd f0,8(r1); lwz r3,12(r1)
DOUBLE_TO_INT = [fctiwz(0, 1), stfd(0, 8), lwz(3, 12), BLR]


class Found(unittest.TestCase):
    def test_int_to_double(self):
        g = func(INT_TO_DOUBLE)
        self.assertEqual(g.fwd[at(2)][0], 'st')
        self.assertEqual(g.fwd[at(3)][0], 'st')
        self.assertEqual(g.fwd[at(4)][0], 'ld')

    def test_order_and_interleaving(self):
        # high word first, other instructions and a store to another slot between
        g = func([lis(4, 0x4330), stw(4, 0x270), addi(5, 5, 1), stw(6, 0x10), stw(0, 0x274), lfd(0, 0x270), BLR])
        self.assertEqual(g.fwd[at(5)][0], 'ld')
        self.assertNotIn(at(3), g.fwd)   # (the other slot's store: nothing to keep)

    def test_double_to_int(self):
        # (roles: ('ld', 'word', ((slot, part),)): the load takes one part of slot 0's double)
        g = func(DOUBLE_TO_INT)
        self.assertEqual(g.fwd[at(1)][0], 'st')
        self.assertEqual(g.fwd[at(2)], ('ld', 'word', ((0, 'low'),)))   # lwz of the second word
        self.assertIn('ctx.r[3] = (uint32_t)slot_value_0;', emit(g, 2))
        # the high word (lwz of the double's first word)
        g = func([fctiwz(0, 1), stfd(0, 8), lwz(3, 8), BLR])
        self.assertEqual(g.fwd[at(2)], ('ld', 'word', ((0, 'high'),)))
        self.assertIn('ctx.r[3] = (uint32_t)(slot_value_0 >> 32);', emit(g, 2))

    def test_latest_store_wins(self):
        # an earlier store to the same word, then the stores the load reads
        g = func([stw(7, 12), stw(0, 12), stw(4, 8), lfd(1, 8), BLR])
        self.assertNotIn(at(0), g.fwd)
        self.assertEqual(g.fwd[at(3)][0], 'ld')


class NotFound(unittest.TestCase):
    def none(self, words, k, **extra):
        self.assertNotIn(at(k), func(words, **extra).fwd)

    def test_label_between(self):
        self.none(INT_TO_DOUBLE, 4, labels=[at(3)])
        self.none(INT_TO_DOUBLE, 4, labels=[at(4)])        # (the load itself: a way in)
        self.none(INT_TO_DOUBLE, 4, return_points=[at(3)])   # (a local routine's return point)
        self.assertIn(at(4), func(INT_TO_DOUBLE, return_points=[at(5)]).fwd)   # (one after it: fine)

    def test_label_at_first_store_is_fine(self):
        self.assertIn(at(4), func(INT_TO_DOUBLE, labels=[at(2)]).fwd)

    def test_store_through_another_register(self):
        self.none([stw(0, 12), stw(4, 8), stw(5, 0, a=3), lfd(1, 8), BLR], 3)
        self.none([stw(0, 12), stw(4, 8), STWX, lfd(1, 8), BLR], 3)

    def test_partial_overwrite(self):
        self.none([stw(0, 12), stw(4, 8), stb(5, 9), lfd(1, 8), BLR], 3)

    def test_r1_changes(self):
        self.none([stw(0, 12), stw(4, 8), addi(1, 1, -16), lfd(1, 8), BLR], 3)
        self.none([stw(0, 12), stw(4, 8), stwu(1, -16), lfd(1, 8), BLR], 3)

    def test_call_between(self):
        self.none([stw(0, 12), stw(4, 8), bl(at(2), 0x80002000), lfd(1, 8), BLR], 3)

    def test_only_one_word_stored_here(self):
        self.none([stw(4, 8), lfd(1, 8), BLR], 1)

    def test_same_size(self):
        # stfd then lfd, stw then lwz: the host forwards those itself
        self.none([stfd(0, 8), lfd(1, 8), BLR], 1)
        self.none([stw(0, 8), lwz(3, 8), BLR], 1)

    def test_other_base(self):
        self.none([stw(0, 12, a=31), stw(4, 8, a=31), lfd(1, 8, a=31), BLR], 2)

    def test_patch_site_or_option(self):
        self.none(INT_TO_DOUBLE, 4, switched={at(3): [(0, 0)]})
        self.none(INT_TO_DOUBLE, 4, patch_sites={at(3)})

    def test_switch_off(self):
        old, recomp.STACK_FORWARD = recomp.STACK_FORWARD, False
        try:
            self.none(INT_TO_DOUBLE, 4)
        finally:
            recomp.STACK_FORWARD = old


class Emitted(unittest.TestCase):
    def test_int_to_double(self):
        g = func(INT_TO_DOUBLE)
        # slot 0 is the high word (stw r4,8(r1)), slot 1 the low word (stw r0,12(r1))
        self.assertEqual(declarations(g), ['uint64_t slot_value_0 = 0; bool slot_ready_0 = false;',
                                           'uint64_t slot_value_1 = 0; bool slot_ready_1 = false;'])
        # the stores still store, and keep their value
        self.assertEqual(emit(g, 2), 'ea = ctx.r[1] + 0xCu;\nst32n(base, ea, ctx.r[0]);\n'
                                     'slot_value_1 = ctx.r[0]; slot_ready_1 = true;')
        self.assertEqual(emit(g, 3), 'ea = ctx.r[1] + 0x8u;\nst32n(base, ea, ctx.r[4]);\n'
                                     'slot_value_0 = ctx.r[4]; slot_ready_0 = true;')
        # the load: high word << 32 | low word when both stores ran, else memory
        self.assertEqual(emit(g, 4), 'ea = ctx.r[1] + 0x8u;\nif (slot_ready_0 && slot_ready_1) ctx.f[1].u64 = '
                                     '(slot_value_0 << 32) | (uint32_t)slot_value_1;\n'
                                     'else ctx.f[1].u64 = ld64(base, ea);')

    def test_double_to_int(self):
        g = func(DOUBLE_TO_INT)
        self.assertEqual(emit(g, 1), 'ea = ctx.r[1] + 0x8u;\nst64(base, ea, ctx.f[0].u64);\n'
                                     'slot_value_0 = ctx.f[0].u64; slot_ready_0 = true;')
        self.assertEqual(emit(g, 2), 'ea = ctx.r[1] + 0xCu;\nif (slot_ready_0) ctx.r[3] = (uint32_t)slot_value_0;\n'
                                     'else ctx.r[3] = ld32n(base, ea);')

    def test_paging_game(self):
        # only where the stack address is its own translation (MEM1/MEM2 cached: 0x8/0x9),
        # else the page-table load
        g = func(INT_TO_DOUBLE, mmu=True)
        self.assertIn('if (slot_ready_0 && slot_ready_1 && (ea >> 28 == 8u || ea >> 28 == 9u)) ', emit(g, 4))
        self.assertIn('else ctx.f[1].u64 = ppc_mmu_ld64(ctx, base, ea);', emit(g, 4))

    def test_untouched_elsewhere(self):
        g = func([stw(0, 12, a=31), lfd(1, 8), BLR])
        self.assertEqual(emit(g, 1), 'ea = ctx.r[1] + 0x8u;\nctx.f[1].u64 = ld64(base, ea);')
        self.assertEqual(declarations(g), [])
        self.assertEqual(declarations(func([])), [])


class Equivalence(unittest.TestCase):
    """The composed values equal what the stack's bytes give: the guest stack modelled as the
    host's memory (big-endian words, st32n/st64 then ld64/ld32n), against the C++ expressions'
    arithmetic, for random values and the conversion constants."""

    @staticmethod
    def memory_lfd(hi, lo):
        mem = bytearray(8)
        struct.pack_into('>I', mem, 0, hi)   # stw rH,off(r1)
        struct.pack_into('>I', mem, 4, lo)   # stw rL,off+4(r1)
        return struct.unpack_from('>Q', mem, 0)[0]   # lfd: ld64

    @staticmethod
    def memory_lwz(bits, word):
        mem = struct.pack('>Q', bits)   # stfd
        return struct.unpack_from('>I', mem, 4 * word)[0]   # lwz off / off+4

    def test_int_to_double(self):
        rnd = random.Random(1)
        vals = [0, 1, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF] + [rnd.getrandbits(32) for _ in range(2000)]
        for x in vals:
            for hi in (0x43300000, rnd.getrandbits(32)):
                lo = x ^ 0x80000000
                # (slot_value_H << 32) | (uint32_t)slot_value_L, the slots holding the stored
                # registers as uint64_t (upper halves zero: ctx.r is uint32_t, and a 'pair'
                # load's slots are always two stw's)
                composed = ((hi & 0xFFFFFFFF) << 32 | (lo & 0xFFFFFFFF)) & 0xFFFFFFFFFFFFFFFF
                self.assertEqual(composed, self.memory_lfd(hi, lo))
                if hi == 0x43300000:
                    # and the result the game computes: the signed int, exactly
                    d = struct.unpack('>d', struct.pack('>Q', composed))[0]
                    self.assertEqual(d - 4503601774854144.0, float(struct.unpack('>i', struct.pack('>I', x))[0]))

    def test_double_to_int(self):
        rnd = random.Random(2)
        for _ in range(2000):
            bits = rnd.getrandbits(64)
            self.assertEqual(bits & 0xFFFFFFFF, self.memory_lwz(bits, 1))   # (uint32_t)slot_value_N
            self.assertEqual(bits >> 32, self.memory_lwz(bits, 0))          # (uint32_t)(slot_value_N >> 32)


if __name__ == '__main__':
    unittest.main()
