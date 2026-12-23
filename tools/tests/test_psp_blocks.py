# SPDX-License-Identifier: GPL-3.0-or-later
"""Whole random PSP programs (psp_blocks.py) through the recompiler: branches of every kind, delay slots,
loops, calls, and vector prefixes that wait across a branch.

What they must leave behind is kept as checksums in data/psp_golden.json. The toolbox's psp/allegrex_lockstep
writes them, and only after the same programs went step by step next to PPSSPP's interpreter without a
difference. The checksums are those of the arithmetic games get (the PSP's own rules), so they are the same
on every PC and phone.
"""
import json
import os
import subprocess
import tempfile
import unittest

from test_psp_vfpu import CXX, HERE, RUNTIME     # (first: it also puts tools/ on the path)
import psp_blocks
from mips import allegrex, emit, flow

SEEDS, ROUNDS = range(6), 4


def compile_c(sources, out, *extra):
    """C files and the vector unit's arithmetic (C++) into the program `out`."""
    include = [f'-I{d}' for d in (os.path.dirname(out), RUNTIME, os.path.join(RUNTIME, 'mips'), os.path.join(HERE, 'psp'))]
    for args in (['-std=c++20', '-O1', *include, '-c', os.path.join(RUNTIME, 'psp', 'vfpu_math.cpp'), '-o', out + '.math.o'],
                 ['-x', 'c', '-std=c11', '-O1', '-Wall', '-Werror', '-Wno-unused', '-D_CRT_SECURE_NO_WARNINGS', *include, *extra, *sources,
                  '-x', 'none', out + '.math.o', '-o', out]):
        r = subprocess.run([*CXX, *args], capture_output=True, text=True)
        if r.returncode:
            raise AssertionError(r.stderr[-3000:])


def write(folder, files):
    """The generated files on disk; the C ones' paths."""
    for name, text in files.items():
        with open(os.path.join(folder, name), 'w') as f:
            f.write(text)
    return [os.path.join(folder, n) for n in files if n.endswith('.c')]


def play(seed, folder, runner=()):
    """What a random program leaves behind: a checksum per start."""
    image, starts = psp_blocks.program(seed)
    code = image[psp_blocks.CODE - psp_blocks.BASE:0x10000]
    prog = flow.Program(allegrex.ALLEGREX, [flow.Piece(psp_blocks.CODE, code)], starts).find(scan=False)
    exe = os.path.join(folder, 'blocks.exe')
    compile_c([*write(folder, emit.write(prog, bus='psp_bus.h', check='taken')), os.path.join(HERE, 'psp', 'run_blocks.c')], exe)
    with open(os.path.join(folder, 'image'), 'wb') as f:
        f.write(image)
    r = subprocess.run([*runner, exe, os.path.join(folder, 'image'), str(seed), *[f'{s:x}' for s in starts for _ in range(ROUNDS)]],
                       capture_output=True, text=True)
    lines = r.stdout.split('\n')[:-1]
    if r.returncode:
        raise AssertionError(f'seed {seed}: {lines[-1:]} {r.stderr[-500:]}')
    return [line.split()[1][:8] for line in lines[:-1]]


@unittest.skipUnless(CXX, 'no C++ compiler')
class Blocks(unittest.TestCase):
    def test_random_programs(self):
        with open(os.path.join(HERE, 'data', 'psp_golden.json'), encoding='utf-8') as f:
            want = json.load(f)['blocks']
        for seed in SEEDS:
            with self.subTest(seed=seed), tempfile.TemporaryDirectory() as folder:
                self.assertEqual(play(seed, folder), want[str(seed)].split())


class LeftOver(unittest.TestCase):
    """Vector prefixes at a block's end: the next block counts on there being none."""
    VPFXD, VADD, NOP = 0xDE000100, 0x60000000 | 1 << 15 | 1 << 7 | 4 << 16 | 8 << 8 | 12, 0

    def text(self, *words):
        data = b''.join(w.to_bytes(4, 'little') for w in (*words, 0x03E00008, 0))
        prog = flow.Program(allegrex.ALLEGREX, [flow.Piece(0x08804000, data)], [0x08804000]).find(scan=False)
        text = emit.write(prog, bus='psp_bus.h')['main_code_0.c']
        return text[text.index('L_08804000:'):].split('\nL_')[0]

    def test_used_in_the_delay_slot(self):
        text = self.text(self.VPFXD, 0x10400002, self.VADD, self.NOP)        # beq v0, zero
        self.assertNotIn('MIPS_VCTRL(2)', text)
        self.assertIn('goto L_', text)

    def test_nothing_uses_it(self):
        text = self.text(self.VPFXD, 0x10400002, self.NOP, self.NOP)
        self.assertLess(text.index('MIPS_VCTRL(2) = 0x00000100u;'), text.index('taken'))
        self.assertNotIn('goto', text)          # both ways out go through the dispatcher, which interprets

    def test_loaded_in_the_delay_slot(self):
        text = self.text(self.NOP, 0x10400002, self.VPFXD, self.NOP)
        self.assertIn('MIPS_VCTRL(2) = 0x00000100u;', text)
        self.assertNotIn('goto', text)

    def test_likely_branch(self):
        text = self.text(self.VPFXD, 0x50400002, self.VADD, self.NOP)        # beql: the slot may be skipped
        self.assertLess(text.index('MIPS_VCTRL(2) = 0x00000100u;'), text.index('taken'))
        self.assertIn('MIPS_INTERP(s, ', text)
        self.assertNotIn('goto', text)

    def test_where_the_clock_is_looked_at(self):
        # PPSSPP goes on past an ordinary branch that isn't taken, not past the other kinds
        for branch, goes_on in ((0x10430003, True), (0x10420003, False), (0x04400003, True), (0x50430003, False), (0x45000003, False), (0x49010003, False)):
            data = b''.join(w.to_bytes(4, 'little') for w in (branch, 0, 0x24420001, 0x24420001, 0x24420001, 0x03E00008, 0))
            prog = flow.Program(allegrex.ALLEGREX, [flow.Piece(0x08804000, data)], [0x08804000]).find(scan=False)
            text = emit.write(prog, bus='psp_bus.h', check='taken')['main_code_0.c']
            self.assertEqual('goto F_08804008;' in text, goes_on, f'{branch:08X}')

    def test_cycles(self):
        # vadd 2, div.s 29, beql 1, its slot 1, paid also when it is skipped
        text = self.text(self.VADD, 0x46020003, 0x50400002, self.NOP, self.NOP)
        self.assertEqual([line.strip() for line in text.split('\n') if 'MIPS_CYCLES' in line], ['MIPS_CYCLES(s, 33);'])


if __name__ == '__main__':
    unittest.main()
