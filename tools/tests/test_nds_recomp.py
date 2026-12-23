# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of tools/nds_recomp.py on DS programs made here (hand-written words and random_program.py; no game data).
They need no compiler: they look at the C++ it writes. Running that C++ beside the interpreter is a separate harness.

  python -m unittest discover -s tools/tests -v
"""
import os
import re
import struct
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..'))
sys.path.insert(0, os.path.join(HERE, '..', 'nds_test'))
import nds_recomp  # noqa: E402
import nds_rom  # noqa: E402
import random_program  # noqa: E402
from make_programs import rom  # noqa: E402

RAM9, RAM7 = 0x02000000, 0x02380000
LITERAL = 0x5EC0DE42
# ARM9: ldr r0, [pc, #8] (the word at +0x10); mov r1, #0x02000000; str r0, [r1]; b . ; then the word itself, beside the code
ARM9 = struct.pack('<5I', 0xE59F0008, 0xE3A01402, 0xE5810000, 0xEAFFFFFE, LITERAL)
ARM7 = struct.pack('<3I', 0xE1D100B0, 0xE1D120F0, 0xEAFFFFFE)       # ldrh r0, [r1]; ldrsh r2, [r1]; b .


def fnv(data):
    """FNV-1a over 16-bit little-endian words, as nds_code.h and nds_recomp.py say (written again here)"""
    h = 0xCBF29CE484222325
    for k in range(0, len(data), 2):
        h = (h ^ (data[k] | data[k + 1] << 8)) * 0x100000001B3 & 0xFFFFFFFFFFFFFFFF
    return h


class Recompiled:
    """Writes `data` as a .nds file, recompiles it into a folder of its own; .code (all code_*.cpp), .table, .report"""

    def __init__(self, data):
        self.dir = tempfile.TemporaryDirectory()
        path = os.path.join(self.dir.name, 'p.nds')
        with open(path, 'wb') as f:
            f.write(data)
        self.out = os.path.join(self.dir.name, 'out')
        self.report = nds_recomp.recompile(nds_rom.NdsRom.open(path), self.out)
        self.code = ''.join(self.read(n) for n in self.report.files if n.startswith('code_'))
        self.table = self.read('table.cpp')

    def read(self, name):
        with open(os.path.join(self.out, name), encoding='utf-8') as f:
            return f.read()

    def functions(self):
        """[(name, cpu, thumb, [(address, bytes)], hash)] from table.cpp"""
        ranges = [(int(a, 16), int(n)) for a, n in re.findall(r'\{0x([0-9a-f]{8})u, (\d+)\},', self.table)]
        out = []
        for name, cpu, thumb, at, count, digest in re.findall(
                r'\{(\w+), (\d), (true|false), ranges \+ (\d+), (\d+), 0x([0-9a-f]{16})ull\},', self.table):
            out.append((name, int(cpu), thumb == 'true', ranges[int(at):int(at) + int(count)], int(digest, 16)))
        return out


class HandProgram(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.data = rom('hand', ARM9, ARM7)
        cls.r = Recompiled(cls.data)
        cls.addClassCleanup(cls.r.dir.cleanup)

    def place(self, address):
        """Where a byte of the ARM9 program (loaded at RAM9) lies in the file: rom() puts it at 0x200"""
        return 0x200 + address - RAM9

    def test_both_processors_have_a_function(self):
        cpus = sorted({f[1] for f in self.r.functions()})
        self.assertEqual(cpus, [7, 9])
        self.assertEqual(self.r.report.files[-1], 'table.cpp')

    def test_a_word_beside_the_code_is_read_while_the_game_runs(self):
        # Code in RAM can be changed by the game (a pointer the compiler can't see), so the word is never put in as a number
        self.assertNotIn(f'{LITERAL:08x}', self.r.code.lower())
        self.assertIn(f'0x{RAM9 + 0x10:08x}u', self.r.code)

    def test_halfwords_at_odd_addresses_are_not_turned_on_either_processor(self):
        # melonDS (the measure) reads the aligned halfword for LDRH and LDRSH on the ARM7 too; an Advance's ARM7TDMI turns it
        self.assertIn('ARM_LD16(', self.r.code)
        self.assertNotIn('arm_signed_half', self.r.code)
        self.assertNotRegex(self.r.code, r'arm_turn\(ARM_LD16')

    def test_ranges_hold_only_the_code_and_the_hash_is_of_its_bytes(self):
        (nine,) = [f for f in self.r.functions() if f[1] == 9]
        self.assertEqual(nine[3], [(RAM9, 16)])             # four instructions; the word behind them isn't code
        a, n = nine[3][0]
        self.assertEqual(nine[4], fnv(self.data[self.place(a):self.place(a) + n]))

    def test_another_instruction_gives_another_hash(self):
        changed = bytearray(self.data)
        changed[self.place(RAM9 + 4)] ^= 0x01               # mov r1, #0x02000000 -> #0x03000000
        other = Recompiled(bytes(changed))
        self.addCleanup(other.dir.cleanup)
        (a,), (b,) = ([f[4] for f in r.functions() if f[1] == 9] for r in (self.r, other))
        self.assertNotEqual(a, b)

    def test_a_second_run_writes_the_same_and_leaves_the_files_alone(self):
        stamps = {n: os.stat(os.path.join(self.r.out, n)).st_mtime_ns for n in self.r.report.files}
        again = nds_recomp.recompile(nds_rom.NdsRom.open(os.path.join(self.r.dir.name, 'p.nds')), self.r.out)
        self.assertEqual(again.files, self.r.report.files)
        self.assertEqual({n: os.stat(os.path.join(self.r.out, n)).st_mtime_ns for n in again.files}, stamps)


class RandomProgram(unittest.TestCase):
    def test_most_random_instructions_are_compiled_on_both_processors(self):
        data = rom('mixed', random_program.program(3, 9, 150), random_program.program(3, 7, 150))
        r = Recompiled(data)
        functions = r.functions()
        self.assertEqual(sorted({f[1] for f in functions}), [7, 9])
        self.assertTrue(any(f[2] for f in functions), 'no Thumb function found')
        self.addCleanup(r.dir.cleanup)
        self.assertGreater(r.report.instructions, 500)      # (625 with this seed and size)
        self.assertLess(r.report.hard, r.report.instructions // 10)    # left to the interpreter: a few
        for name, cpu, thumb, ranges, digest in functions:
            self.assertIn(f'bool {name}(melonDS::ARM* cpu, uint32_t at)', r.code)
            self.assertTrue(ranges, name)


if __name__ == '__main__':
    unittest.main()
