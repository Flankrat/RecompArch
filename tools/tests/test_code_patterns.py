# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests for the routines found by their code: tools/code_patterns.py (setjmp/longjmp, the
232-byte fiber switch) and tools/recomp.py FuncGen.task_switch_kind (task switches), on
made-up code.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault('RECOMP_GAME', 'brawl')
import code_patterns   # noqa: E402
from recomp import FuncGen   # noqa: E402

BLR, BCTR, NOP = 0x4E800020, 0x4E800420, 0x60000000


def dol_of(words, base=0x80003100):
    """A DOL with one text section holding `words`."""
    head = bytearray(0x100)
    struct.pack_into('>III', head, 0, 0x100, 0, 0)
    struct.pack_into('>I', head, 0x48, base)
    struct.pack_into('>I', head, 0x90, 4 * len(words))
    struct.pack_into('>I', head, 0xE0, base)
    return bytes(head) + struct.pack(f'>{len(words)}I', *words)


def stw(rs, d, ra):
    return (36 << 26) | (rs << 21) | (ra << 16) | (d & 0xFFFF)


def lwz(rd, d, ra):
    return (32 << 26) | (rd << 21) | (ra << 16) | (d & 0xFFFF)


# MSL-style setjmp / longjmp: r1, r2, r13-r31, LR through the buffer in r3
SETJMP = ([0x7C0802A6] + [stw(1, 0, 3), stw(2, 4, 3)] + [stw(r, 8 + 4 * (r - 13), 3) for r in range(13, 32)] +
          [stw(0, 84, 3), 0x38600000, BLR])
LONGJMP = ([lwz(1, 0, 3), lwz(2, 4, 3)] + [lwz(r, 8 + 4 * (r - 13), 3) for r in range(13, 32)] +
           [lwz(5, 84, 3), 0x7CA803A6, 0x7C832378, BLR])


class CodePatternsTest(unittest.TestCase):
    def test_setjmp_pairs(self):
        found = code_patterns.find(dol_of([NOP, BLR] + SETJMP + LONGJMP + SETJMP + LONGJMP))
        base = 0x80003100 + 8
        self.assertEqual(found['GameSetjmp'], base)
        self.assertEqual(found['GameLongjmp'], base + 4 * len(SETJMP))
        self.assertEqual(found['GameSetjmp2'], base + 4 * (len(SETJMP) + len(LONGJMP)))

    def test_os_context_is_not(self):
        # OSSaveContext/OSLoadContext save r1, r13-r31 and LR like setjmp/longjmp, but also the
        # GQRs (mfspr r4,GQR1 = 0x7C91E2A6) and paired singles (psq_st f14,...): never setjmp
        save = SETJMP[:-2] + [0x7C91E2A6, (60 << 26) | (14 << 21) | (3 << 16) | 0x100] + SETJMP[-2:]
        load = LONGJMP[:-1] + [(56 << 26) | (14 << 21) | (3 << 16) | 0x100] + LONGJMP[-1:]
        self.assertEqual(code_patterns.find(dol_of([NOP, BLR] + save + load)), {})

    def test_plain_functions_are_not(self):
        # an ordinary function: frame, a call, epilogue through r0
        fn = [0x9421FFF0, 0x7C0802A6, 0x90010014, 0x48000001, 0x80010014, 0x7C0803A6, 0x38210010, BLR]
        self.assertEqual(code_patterns.find(dol_of(fn * 3)), {})

    def test_fiber_switch(self):
        words = [NOP, BLR] + code_patterns._FIBER_SAVE + code_patterns._FIBER_LOAD + [BLR]
        found = code_patterns.find(dol_of(words))
        self.assertEqual(found['GameFiberSwitch'], 0x80003108)
        self.assertEqual(found['GameFiberJump'], 0x80003108 + 4 * len(code_patterns._FIBER_SAVE))


class TaskSwitchTest(unittest.TestCase):
    def test_kinds(self):
        # Hot Wheels: lwz r1,0(r7); or r1,r31,r1; lwz r5,0(r11); mtlr r5; blr
        hw = [NOP, NOP, NOP, NOP, lwz(1, 0, 7), 0x7C3F0B78, lwz(5, 0, 11), 0x7CA803A6]
        self.assertEqual(FuncGen.task_switch_kind(hw, BLR), 'blr')
        # Pokemon Colosseum: mtlr r5; lwz r1,4(r3); ...; mtctr r5; ...; bctr
        col = [0x7CA803A6, lwz(1, 4, 3), 0x38A00000, 0x38A5FFFF, stw(5, 0, 1), lwz(5, 128, 3), 0x7CA903A6, lwz(3, 12, 3)]
        self.assertEqual(FuncGen.task_switch_kind(col, BCTR), 'bctr')

    def test_not_switches(self):
        # an epilogue: LR through r0, r1 from itself
        epi = [NOP, NOP, NOP, NOP, NOP, lwz(0, 20, 1), 0x7C0803A6, 0x38210010]
        self.assertIsNone(FuncGen.task_switch_kind(epi, BLR))
        # the load is before an earlier blr: another function's
        other = [lwz(1, 0, 7), 0x7CA803A6, BLR, NOP, NOP, NOP, NOP, NOP]
        self.assertIsNone(FuncGen.task_switch_kind(other, BLR))

    def test_context_return(self):
        # Call of Duty 2 (fn_800406A0, every level program): a script thread's stack copied
        # back (bl), then "mr r1,r30", CR and LR from that stack, registers, "addi r1,r1,224",
        # "mr r31,r1", blr: back into the script function that waited
        cod2 = [0x48000839, 0x7FC1F378, 0x81C100D8, 0x7DCFF120, 0x81C100DC, 0x7DC803A6, 0xB9C10000,
                0xE1C10048, 0x382100E0, 0x7C3F0B78]
        self.assertEqual(FuncGen.context_return_kind(cod2, BLR), 'blr')
        # an epilogue with a back chain: LR through r0 before "mr r1,r11"
        epi = [lwz(11, 0, 1), lwz(0, 4, 11), 0x7C0803A6, 0xBBCBFFF8, 0x7D615B78]
        self.assertIsNone(FuncGen.context_return_kind(epi, BLR))
        # r1 set from r11, then LR through r0 from that stack: still an epilogue
        epi2 = [lwz(11, 0, 1), 0x7D615B78, lwz(0, 4, 1), 0x7C0803A6]
        self.assertIsNone(FuncGen.context_return_kind(epi2, BLR))
        # the stack popped again after the switch (lwz r1,0(r1)): an epilogue of the new frame
        popped = [0x7FC1F378, lwz(14, 220, 1), lwz(1, 0, 1), 0x7DC803A6]
        self.assertIsNone(FuncGen.context_return_kind(popped, BLR))
        # the r1 set comes before a branch: another path's
        branched = [0x7FC1F378, lwz(14, 220, 1), 0x48000010, 0x7DC803A6]
        self.assertIsNone(FuncGen.context_return_kind(branched, BLR))


if __name__ == '__main__':
    unittest.main()
