"""Tests for tools/recomp.py's stack slot forwarding (find_forwards, covering_stores, ldst): a
load from the stack whose bytes the stores just before it wrote with another size (two stw then
lfd: CodeWarrior's int to double; stfd then lwz: double to int) takes its value from the stored
registers, only where the stores provably are the load's; the stores themselves stay. And the
value composed equals what memory would give, bit for bit (a model of the big-endian stack).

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
from ppc import decode         # noqa: E402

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


class FakeDol:
    def __init__(self, words):
        self.words = words

    def read32(self, a):
        return self.words[a]


def func(words, labels=(), **extra):
    """A FuncGen over words at START, with find_forwards run as gen runs it."""
    g = FuncGen.__new__(FuncGen)
    g.dol = FakeDol({START + 4 * k: w for k, w in enumerate(words)})
    g.start, g.end = START, START + 4 * len(words)
    g.labels = set(labels)
    g.ins, g.sw, g.ps, g.caves, g.jt = {}, {}, set(), [], {}
    g.local_rets, g.save_rets, g.cave_returns = set(), [], set()
    g.mmu = False
    g.switches = None
    g.out = []
    g.rc = types.SimpleNamespace(probes={}, patches={}, stack_jumps=(), dyn={})
    g.is_code_jump = lambda a, i: False
    for k, v in extra.items():
        setattr(g, k, v)
    g.fwd = g.find_forwards()
    return g


def at(k):
    return START + 4 * k


def emit(g, k):
    g.out = []
    g.insn(at(k), decode(g.dol.read32(at(k))))
    return '\n'.join(s.strip() for s in g.out)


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
        g = func(DOUBLE_TO_INT)
        self.assertEqual(g.fwd[at(1)][0], 'st')
        self.assertEqual(g.fwd[at(2)], ('ld', 'fwk0_', '(uint32_t)fw0_'))
        # the high word (lwz of the double's first word)
        g = func([fctiwz(0, 1), stfd(0, 8), lwz(3, 8), BLR])
        self.assertEqual(g.fwd[at(2)], ('ld', 'fwk0_', '(uint32_t)(fw0_ >> 32)'))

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
        self.none(INT_TO_DOUBLE, 4, local_rets={at(3)})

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
        self.none(INT_TO_DOUBLE, 4, sw={at(3): [(0, 0)]})
        self.none(INT_TO_DOUBLE, 4, ps={at(3)})

    def test_switch_off(self):
        old, recomp.STACK_FORWARD = recomp.STACK_FORWARD, False
        try:
            self.none(INT_TO_DOUBLE, 4)
        finally:
            recomp.STACK_FORWARD = old


class Emitted(unittest.TestCase):
    def test_int_to_double(self):
        g = func(INT_TO_DOUBLE)
        self.assertEqual(g.fwd_decls(), '\n\tuint64_t fw0_ = 0, fw1_ = 0;   // stack slot forwarding'
                                        '\n\tbool fwk0_ = false, fwk1_ = false;')
        # the stores still store, and keep their value
        self.assertEqual(emit(g, 2), 'ea = ctx.r[1] + 0xC;\nst32n(base, ea, ctx.r[0]);\n'
                                     'fw0_ = ctx.r[0]; fwk0_ = true;   // (stack slot forwarding)')
        self.assertEqual(emit(g, 3), 'ea = ctx.r[1] + 0x8;\nst32n(base, ea, ctx.r[4]);\n'
                                     'fw1_ = ctx.r[4]; fwk1_ = true;   // (stack slot forwarding)')
        self.assertEqual(emit(g, 4), 'ea = ctx.r[1] + 0x8;\nctx.f[1].u64 = (fwk0_ && fwk1_ ? '
                                     '((uint64_t)(uint32_t)fw1_ << 32 | (uint32_t)fw0_) : ld64(base, ea));')

    def test_double_to_int(self):
        g = func(DOUBLE_TO_INT)
        self.assertEqual(emit(g, 1), 'ea = ctx.r[1] + 0x8;\nst64(base, ea, ctx.f[0].u64);\n'
                                     'fw0_ = ctx.f[0].u64; fwk0_ = true;   // (stack slot forwarding)')
        self.assertEqual(emit(g, 2), 'ea = ctx.r[1] + 0xC;\nctx.r[3] = (fwk0_ ? (uint32_t)fw0_ : ld32n(base, ea));')

    def test_paging_game(self):
        g = func(INT_TO_DOUBLE, mmu=True)
        self.assertIn('(((ea >> 28) | 1u) == 9u && fwk0_ && fwk1_ ? ', emit(g, 4))
        self.assertIn(': ppc_mmu_ld64(ctx, base, ea));', emit(g, 4))

    def test_untouched_elsewhere(self):
        g = func([stw(0, 12, a=31), lfd(1, 8), BLR])
        self.assertEqual(emit(g, 1), 'ea = ctx.r[1] + 0x8;\nctx.f[1].u64 = ld64(base, ea);')
        self.assertEqual(func([]).fwd_decls(), '')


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
                # (uint64_t)(uint32_t)fwH_ << 32 | (uint32_t)fwL_, the temporaries holding the
                # registers as uint64_t (upper halves zero: ctx.r is uint32_t)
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
            self.assertEqual(bits & 0xFFFFFFFF, self.memory_lwz(bits, 1))   # (uint32_t)fw_
            self.assertEqual(bits >> 32, self.memory_lwz(bits, 0))          # (uint32_t)(fw_ >> 32)


if __name__ == '__main__':
    unittest.main()
