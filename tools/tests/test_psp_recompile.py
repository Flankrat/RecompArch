# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/psp/recompile.py and runtime/psp/psp_cpu.h, the parts a game's compiled code on the player's PC is made of, on the
module of test_psp_programs.py (ours): the numbers must be those of the same C on the PC, at three addresses and however
often the time slice ends. And what the hub needs around it: which files are PSP programs, the list of missed places.
"""
import os
import struct
import subprocess
import tempfile
import types
import unittest
import zipfile

from test_psp_vfpu import CXX, HERE, RUNTIME     # (first: it also puts tools/ on the path)
from test_psp_blocks import compile_c, write
from test_psp_programs import KEPT, SOURCE
from psp import program, prx, recompile


def package(program, title='Ein Test'):
    """An EBOOT.PBP around a program."""
    value = title.encode() + b'\0'
    sfo = struct.pack('<4s4I', b'\0PSF', 0x101, 36, 44, 1) + struct.pack('<HHIII', 0, 0x0204, len(value), len(value), 0) + b'TITLE\0\0\0' + value
    at = [40, 40 + len(sfo)] + [40 + len(sfo)] * 5 + [40 + len(sfo) + len(program)]
    return struct.pack('<4sI8I', b'\0PBP', 0x10000, *at) + sfo + program


def kept():
    with zipfile.ZipFile(KEPT) as z:
        return {n: z.read(n) for n in z.namelist()}


@unittest.skipUnless(CXX, 'no C++ compiler')
class Library(unittest.TestCase):
    def test_same_numbers_as_on_the_pc(self):
        with tempfile.TemporaryDirectory() as tmp:
            pc, exe = os.path.join(tmp, 'pc.exe'), os.path.join(tmp, 'module.exe')
            subprocess.run([*CXX, '-x', 'c', '-w', '-O1', '-ffp-contract=off', SOURCE, '-o', pc], check=True)
            want = subprocess.run([pc], capture_output=True, text=True, check=True).stdout.split()
            for level, data in kept().items():
                files, found = recompile.write([package(data)])
                self.assertIn('1 module(s)', found)
                compile_c([*write(tmp, files), os.path.join(HERE, 'psp', 'run_library.c')], exe, '-std=gnu11')
                built, cycles = prx.load(data), set()
                for base in (prx.DEFAULT_BASE, 0x08823400, 0x0881FF00):
                    for slice_ in (1, 7, 100, 20000):
                        with self.subTest(level=level, base=f'{base:08X}', slice=slice_):
                            there = prx.load(data, base)
                            with open(os.path.join(tmp, 'image'), 'wb') as f:
                                f.write(there.image)
                            r = subprocess.run([exe, os.path.join(tmp, 'image'), f'{there.start:x}', f'{there.entry:x}', f'{there.start - built.start & 0xFFFFFFFF:x}', f'{slice_:x}'],
                                               capture_output=True, text=True)
                            self.assertEqual(r.returncode, 0, r.stdout[-300:])
                            lines = r.stdout.splitlines()
                            self.assertEqual(lines[:-6], want)
                            cycles.add(lines[-6])
                            self.assertEqual(lines[-5:], ['11223344 11 abcd0000', 'bad 0a000000 4 0 at 00000010', 'bad 08800001 2 0 at 00000014',
                                                          'bad 00000000 4 1 at 00000018', 'bad 84000000 1 0 at 0000001c'])
                self.assertEqual(len(cycles), 1, cycles)       # (console time doesn't depend on how it was cut up)


class Files(unittest.TestCase):
    def test_table(self):
        files, _ = recompile.write(list(kept().values())[:2])
        self.assertIn('modules[] = {\n    { "tester", 0x08804000u, 0x08804000u, ', files['modules.c'])
        self.assertIn('&mips_piece_m1 }', files['modules.c'])
        self.assertIn('PSP_LIBRARY_ABI, 2, modules', files['modules.c'])

    def test_what_cannot_be_used(self):
        for data, words in ((b'', 'program'), (b'~PSP' + bytes(400), 'encrypted'), (b'\0PBP' + bytes(20), 'cut off'), (package(b''), 'holds no program')):
            with self.subTest(data=data[:8]), self.assertRaisesRegex(OSError, words):
                recompile.write([data])

    def test_memory_for_variables_is_not_code(self):
        # (pspchess has 13 MB of it behind its data: they were one function of 3.2 million instructions)
        code = struct.pack('<2I', 0x27BDFFF0, 0x24020001)       # addiu sp, sp, -16; li v0, 1; and on into the zeros
        module = types.SimpleNamespace(start=0x08900000, entry=0x08900000, image=bytearray(code + bytes(4 << 20)), name='x',
                                       relocatable=False, relocs={}, exports=[], imports=[])
        ranges = [r for f in program.find(module).functions for r in f.ranges()]
        self.assertEqual(ranges[0][0], module.start)
        self.assertLessEqual(ranges[-1][1], module.start + len(code) + 8)

    def test_missed_places(self):
        self.assertEqual(recompile.missed_places('tester 08804010\r\na b 08804020\ntester 08804030\nrubbish\n 0\n'),
                         {'tester': {0x08804010, 0x08804030}, 'a b': {0x08804020}})
        data = next(iter(kept().values()))
        plain, _ = recompile.write([data])
        entry = prx.load(data).entry
        more, _ = recompile.write([data], f'tester {entry + 4:08x}\nother {entry + 8:08x}\n')
        row = f'    {{ 0x{entry + 4:X}u, '
        self.assertNotIn(row, plain['m0_table.c'])
        self.assertIn(row, more['m0_table.c'])
        self.assertNotIn(f'    {{ 0x{entry + 8:X}u, ', more['m0_table.c'])

    def test_every_file_is_there(self):
        for name in recompile.CORE['files']:
            self.assertTrue(os.path.isfile(os.path.join(HERE, '..', '..', *name.split('/'))), name)


@unittest.skipUnless(CXX, 'no C++ compiler')
class Recognise(unittest.TestCase):
    def test_files(self):
        """runtime/psp/psp_recognise.h: which files the hub takes for PSP programs."""
        program = kept()[sorted(kept())[0]]
        elf = bytearray(program)
        elf[16:18] = b'\2\0'
        elf[36:40] = struct.pack('<I', 0x10A23000)     # (as pspdev's compiler marks its programs)
        ps2 = bytearray(elf)
        ps2[36:40] = struct.pack('<I', 0x20924001)
        big = bytearray(elf)
        big[5] = 2
        cases = {'module': (program, '1 1 []'), 'package': (package(program), '1 1 [Ein Test]'), 'elf': (elf, '1 1 []'), 'ps2': (ps2, '0 0 []'), 'big': (big, '0 0 []'),
                 'locked': (package(b'~PSP' + bytes(400)), '1 0 []'), 'cut': (package(program)[:300], '1 0 []'), 'empty': (b'', '0 0 []'), 'mark': (b'\0PBP' + bytes(60), '1 0 []')}
        with tempfile.TemporaryDirectory() as tmp:
            source, exe = os.path.join(tmp, 'a.cpp'), os.path.join(tmp, 'a.exe')
            with open(source, 'w') as f:
                f.write('#include "psp/psp_recognise.h"\n#include <cstdio>\n#include <vector>\n#include <algorithm>\nint main(int n, char** v) { for (int i = 1; i < n; i++) {\n'
                        ' FILE* f = fopen(v[i], "rb"); std::vector<uint8_t> d(1 << 20); d.resize(fread(d.data(), 1, d.size(), f)); fclose(f); d.shrink_to_fit(); std::string t;\n'
                        ' const int s = psp_recognise::Start(d.data(), std::min<size_t>(d.size(), 512)), g = psp_recognise::Game(d.data(), d.size(), t);\n'
                        ' printf("%d %d [%s]\\n", s, g, t.c_str()); } }\n')
            r = subprocess.run([*CXX, '-std=c++20', '-D_CRT_SECURE_NO_WARNINGS', '-I' + RUNTIME, source, '-o', exe], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-2000:])
            paths = []
            for name, (data, _) in cases.items():
                paths.append(os.path.join(tmp, name))
                with open(paths[-1], 'wb') as f:
                    f.write(data)
            out = subprocess.run([exe, *paths], capture_output=True, text=True, check=True).stdout.splitlines()
            self.assertEqual(dict(zip(cases, out)), {n: want for n, (_, want) in cases.items()})


if __name__ == '__main__':
    unittest.main()
