# SPDX-License-Identifier: GPL-3.0-or-later
"""Test of the audio DSP's static recompiler (tools/dsp_recomp.py): made-up DSP programs
(tools/dsp_test/random_program.py: random arithmetic, loads and stores, nested loops, jumps, calls,
sample reads that raise exceptions, DMA) recompiled as a game's library builds them must do
exactly what Dolphin's DSP interpreter does (tools/dsp_test/main.cpp). The build
takes most of the time; it is skipped where there is no clang.

  python -m unittest discover -s tools/tests      (from the repo root)
  python tools/tests/test_dsp_recomp.py
"""
import glob
import os
import struct
import subprocess
import sys
import tempfile
import types
import unittest
from concurrent.futures import ThreadPoolExecutor
from unittest import mock

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROOT = os.path.dirname(TOOLS)
LLE = os.path.join(ROOT, 'runtime', 'audio', 'dsp_lle')
SHIM = os.path.join(LLE, 'aot', 'dll_shim')
TEST = os.path.join(TOOLS, 'dsp_test')

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, TOOLS)
os.environ.setdefault('RECOMP_GAME', 'brawl')
from cxx_compiler import find_cxx   # noqa: E402
import build_generated   # noqa: E402
import dsp_recomp   # noqa: E402
from dol import Section   # noqa: E402

CXX = find_cxx()
CLANG = CXX is not None and 'clang' in os.path.basename(CXX[0])


class TwoReleases(unittest.TestCase):
    """The microcode of a game's releases that are built together (build_generated.dsp_microcode)."""

    def written(self, folder, *releases):
        """releases: each its {address: words} -> the files that sources.txt lists, and what the program's list names"""
        with open(os.path.join(folder, 'sources.txt'), 'w', encoding='utf-8'):
            pass
        present = [types.SimpleNamespace(data_dir=lambda: os.path.join(folder, 'none'), dol=lambda found=found: found) for found in releases]
        with mock.patch.object(build_generated, 'Dol', lambda found: found), mock.patch('builtins.print'), \
                mock.patch.object(dsp_recomp, 'find_microcode', lambda found: list(found.items())):
            build_generated.dsp_microcode(present, folder)
        with open(os.path.join(folder, 'sources.txt'), encoding='utf-8') as f:
            files = f.read().split()
        with open(os.path.join(folder, 'dsp', 'dsp_programs.cpp'), encoding='utf-8') as f:
            return files, f.read().count('_Program;')

    def test_at_one_address(self):
        one, other = [0] * 600 + [0x02DF], [0] * 601 + [0x02DF]
        with tempfile.TemporaryDirectory() as folder:
            alone, programs = self.written(folder, {0x80001000: one})
            self.assertEqual((len(alone), programs), (3, 1))
            # the same in both: once
            self.assertEqual(self.written(folder, {0x80001000: one}, {0x80001000: one}), (alone, 1))
            # not the same: both are there, under names of their own, and a third release with the second's adds nothing
            both, programs = self.written(folder, {0x80001000: one}, {0x80001000: other}, {0x80001000: other})
            self.assertEqual((len(both), len(set(both)), programs), (5, 5, 2))
            self.assertEqual(both[:2], alone[:2])
            texts = []
            for name in both[:-1]:
                with open(os.path.join(folder, *name.split('/')), encoding='utf-8') as f:
                    texts.append(f.read())
            self.assertIn('Words[601]', texts[0])
            self.assertIn('Words[602]', texts[2])
            if not CLANG:
                return
            # and they compile; put together (as far as a linker does that without a program), no name is there twice
            objects = []
            for name in both:
                objects.append(os.path.join(folder, os.path.basename(name) + '.o'))
                r = subprocess.run([*CXX, '-std=c++20', '-O0', '-w', '-ffreestanding', '-fno-exceptions', '-fno-rtti', '-I' + SHIM, '-I' + LLE,
                                    '-c', os.path.join(folder, *name.split('/')), '-o', objects[-1]], capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr[-3000:])
            if sys.platform == 'linux':
                r = subprocess.run([*CXX, '-r', '-nostdlib', *objects, '-o', os.path.join(folder, 'all.o')], capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr[-3000:])


class FindMicrocode(unittest.TestCase):
    """What of a main.dol's bytes is taken for microcode (find_microcode)."""
    VECTORS = [0, 0, 0x029F, 0x0010, 0x02FF, 0, 0x0021, 0, 0x029F, 0x0FFF, 0, 0, 0, 0, 0x02FF, 0]

    def found(self, words, limit=8, end=b''):
        section = Section('data', 7, 0, 0x80400000, struct.pack(f'>{len(words)}H', *words) + end)
        return dsp_recomp.find_microcode(types.SimpleNamespace(data=[section], text=[]), limit)

    def test_found_with_its_words(self):
        code = self.VECTORS + [0x029F, 0x1234] * 2500
        self.assertEqual(self.found([7] * 16 + code, end=b'x'), [(0x80400020, code[:0x1000])])
        self.assertEqual(self.found([7] * 16 + self.VECTORS + [9]), [(0x80400020, self.VECTORS + [9])])
        self.assertEqual(self.found((self.VECTORS + [7] * 16) * 3, limit=2),
                         [(0x80400000 + 64 * k, ((self.VECTORS + [7] * 16) * 3)[32 * k:]) for k in range(2)])

    def test_what_is_none(self):
        self.assertEqual(self.found(self.VECTORS), [])                      # (nothing after its vectors)
        self.assertEqual(self.found([7] * 8 + self.VECTORS + [7] * 9), [])  # (not where an upload can start)
        for at, word in ((0, 0x02FF), (1, 1), (3, 0x1000), (8, 0x0021), (14, 0x1234)):
            self.assertEqual(self.found([*self.VECTORS[:at], word, *self.VECTORS[at + 1:], 0]), [], at)


class Recompiler(unittest.TestCase):
    def test_rom_is_current(self):
        """the recompiled boot ROM in the repository is what the recompiler makes now"""
        text, _ = dsp_recomp.generate(dsp_recomp.rom_words(), 0x8000, 'Rom')
        with open(os.path.join(LLE, 'aot', 'dsp_rom_aot.cpp'), encoding='utf-8') as fp:
            self.assertTrue(fp.read() == text, 'run: python tools/dsp_recomp.py --rom --out '
                                               'runtime/audio/dsp_lle/aot/dsp_rom_aot.cpp')

    @unittest.skipUnless(CLANG, 'no clang')
    def test_same_as_interpreter(self):
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
            jobs, objs, rows, decls = [], [], [], []
            base = [*CXX, '-std=c++20', '-w', '-fno-strict-aliasing']
            for name, args in (('mix', ['--mix']), ('r1', ['--seed', '1', '--words', '320']),
                               ('r2', ['--seed', '2', '--words', '320']),
                               # (the status bits' border cases, such as subtracting zero)
                               ('e1', ['--edge', '--seed', '1', '--words', '600'])):
                code, src = os.path.join(tmp, name + '.bin'), os.path.join(tmp, name + '.cpp')
                subprocess.run([sys.executable, os.path.join(TEST, 'random_program.py'), '--repo', ROOT,
                                '--out', code, *args], check=True, stdout=subprocess.DEVNULL)
                subprocess.run([sys.executable, os.path.join(TOOLS, 'dsp_recomp.py'), code, '--base', '0',
                                '--name', name, '--chunk', '128', '--apart', '0' if name == 'r1' else '2', '--out', src],
                               check=True, stdout=subprocess.DEVNULL)
                parts = [src, *glob.glob(os.path.join(tmp, name + '_[0-9]*.cpp'))]
                self.assertEqual(len(parts) > 1, name != 'r1')
                decls.append(f'extern const FreeProgram2 {name}_Program2;')
                rows.append(f'{{"{name}", R"({code})", &DSP::Aot::{name}_Program2}},')
                # (as tools/build_game_dll.py builds it)
                jobs += [(part, [*base, '-O2', '-ffreestanding', '-nostdlibinc', '-fno-exceptions', '-fno-rtti',
                                 '-I' + SHIM, '-I' + LLE]) for part in parts]
            with open(os.path.join(tmp, 'programs.inc'), 'w', encoding='utf-8') as fp:
                fp.write('namespace DSP::Aot { ' + ' '.join(decls) + ' }\n'
                         'struct Prog { const char* name; const char* file; const DSP::Aot::FreeProgram2* prog; };\n'
                         'static const Prog kProgs[] = {' + ''.join(rows) + '};\n')
            for src in glob.glob(os.path.join(LLE, 'Core', '**', '*.cpp'), recursive=True):
                jobs.append((src, [*base, '-O1', '-I' + LLE]))
            jobs.append((os.path.join(LLE, 'aot', 'dsp_aot.cpp'), [*base, '-O1', '-I' + LLE]))
            jobs.append((os.path.join(LLE, 'aot', 'dsp_rom_aot.cpp'), [*base, '-O1', '-I' + SHIM, '-I' + LLE]))
            jobs.append((os.path.join(TEST, 'main.cpp'), [*base, '-O1', '-I' + tmp, '-I' + LLE]))

            def build(job):
                obj = os.path.join(tmp, os.path.basename(job[0]) + '.o')
                r = subprocess.run([*job[1], '-c', job[0], '-o', obj], capture_output=True, text=True)
                return obj, r.returncode, r.stderr
            with ThreadPoolExecutor(os.cpu_count() or 2) as ex:
                for obj, rc, err in ex.map(build, jobs):
                    self.assertEqual(rc, 0, f'{obj}: {err[-3000:]}')
                    objs.append(obj)
            exe = os.path.join(tmp, 'dsp_test.exe')
            r = subprocess.run([*CXX, *objs, '-o', exe], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-3000:])
            r = subprocess.run([exe, 'test', '2000'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout[-3000:])
            self.assertIn('PASSED', r.stdout)


if __name__ == '__main__':
    unittest.main()
