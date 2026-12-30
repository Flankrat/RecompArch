# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for the routines found by their code: tools/code_patterns.py (setjmp/longjmp, the
232-byte fiber switch) and tools/recomp.py FuncGen.task_switch_kind (task switches), on
made-up code.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import struct
import sys
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault('RECOMP_GAME', 'brawl')
import code_patterns   # noqa: E402
from code_shape import CodeShape   # noqa: E402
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

    def test_link_is_told_by_what_it_does_to_a_module(self):
        lis_low = 0x3CA08000                                   # lis r5,0x8000
        head = [0x9421FFE0, 0x7C7D1B78] + [NOP] * 60           # a frame; mr r29,r3
        tables = [stw(7, 0x10, 29), stw(5, 0x28, 29)]          # the module's tables become addresses
        name_table = [lis_low, lwz(4, 0x30D0, 5)]              # OSStringTable
        clear_bss = [lwz(5, 0x20, 29), 0x48000101, BLR]        # memset(bss, 0, module->bssSize)
        link = head + tables + name_table + clear_bss
        self.assertEqual(code_patterns.find(dol_of([NOP, BLR] + link)), {'Link': 0x80003108})
        # OSUnlink undoes the same, without the .bss
        unlink = head + tables + name_table + [NOP, 0x48000101, BLR]
        self.assertEqual(code_patterns.find(dol_of([NOP, BLR] + unlink)), {})
        # nor does one that reads another word, writes that one, or calls nothing
        for name, by in ((name_table, [lis_low, lwz(4, 0x30D4, 5)]), (name_table, [lis_low, stw(4, 0x30D0, 5)]),
                         (clear_bss, [lwz(5, 0x20, 29), NOP, BLR])):
            other = [by if part is name else part for part in (tables, name_table, clear_bss)]
            self.assertEqual(code_patterns.find(dol_of([NOP, BLR] + head + sum(other, []))), {})
        # and two that fit are one too many
        self.assertEqual(code_patterns.find(dol_of([NOP, BLR] + link + link)), {})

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
        # (made-up code in the pattern's place, with the first instruction it looks for)
        code = [code_patterns._FIBER_FIRST] + [0x38000000 | i for i in range(1, code_patterns._FIBER.words)]
        with mock.patch.object(code_patterns, '_FIBER', CodeShape.of(code)):
            found = code_patterns.find(dol_of([NOP, code[0], BLR] + code + [BLR]))
            self.assertEqual(found['GameFiberSwitch'], 0x8000310C)
            self.assertEqual(found['GameFiberJump'], 0x8000310C + 4 * code_patterns._FIBER_LOAD_AT)
            code[-1] ^= 1
            self.assertEqual(code_patterns.find(dol_of([NOP, BLR] + code + [BLR])), {})


class TaskSwitchTest(unittest.TestCase):
    def test_kinds(self):
        # as Hot Wheels' ends: r1 from another structure, LR from it too, blr
        self.assertEqual(FuncGen.task_switch_kind([NOP, lwz(1, 0, 9), NOP, lwz(8, 0, 10), 0x7D0803A6], BLR), 'blr')
        # as Pokemon Colosseum's: r1 from another structure, CTR loaded, bctr
        self.assertEqual(FuncGen.task_switch_kind([lwz(1, 8, 4), NOP, lwz(6, 64, 4), 0x7CC903A6, NOP], BCTR), 'bctr')

    def test_not_switches(self):
        # an epilogue: LR through r0, r1 from itself
        epi = [NOP, NOP, NOP, NOP, NOP, lwz(0, 20, 1), 0x7C0803A6, 0x38210010]
        self.assertIsNone(FuncGen.task_switch_kind(epi, BLR))
        # the load is before an earlier blr: another function's
        other = [lwz(1, 0, 7), 0x7CA803A6, BLR, NOP, NOP, NOP, NOP, NOP]
        self.assertIsNone(FuncGen.task_switch_kind(other, BLR))

    def test_context_return(self):
        # as Call of Duty 2's script threads: r1 set from another register (mr r1,r28), LR loaded
        # through that stack (lwz r12; mtlr r12), blr: back into the script function that waited
        cod2 = [NOP, 0x7F81E378, lwz(12, 64, 1), 0x7D8803A6, NOP]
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
