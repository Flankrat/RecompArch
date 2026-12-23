# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of tools/scu_dsp.py: the notation, finding the reachable code, and the generated C++, which is
built with tools/saturn_test/main.cpp and run in lockstep with the interpreter on random programs.

  python -m unittest discover -s tools/tests -v
"""
import os
import random
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path[:0] = [os.path.join(HERE, '..'), HERE]
import cxx_compiler  # noqa: E402
import scu_dsp as S  # noqa: E402

SAMPLES = [os.path.join(ROOT, 'tools', 'saturn_test', n + '.dsp') for n in ('matrix', 'sum', 'reload')]


def random_program(rng):
    """256 words, mostly real instructions, with addresses on every bus and off them."""
    where = (0x02000000, 0x05A00000, 0x05C00000, 0x05E00000, 0x06000000, 0x060F0000, 0x05FE0000, 0x05900000)

    def word():
        kind = rng.random()
        if kind < .62:
            return rng.getrandbits(30)
        if kind < .74:
            return 0x80000000 | rng.choice((0, 1, 2, 3, 4, 5, 8, 10)) << 26 | rng.getrandbits(25)
        if kind < .80:
            return 0x80000000 | rng.choice((6, 7)) << 26 | (rng.choice(where) + rng.getrandbits(15)) >> 2 & 0x1FFFFFF
        if kind < .82:
            return 0xB0000000 | rng.choice((0, *S.COND.values())) << 19 | rng.getrandbits(8)
        if kind < .88:
            return 0xC0000000 | rng.getrandbits(18) & ~0x700 | rng.choice((0, 1, 2, 3, 4, 5)) << 8
        if kind < .93:
            return 0xD0000000 | rng.choice((0, 0x70, *S.COND.values())) << 19 | rng.getrandbits(8)
        if kind < .98:
            return rng.choice(tuple(S.CONTROL.values())) | rng.getrandbits(27)
        return rng.getrandbits(32)
    return [word() for _ in range(256)]


class NotationTest(unittest.TestCase):
    def test_words(self):
        for text, word in (('NOP', 0), ('AD2 | MOV MUL,P | MOV MC0,X | MOV ALU,A | MOV MC1,Y | MOV ALL,MC2', 0x1B4D7209),
                           ('JMP Z,2', 0xD3080002), ('MVI #-2,RX,NZ', 0x920FFFFE), ('DMAH D0,M2,#256,+4', 0xC0014200),
                           ('DMA M0,D0,MC1,+8', 0xC001B005), ('ENDI', 0xF8000000), ('.word 0x40000000', 0x40000000)):
            self.assertEqual(S.encode(text), word, text)
            self.assertEqual(S.disassemble(word), text)

    def test_every_word_reads_back(self):
        rng = random.Random(5)
        words = [rng.getrandbits(32) for _ in range(20000)] + random_program(rng) + [rng.getrandbits(30) for _ in range(20000)]
        for w in words:
            self.assertEqual(S.encode(S.disassemble(w)), w)

    def test_mistakes(self):
        for text in ('MOV MC0,X | MOV MC1,P', 'ADD | SUB', 'MOV #300,RX', 'MOV M4,X', 'JMP 256', 'JMP Q,1', 'FOO',
                     'DMA M0,M1,#1,+4', 'DMA D0,M0,#1,+2', 'DMA D0,M0,#0,+4', 'MVI #1,CT0', 'JMP nowhere', 'END | NOP'):
            with self.assertRaises(S.AsmError, msg=text):
                S.encode(text)
        with self.assertRaises(S.AsmError):
            S.assemble('a: NOP\na: NOP')
        with self.assertRaises(S.AsmError):
            S.assemble('NOP\n' * 257)


class ReachableTest(unittest.TestCase):
    def reach(self, text, entries=(0,)):
        return sorted(S.reachable(S.assemble(text), entries))

    def test_slot_after_a_jump_runs(self):
        self.assertEqual(self.reach('JMP 4\nNOP\nNOP\nNOP\nEND'), [0, 1, 4])
        self.assertEqual(self.reach('JMP Z,4\nNOP\nEND\nNOP\nEND'), [0, 1, 2, 4])

    def test_a_jump_behind_a_jump(self):
        # 0 jumps to 5; 1 still runs and jumps to 7, so only 5 itself runs before 7
        self.assertEqual(self.reach('JMP 5\nJMP 7\nNOP\nNOP\nNOP\nNOP\nNOP\nEND'), [0, 1, 5, 7])

    def test_ways_back(self):
        self.assertEqual(self.reach('MOV #3,TOP\nEND\nNOP\nEND'), [0, 1, 3])
        self.assertEqual(self.reach('MVI #3,PC\nEND\nNOP\nEND'), [0, 1])
        self.assertEqual(self.reach('MVI #3,PC\nNOP\nEND\nEND'), [0, 1, 2, 3])

    def test_old_program_behind_the_new_one(self):
        words = S.assemble('NOP\nEND') + [0x12345678] * 254
        self.assertEqual(S.reachable(words, [0]), {0, 1})


class GeneratedTest(unittest.TestCase):
    def test_checked_in_file_is_current(self):
        with open(os.path.join(ROOT, 'tools', 'saturn_test', 'programs_aot.cpp'), encoding='utf-8') as f:
            self.assertEqual(f.read(), S.emit([(S.load(p), [0]) for p in SAMPLES]),
                             'run: python tools/scu_dsp.py recomp tools/saturn_test/{matrix,sum,reload}.dsp '
                             '--out tools/saturn_test/programs_aot.cpp')

    def test_named_by_content(self):
        nop_end = S.assemble('NOP\nEND')
        text = S.emit([(nop_end, [0]), (nop_end + [7], [0]), (S.assemble('END'), [0])])
        self.assertIn('kScuDspProgramCount = 2;', text)      # what can't be reached doesn't count

    def test_random_programs_in_lockstep(self):
        cxx = cxx_compiler.find_cxx()
        if not cxx:
            self.skipTest('no C++ compiler')
        rng = random.Random(20261222)
        with tempfile.TemporaryDirectory() as tmp:
            generated = os.path.join(tmp, 'random_aot.cpp')
            with open(generated, 'w', encoding='utf-8') as f:
                f.write(S.emit([(random_program(rng), [0]) for _ in range(4)]))
            exe = os.path.join(tmp, 'lockstep.exe')
            runtime = os.path.join(ROOT, 'runtime')
            build = subprocess.run([*cxx, '-std=c++20', '-O1', '-DSATURN_TEST_RANDOM', '-I', runtime, generated,
                                    os.path.join(ROOT, 'tools', 'saturn_test', 'main.cpp'),
                                    os.path.join(runtime, 'saturn', 'scu_dsp.cpp'), '-o', exe],
                                   capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr[-3000:])
            run = subprocess.run([exe, '60'], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout[-3000:])
            self.assertIn('lockstep: 4 programs', run.stdout)


if __name__ == '__main__':
    unittest.main()
