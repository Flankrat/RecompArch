# SPDX-License-Identifier: GPL-3.0-or-later
"""Whole programs through the MIPS recompiler (tools/mips): C written for these tests, compiled for the
R3000A, recompiled from its bytes alone (only the start address is given) and run; the numbers must be those
of the same C compiled for the PC. And overlays: three pieces of code that take turns at one
address. Skipped where there is no clang with MIPS support and ld.lld.

  python -m unittest discover -s tools/tests -p test_mips_programs.py
"""
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.dirname(HERE)]
from test_mips_lockstep import CXX, build        # noqa: E402
from mips import emit, flow, isa                 # noqa: E402
from ps1 import exe                              # noqa: E402

FOR_MIPS = ['--target=mipsel-none-elf', '-march=mips1', '-mno-abicalls', '-fno-pic', '-G0', '-ffreestanding',
            '-fno-builtin', '-mno-check-zero-division', '-Wno-everything', '-c']


def loaded_bytes(elf):
    """(first address, bytes) of a small ELF file's loaded parts."""
    with open(elf, 'rb') as f:
        d = f.read()
    phoff, = struct.unpack_from('<I', d, 28)
    size, count = struct.unpack_from('<2H', d, 42)
    parts = []
    for n in range(count):
        kind, offset, address, _, filesz, memsz = struct.unpack_from('<6I', d, phoff + n * size)
        if kind == 1 and memsz:
            parts.append((address, d[offset:offset + filesz]))
    base = min(a for a, _ in parts)
    end = max(a + len(b) for a, b in parts)
    assert end - base < 0x100000, f'{base:x}-{end:x}'
    out = bytearray(end - base)
    for a, b in parts:
        out[a - base:a - base + len(b)] = b
    return base, bytes(out) + b'\0' * (-len(out) % 4)


def linker():
    """ld.lld: the one next to the compiler, else the one on PATH."""
    near = os.path.join(os.path.dirname(CXX[0]), 'ld.lld' + ('.exe' if os.name == 'nt' else ''))
    return near if os.path.isfile(near) else shutil.which('ld.lld')


def for_mips(source, out, base, *extra):
    """Compiles and links a test source for the R3000A; the failing step's result, or the last one's."""
    r = subprocess.run([*CXX, '-x', 'c', *FOR_MIPS, *extra, os.path.join(HERE, 'mips', source), '-o', out + '.o'],
                       capture_output=True, text=True)
    if r.returncode:
        return r
    with open(out + '.ld', 'w') as f:
        f.write(f'SECTIONS {{ . = {base:#x}; .all : {{ *(.start) *(.text*) *(.rodata*) *(.data*) *(.bss*) *(COMMON) }}'
                ' /DISCARD/ : { *(.reginfo) *(.MIPS*) *(.pdr) *(.comment) *(.note*) } }')
    return subprocess.run([linker(), '-T', out + '.ld', '-e', '_start', out + '.o', '-o', out],
                          capture_output=True, text=True)


def can_build():
    if not CXX or not linker():
        return False
    with tempfile.TemporaryDirectory() as tmp:
        return for_mips('programs.c', os.path.join(tmp, 'x'), 0x80010000, '-O1').returncode == 0


@unittest.skipUnless(can_build(), 'no clang with MIPS support and ld.lld')
class Programs(unittest.TestCase):
    def entry(self, elf):
        with open(elf, 'rb') as f:
            return struct.unpack_from('<I', f.read(28), 24)[0]

    def run_it(self, tmp, files, args, *extra):
        out = os.path.join(tmp, 'run.exe')
        build(files, ['run_program.c'], out, tmp, extra)
        r = subprocess.run([out, *args], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout[-1500:] + r.stderr[-500:])
        lines = r.stdout.split('\n')
        at = next(n for n, line in enumerate(lines) if line.startswith('ran'))
        ran, interpreted = (int(x) for x in re.findall(r'\d+', lines[at]))
        return lines[:at], ran, interpreted, [int(x[3:], 16) for x in lines[at + 1:] if x]

    def test_same_numbers_as_on_the_pc(self):
        with tempfile.TemporaryDirectory() as tmp:
            pc = os.path.join(tmp, 'pc.exe')
            subprocess.run([*CXX, '-x', 'c', '-w', '-O1', os.path.join(HERE, 'mips', 'programs.c'), '-o', pc], check=True)
            want = subprocess.run([pc], capture_output=True, text=True, check=True).stdout.split()
            self.assertGreater(len(want), 30)
            for level in ('-O0', '-O2', '-Os'):
                with self.subTest(level=level):
                    elf = os.path.join(tmp, 'p.elf')
                    r = for_mips('programs.c', elf, 0x80010000, level)
                    self.assertEqual(r.returncode, 0, r.stderr)
                    base, data = loaded_bytes(elf)
                    # through a PlayStation program file, as a game's would come
                    game = exe.PsxExe.read(exe.build(base, self.entry(elf), data))
                    prog = flow.Program(isa.R3000A, [flow.Piece(game.base, game.data)], [game.entry]).find()
                    with open(os.path.join(tmp, 'bytes'), 'wb') as f:
                        f.write(game.data)
                    got, ran, interpreted, at = self.run_it(
                        tmp, emit.write(prog), [f'{game.entry:x}', f'{game.base:x}=' + os.path.join(tmp, 'bytes')])
                    self.assertEqual(got, want)
                    self.assertGreater(ran, 20000)
                    # everything was found: the jump table, and the functions only data points at
                    self.assertEqual((interpreted, at), (0, []))

    def test_overlays_take_turns(self):
        def overlay(x, which):
            for i in range(5 + which):
                x = (((x ^ which * 0x1111) + (x >> 3)) * (2 * which + 1) + i) & 0xFFFFFFFF
            return x
        want, x = [], 1
        for turn in range(12):
            for _ in range(40):
                x = overlay(x, turn * 5 % 3 + 1)
            want.append(f'{x:08x}')
        with tempfile.TemporaryDirectory() as tmp:
            args, pieces = [], []
            for n in range(4):
                elf = os.path.join(tmp, f'{n}.elf')
                r = for_mips('overlays.c', elf, 0x80010000 if n == 0 else 0x80040000, '-O2', f'-DOVERLAY={n}')
                self.assertEqual(r.returncode, 0, r.stderr)
                base, data = loaded_bytes(elf)
                self.assertLessEqual(len(data), 0x400)
                path = os.path.join(tmp, f'{n}.bytes')
                with open(path, 'wb') as f:
                    f.write(data.ljust(0x400, b'\0'))
                args.append(f'{base if n == 0 else 0x80060000 + n * 0x10000:x}={path}')
                pieces.append((flow.Program(isa.R3000A, [flow.Piece(base, data)], [self.entry(elf)]).find(),
                               self.entry(elf)))
            args.insert(0, f'{pieces[0][1]:x}')

            def files(numbers):
                out = {}
                for n in numbers:
                    out.update(emit.write(pieces[n][0], f'p{n}'))
                return out
            # all three known when the game was built: the bytes decide which one runs
            got, ran, interpreted, _ = self.run_it(tmp, files(range(4)), args, '-DPIECES=X(p0) X(p1) X(p2) X(p3)')
            self.assertEqual(got[1:], want)
            self.assertEqual(interpreted, 0)
            # one of them never seen: it runs in the interpreter, and its addresses are written down
            got, ran, interpreted, at = self.run_it(tmp, files(range(3)), args, '-DPIECES=X(p0) X(p1) X(p2)')
            self.assertEqual(got[1:], want)
            self.assertGreater(interpreted, ran // 10)
            self.assertTrue(at and all(0x80040000 <= a < 0x80040400 for a in at), at)


if __name__ == '__main__':
    unittest.main()
