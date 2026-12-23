# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of runtime/vita/kernel: vita_threads.c (ours) is compiled for the Vita's processor, recompiled, and run by the
kernel with threads, locks, semaphores and times. Skipped where clang can't build for ARM."""
import os
import re
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, '..')]
from arm import emit_functions, flow, isa  # noqa: E402
from cxx_compiler import find_cxx  # noqa: E402
from test_arm_v7_programs import read_elf  # noqa: E402

RUNTIME = os.path.join(HERE, '..', '..', 'runtime')
SOURCE = os.path.join(HERE, 'vita_threads.c')
FLAGS = ['-std=c++20', '-O1', '-frounding-math', '-ffp-contract=off', '-I', RUNTIME]


def run(command, what):
    r = subprocess.run(command, capture_output=True, text=True, errors='replace')
    if r.returncode:
        raise AssertionError(f'{what}: {r.stdout[-1000:]}{r.stderr[-3000:]}')


class KernelTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.cxx = find_cxx()
        if not cls.cxx or 'clang' not in os.path.basename(cls.cxx[0]):
            raise unittest.SkipTest('no clang')
        d = tempfile.TemporaryDirectory()
        cls.addClassCleanup(d.cleanup)
        cls.dir = d.name
        cls.shared = []
        for source in (*(os.path.join(RUNTIME, 'vita', 'kernel', n) for n in ('vita_kernel.cpp', 'vita_functions.cpp', 'vita_memory.cpp')), os.path.join(RUNTIME, 'vita', 'cpu', 'vita_code.cpp'),
                       *(os.path.join(RUNTIME, 'arm', n) for n in ('arm_functions.cpp', 'arm_vfp.cpp')), os.path.join(HERE, '..', 'vita_test', 'vita_run.cpp')):
            made = os.path.join(cls.dir, os.path.basename(source) + '.o')
            run([*cls.cxx, *FLAGS, '-c', source, '-o', made], source)
            cls.shared.append(made)

    def program(self, options):
        """-> the program's text"""
        d = os.path.join(self.dir, re.sub(r'\W', '', options))
        os.makedirs(os.path.join(d, 'memory'))
        elf = os.path.join(d, 'threads.elf')
        cc = [c for c in self.cxx if c != '--driver-mode=g++'] + ['-x', 'c']
        r = subprocess.run([*cc, '--target=armv7a-none-eabihf', '-mcpu=cortex-a9', '-mfpu=neon', '-ffreestanding', '-nostdlib', '-fuse-ld=lld', '-w', *options.split(), SOURCE,
                            '-Wl,--image-base=0x81000000,-e,start', '-o', elf], capture_output=True, text=True, errors='replace')
        if r.returncode and re.search(r'unable to create target|No available targets|invalid linker|unknown target', r.stderr):
            self.skipTest('this clang does not build for ARM')
        self.assertEqual(r.returncode, 0, r.stderr[-3000:])
        entry, parts = read_elf(elf)
        program = flow.discover(flow.Image([flow.Segment(a, b, code=x, constant=c) for a, b, x, c in parts if b]), [(entry & ~1, bool(entry & 1))], isa.V7A)
        report = emit_functions.write(program, d, emit_functions.Options(header='vita/cpu/vita_code.h', name='vita_program', leaves=True))
        self.assertEqual((report.unknown, report.bad, report.missing), ([], [], []))
        with open(SOURCE, encoding='utf-8') as f:
            names = re.findall(r'^SYSTEM\((0x\w+), (\w+)', f.read(), re.M)
        segments = []
        for n, (address, data, _, constant) in enumerate(parts):
            with open(os.path.join(d, 'memory', f'{n}.bin'), 'wb') as f:
                f.write(data)
            segments.append(f'{{0x{address:x}u, 0x{len(data) + (0 if constant else 0x1000):x}u, "{n}.bin", {str(not constant).lower()}}}')     # (its zeroed memory lies behind)
        with open(os.path.join(d, 'game.cpp'), 'w', encoding='utf-8') as f:
            f.write('#include "vita/vita_game.h"\n'
                    f'static const VitaSegment segments[] = {{{", ".join(segments)}}};\nstatic const uint32_t starts[] = {{0x{entry:x}u}};\n'
                    f'static const VitaImport imports[] = {{{", ".join(f"{{{n}, 0, {chr(34)}Test{chr(34)}, {chr(34)}{name}{chr(34)}}}" for n, name in names)}}};\n'
                    f'extern const VitaGame vita_game;\nconst VitaGame vita_game = {{segments, {len(segments)}, starts, 1, imports, {len(names)}}};\n')
        exe = os.path.join(d, 'threads.exe')
        run([*self.cxx, *FLAGS, '-w', os.path.join(d, 'game.cpp'), *(os.path.join(d, n) for n in report.files), *self.shared, '-o', exe], options)
        texts = [subprocess.run([exe, os.path.join(d, 'memory')], capture_output=True, text=True, timeout=30).stdout for _ in range(3)]
        self.assertEqual(len(set(texts)), 1, 'not the same in every run')       # (with the sum over who ran when)
        return texts[0]

    def test_threads(self):
        for options in ('-mthumb -O2', '-marm -O2', '-mthumb -O0'):
            with self.subTest(options):
                lines = self.program(options).splitlines()
                self.assertEqual([line.split(':')[0] for line in lines[:4]], [f'worker {n}' for n in (1, 2, 3, 4)], lines)
                for n, line in enumerate(lines[:4], 1):
                    self.assertEqual(int(line.split()[-1]) % 10, n + 4)         # its number, and the size of its argument
                self.assertEqual(lines[4:8], ['shared 160, clashes 0, atomic 400', 'consumer 45, twice 80028021', 'late 80028005, left 0, took as long as asked',
                                              '[vita] not there yet: sceKernelNobodyHasThis'])
                self.assertEqual(lines[8:11], ['spinner 77, try 80028141, not there', ' 2.50 text x 00000abc 78187493530 7   |', 'order abBAcC'])
                self.assertRegex(lines[-1], r'^\[end: code 5, 0x0 picture \w+, \d+ switches, order \w+, \d+ us\]$')


if __name__ == '__main__':
    unittest.main()
