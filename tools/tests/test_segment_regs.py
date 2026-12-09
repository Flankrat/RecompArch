"""Tests for how tools/recomp.py makes the segment register instructions (mtsr, mtsrin, mfsr,
mfsrin): in the paging games (needs_mmu) they go through the CPU's segment registers, shared
by every thread (runtime/cpu/cpu.cpp g_cpuSr, pseudo SPR 0x10000 + n through ppc_mtspr /
ppc_mfspr), so a thread started after the game set them translates with them too
(TimeSplitters: Future Perfect); other games make exactly what they made before.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import sys
import types
import unittest

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, TOOLS)
os.environ.setdefault('RECOMP_GAME', 'brawl')
from recomp import FuncGen   # noqa: E402

# the instruction words: mtsr 10,r5 / mfsr r6,10 / mtsrin r5,r7 / mfsrin r6,r7
MTSR = (31 << 26) | (5 << 21) | (10 << 16) | (210 << 1)
MFSR = (31 << 26) | (6 << 21) | (10 << 16) | (595 << 1)
MTSRIN = (31 << 26) | (5 << 21) | (7 << 11) | (242 << 1)
MFSRIN = (31 << 26) | (6 << 21) | (7 << 11) | (659 << 1)


def gen(op, word, mmu):
    """The C++ FuncGen.insn makes for one instruction, with only what that path reads."""
    g = FuncGen.__new__(FuncGen)   # (no function to set up: the instruction alone)
    g.out = []
    g.mmu = mmu
    g.rc = types.SimpleNamespace(probes={}, patches={}, stack_jumps=())
    g.is_code_jump = lambda a, i: False
    i = types.SimpleNamespace(op=op, w=word, rd=6, rs=5, ra=0, rb=7, sr=10, rc=False)
    g.insn(0x80001000, i)
    return '\n'.join(s.strip() for s in g.out)


class SegmentRegisters(unittest.TestCase):
    def test_paging_games_use_the_cpus(self):
        self.assertIn('ppc_mtspr(ctx, base, 0x10000 + 10, ctx.r[5]);', gen('mtsr', MTSR, True))
        self.assertIn('ctx.r[6] = ppc_mfspr(ctx, 0x10000 + 10);', gen('mfsr', MFSR, True))
        self.assertIn('ppc_mtspr(ctx, base, 0x10000 + (ctx.r[7] >> 28), ctx.r[5]);', gen('mtsrin', MTSRIN, True))
        self.assertIn('ctx.r[6] = ppc_mfspr(ctx, 0x10000 + (ctx.r[7] >> 28));', gen('mfsrin', MFSRIN, True))

    def test_other_games_unchanged(self):
        # (what they made before, word for word: the thread's own copy, no flush)
        self.assertIn('ctx.sr[10] = ctx.r[5];', gen('mtsr', MTSR, False))
        self.assertIn('ctx.r[6] = ctx.sr[10];', gen('mfsr', MFSR, False))
        self.assertIn('ctx.sr[ctx.r[7] >> 28] = ctx.r[5];', gen('mtsrin', MTSRIN, False))
        self.assertIn('ctx.r[6] = ctx.sr[ctx.r[7] >> 28];', gen('mfsrin', MFSRIN, False))
        self.assertNotIn('ppc_m', gen('mtsr', MTSR, False))


if __name__ == '__main__':
    unittest.main()
