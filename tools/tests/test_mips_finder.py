# SPDX-License-Identifier: GPL-3.0-or-later
"""Finding the code in a program (tools/mips/flow.py) comes to an end, and soon, whatever the program's
data looks like. Building a game would otherwise stand still without a word.

  python -m unittest discover -s tools/tests -p test_mips_finder.py
"""
import collections
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from mips import flow, isa          # noqa: E402

BASE = 0x80010000
NOP, NO_INSTRUCTION = 0, 0xFFFFFFFF
JR_V0, JR_RA = 2 << 21 | 8, 31 << 21 | 8
FRAME = 0x27BDFFE0                  # addiu sp, sp, -32


class Counted(flow.Program):
    """Gives up after far more rounds than any program here needs, and counts what is asked."""

    def __init__(self, *words):
        super().__init__(isa.R3000A, [flow.Piece(BASE, struct.pack(f'<{len(words)}I', *words))], [BASE])
        self.rounds, self.asked = 0, collections.Counter()

    def _scan(self, seen):
        self.rounds += 1
        if self.rounds > 50:
            raise AssertionError('finding the code goes round and round')
        return super()._scan(seen)

    def _reads_as_code(self, start, *how):
        self.asked[start] += 1
        return super()._reads_as_code(start, *how)


def at(n):
    return BASE + 4 * n


class FinderEnds(unittest.TestCase):
    def test_a_case_that_is_no_instruction(self):
        # a switch whose table isn't recognised, so that the words that point behind it are taken for its
        # cases; one of them leads to a word that no instruction has, which stays uncovered in every round
        prog = Counted(JR_V0, NOP, 0x24020001, JR_RA, NOP, NO_INSTRUCTION, at(2), at(5)).find()
        self.assertEqual([f.start for f in prog.functions], [BASE])
        self.assertEqual(sorted(prog.functions[0].blocks), [at(0), at(2)])

    def test_every_word_of_the_switch_is_pointed_at(self):
        # also the slots, the words that are no instructions, and the pointers themselves
        code = [JR_V0, NOP] + [0x24020001, JR_RA, NOP, NO_INSTRUCTION] * 8
        prog = Counted(*code, *(at(n) for n in range(2 * len(code)))).find()
        self.assertEqual([f.start for f in prog.functions], [BASE])
        self.assertLessEqual({at(2 + 4 * n) for n in range(8)}, set(prog.functions[0].blocks))

    def test_no_pointer_is_judged_twice(self):
        # three functions, each found through the one before, one a round; and pointers to straight code
        # that is no function, which every round comes across again
        words = [JR_RA, NOP] + [FRAME, JR_RA, NOP] + [NOP] * 3 + [0x24020001] * 8 + [NO_INSTRUCTION] + [JR_V0, NOP, FRAME, JR_V0, NOP]
        words += [at(n) for n in range(2, len(words))]
        prog = Counted(*words).find()
        self.assertGreater(prog.rounds, 1)
        self.assertGreater(len(prog.asked), 1)
        self.assertEqual({a: n for a, n in prog.asked.items() if n > 1}, {})


if __name__ == '__main__':
    unittest.main()
