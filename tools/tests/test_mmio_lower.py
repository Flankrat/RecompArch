"""Tests for tools/recomp.py's lowered hardware register accesses (hw_target, hw_consts,
hw_ldst): a load or store through a base register the function built with lis 0xCC00 calls the
block's accessor directly (PPC_HW->read32[PPC_HW_PI]...), only where every way to it gives the
register that value, and still checks the address at run time; everything else (the Wii's 0xCD
space, the EFB, the command port, an address not proven) stays on the generic path.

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
from ppc import decode         # noqa: E402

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


class FakeDol:
    def __init__(self, words):
        self.words = words

    def read32(self, a):
        return self.words[a]


def func(words, labels=(), **extra):
    """A FuncGen over words at START with the labels gen would find (its branch targets),
    ready for hw_target / insn (only what those paths read)."""
    g = FuncGen.__new__(FuncGen)
    g.dol = FakeDol({START + 4 * k: w for k, w in enumerate(words)})
    g.start, g.end = START, START + 4 * len(words)
    g.labels = set(labels)
    g.ins, g.sw, g.ps, g.caves, g.jt = {}, {}, set(), [], {}
    g.local_rets, g.save_rets = set(), []
    g.mmu = False
    g.out = []
    g.rc = types.SimpleNamespace(probes={}, patches={}, stack_jumps=(), dyn={})
    g.is_code_jump = lambda a, i: False
    for k, v in extra.items():
        setattr(g, k, v)
    return g


def at(k):
    return START + 4 * k


def emit(g, k):
    """The C++ for the instruction at index k."""
    g.out = []
    g.insn(at(k), decode(g.dol.read32(at(k))))
    return '\n'.join(s.strip() for s in g.out)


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
        g = func([lis(3, 0xCC00), lhz(0, 0x500A, 3), andi_(0, 0, 0x20), bne(at(3), at(1)), BLR], labels=[at(1)])
        self.assertEqual(g.hw_target(at(1), 'lhz', 3, 0x500A), ('DSP', 0xCC00500A))

    def test_ways_that_disagree(self):
        # one way builds 0xCC00, the other 0xCD00: not known at the join
        g = func([bne(at(0), at(3)), lis(3, 0xCC00), b(at(2), at(4)), lis(3, 0xCD00), lwz(0, 0x3004, 3), BLR],
                 labels=[at(3), at(4)])
        self.assertIsNone(g.hw_target(at(4), 'lwz', 3, 0x3004))

    def test_label_from_outside(self):
        # a label the function's own branches don't explain (a local routine's return point):
        # nothing known there
        g = func([lis(3, 0xCC00), lwz(0, 0x3004, 3), BLR], labels=[at(1)], local_rets={at(1)})
        self.assertIsNone(g.hw_target(at(1), 'lwz', 3, 0x3004))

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
        self.assertIsNone(func(words, sw={at(1): [(0, 0)]}).hw_target(at(1), 'lwz', 3, 0x3004))
        self.assertIsNone(func(words, ps={at(0)}, labels=[at(1)]).hw_target(at(1), 'lwz', 3, 0x3004))

    def test_switch_off(self):
        g = func([lis(3, 0xCC00), lwz(0, 0x3004, 3), BLR])
        old, recomp.MMIO_LOWER = recomp.MMIO_LOWER, False
        try:
            self.assertIsNone(g.hw_target(at(1), 'lwz', 3, 0x3004))
        finally:
            recomp.MMIO_LOWER = old


class Emitted(unittest.TestCase):
    def test_load_and_store(self):
        g = func([lis(3, 0xCC00), lwz(31, 0x3004, 3), stw(31, 0x3004, 3), lha(5, 0x500A, 3), sth(5, 0x500A, 3),
                  lwz(6, 0x3004, 4), BLR])
        self.assertIn('ctx.r[31] = (ea == 0xCC003004u ? PPC_HW->read32[PPC_HW_PI](ea) : ld32(base, ea));', emit(g, 1))
        self.assertIn('if (ea == 0xCC003004u) PPC_HW->write32[PPC_HW_PI](ea, ctx.r[31]); else st32(base, ea, ctx.r[31]);',
                      emit(g, 2))
        self.assertIn('ctx.r[5] = (uint32_t)(int32_t)(int16_t)(ea == 0xCC00500Au ? PPC_HW->read16[PPC_HW_DSP](ea) : '
                      'ld16(base, ea));', emit(g, 3))
        self.assertIn('PPC_HW->write16[PPC_HW_DSP](ea, ctx.r[5]); else st16(base, ea, ctx.r[5]);', emit(g, 4))
        # (a base register not built here: as before)
        self.assertEqual(emit(g, 5), 'ea = ctx.r[4] + 0x3004;\nctx.r[6] = ld32(base, ea);')

    def test_paging_games_fall_back_through_the_mmu(self):
        g = func([lis(3, 0xCC00), lwz(0, 0x3004, 3), BLR], mmu=True)
        self.assertIn('? PPC_HW->read32[PPC_HW_PI](ea) : ppc_mmu_ld32(ctx, base, ea));', emit(g, 1))

    def test_update_form_still_updates(self):
        g = func([lis(3, 0xCC00), lhzu(4, 0x2034, 3), BLR])
        self.assertIn('PPC_HW->read16[PPC_HW_VI](ea)', emit(g, 1))
        self.assertTrue(emit(g, 1).endswith('ctx.r[3] = ea;'))


if __name__ == '__main__':
    unittest.main()
