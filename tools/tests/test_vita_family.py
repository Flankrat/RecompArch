# SPDX-License-Identifier: GPL-3.0-or-later
"""The whole way of a Vita game but for the hub: a .vpk of ours (vita_family.c, made by vita_program.py) is looked at as the hub does it
(vita_package.h), built by the hub's build step (tools/library_cores/core_vita.py) and played by the family's library (runtime/vita/vita_family.cpp)
in tools/vita_test/vita_play.cpp: picture, sound, buttons, touch, its own file, saves, pause, stop at any moment, and what is said when it fails.

    RECOMP_VITA_STOPS=<n>   how many different moments the program that saves without a pause is stopped at (default 24)
"""
import os
import re
import struct
import subprocess
import sys
import tempfile
import types
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.dirname(HERE)
RUNTIME = os.path.join(TOOLS, '..', 'runtime')
sys.path[:0] = [HERE, TOOLS, os.path.join(TOOLS, 'library_cores')]
import build_game_dll  # noqa: E402
import core_vita  # noqa: E402
import vita_program  # noqa: E402
from cxx_compiler import find_cxx  # noqa: E402

LIBRARY = ('vita/vita_family.cpp', 'vita/cpu/vita_code.cpp', 'arm/arm_functions.cpp', 'arm/arm_vfp.cpp',
           *(f'vita/kernel/vita_{n}.cpp' for n in ('clock', 'devices', 'files', 'functions', 'guard', 'gxm', 'gxm_drawing', 'kernel', 'memory', 'more', 'sync')),
           *(f'vita/gpu/vita_{n}.cpp' for n in ('card', 'known', 'shader')))
A, B, X, Y, UP, START, SELECT = 0x1000, 0x2000, 0x4000, 0x8000, 1, 0x10, 0x20         # XInput's

LOOK = '''
#include <cstdio>
#include <fstream>
#include <iterator>
#include "vita/vita_package.h"
int main(int, char** v)
{
    std::ifstream in(v[1], std::ios::binary);
    const std::vector<uint8_t> file((std::istreambuf_iterator<char>(in)), {});
    std::string title;
    const vita::PackageKind kind = vita::LookAtPackage({file.data(), file.size()}, &title);
    std::printf("%d [%s]\\n", (int)kind, title.c_str());
}
'''


def run(command, what):
    r = subprocess.run(command, capture_output=True, text=True, errors='replace')
    if r.returncode:
        raise AssertionError(f'{what}: {r.stdout[-1000:]}{r.stderr[-3000:]}')


class FamilyTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.cxx = find_cxx()
        if not cls.cxx or 'clang' not in os.path.basename(cls.cxx[0]) or not build_game_dll.own_target():
            raise unittest.SkipTest('needs an x86-64 PC with clang')
        d = tempfile.TemporaryDirectory(prefix='vita-family-', ignore_cleanup_errors=True)
        cls.addClassCleanup(d.cleanup)
        cls.dir = d.name
        path = lambda name: os.path.join(cls.dir, name)
        try:
            cls.game = vita_program.package(cls.cxx, os.path.join(HERE, 'vita_family.c'), path('game.vpk'), {'Data/Hello.txt': b'hello from app0', 'readme.txt': b'x'}, title='A Test')
        except vita_program.NoCompiler:
            raise unittest.SkipTest('this clang does not build for ARM')
        cls.steps = []
        cls.library = path('game.dll')
        said = cls.build(cls.game, cls.library)
        if said:
            raise AssertionError(said)
        flags = [*cls.cxx, '-std=c++20', '-O2', '-w', '-I', RUNTIME]
        windows = os.name == 'nt'
        cls.family = path('family.dll')
        objects = []
        for name in LIBRARY:
            objects.append(path(os.path.basename(name) + '.o'))
            run([*flags, *([] if windows else ['-fPIC']), '-frounding-math', '-ffp-contract=off', '-DNOMINMAX', '-c', os.path.join(RUNTIME, *name.split('/')), '-o', objects[-1]], name)
        run([*cls.cxx, '-shared', *objects, '-o', cls.family, *(['-luser32'] if windows else ['-ldl', '-lpthread'])], 'the family')
        cls.play_exe, cls.look_exe = path('vita_play.exe'), path('look.exe')
        run([*flags, os.path.join(TOOLS, 'vita_test', 'vita_play.cpp'), '-o', cls.play_exe, *([] if windows else ['-ldl', '-lpthread'])], 'vita_play')
        with open(path('look.cpp'), 'w', encoding='utf-8') as f:
            f.write(LOOK)
        run([*flags, path('look.cpp'), '-o', cls.look_exe], 'look')

    @classmethod
    def build(cls, game, library, missed=None, work='work'):
        """As the hub does it -> what it says is wrong, or None"""
        job = types.SimpleNamespace(rom=game, out=library, work=os.path.join(cls.dir, work), missed=missed, llvm=build_game_dll.find_llvm(None), target=build_game_dll.own_target(),
                                    jobs=2, stamp='a stamp', progress=lambda *step: cls.steps.append(step))
        return core_vita.CORE['build'](job)

    def setUp(self):
        self.folder = os.path.join(self.dir, self._testMethodName)
        os.mkdir(self.folder)

    def play(self, script, game=None, library=None, code=0):
        """-> what was said, line by line"""
        path = os.path.join(self.folder, 'script.txt')
        with open(path, 'w', encoding='utf-8') as f:
            f.write(script)
        r = subprocess.run([self.play_exe, self.family, game or self.game, library or self.library, self.folder, path], capture_output=True, text=True, errors='replace', timeout=300)
        self.assertEqual(r.returncode, code, r.stdout[-3000:] + r.stderr[-1000:])
        return r.stdout.splitlines()

    def saved(self, name):
        with open(os.path.join(self.folder, 'saves', 'vita', 'ux0', 'data', name), 'rb') as f:
            return f.read()

    def pixels(self, name):
        with open(os.path.join(self.folder, name), 'rb') as f:
            head, body = f.read().split(b'255\n', 1)
        self.assertEqual(head, b'P6 960 544 ')
        return lambda x, y: tuple(body[3 * (960 * y + x):3 * (960 * y + x) + 3])

    def test_plays(self):
        """Picture, sound, buttons, sticks, both touch surfaces, its own file, a pause and a save, then the save at the next start"""
        shot = os.path.join(self.folder, 'a.ppm')
        lines = self.play(f'pad 5 {A:x}\npad 10 {B:x} 0 0 -32768 32767 32767 -32768\npad 15 0 200 0\ntouch 15 0.5 0.5\npicture 30 {shot}\ntouch 40 off\npad 40 {A:x}\npause 50 300\nstop 60\n')
        for wanted in ('text: hello from app0', 'presses so far: 0', 'press 1', 'press 2', 'sticks 0 0 255 255', 'touch 720 136, back 1 at 480', 'stopped'):
            self.assertIn(wanted, lines)
        at = self.pixels(shot)
        self.assertEqual([at(100, 200), at(900, 200), at(100, 500), at(720, 136)], [(255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 255)])
        # (a square wave from the first tenth of a second on: nothing in it is silent)
        frames, seconds, loud = re.search(r'^\[end: 0, (\d+) pictures, sound ([\d.]+) s, (\d+) loud', lines[-1]).groups()
        self.assertGreater(int(loud), 2 * 48000 * (int(frames) - 10) / 60)
        self.assertAlmostEqual(float(seconds), int(frames) / 59.94, delta=0.1)
        self.assertEqual(self.saved('presses.txt'), struct.pack('<I', 2))
        self.assertIn('presses so far: 2', self.play('stop 5\n'))

    def test_ends(self):
        """By itself; waiting for ever, which is no end; at an address where it has no memory"""
        self.assertIn('the program ended with code 7', self.play(f'pad 5 {START:x}\n'))
        self.assertIn('stopped', self.play(f'pad 5 {UP:x}\nstop 20\n'))
        lines = self.play(f'pad 5 {Y:x}\n')
        self.assertIn("The game stopped: it used memory it doesn't have, at 12345678 (thread main).", lines)

    def test_missed_code(self):
        """A place that wasn't found when the game was built is written down once, and the next build has it"""
        lines = self.play(f'pad 5 {X:x}\n')
        self.assertTrue(any('build the game again' in line for line in lines), lines)
        missed = os.path.join(self.folder, 'missed_code.txt')
        with open(missed, encoding='utf-8') as f:
            places = f.read().split()
        self.assertEqual(len(places), 1)
        self.play(f'pad 5 {X:x}\n')
        with open(missed, encoding='utf-8') as f:
            self.assertEqual(f.read().split(), places)
        library = os.path.join(self.folder, 'again.dll')
        self.assertIsNone(self.build(self.game, library, missed, work='again'))
        lines = self.play(f'pad 5 {X:x}\nstop 15\n', library=library)
        self.assertIn('far away: 42', lines)

    def test_stopped_while_saving(self):
        """A program that saves without a pause, stopped at many different moments: each file is whole, the old one or the new one"""
        times = int(os.environ.get('RECOMP_VITA_STOPS', '24'))
        for n in range(times):
            lines = self.play(f'pad 2 {SELECT:x}\nstop {6 + n % 5} {n * 977 % 16667}\n')
            self.assertTrue(any(line.startswith('stopped in') for line in lines), lines)
            whole, place = self.saved('whole.bin'), self.saved('place.bin')
            self.assertEqual((len(whole), len(place)), (65536, 8192), n)
            self.assertEqual((len(set(struct.unpack('<16384I', whole))), len(set(struct.unpack('<2048I', place)))), (1, 1), n)
            self.assertFalse(os.path.exists(os.path.join(self.folder, 'saves', 'vita', '.unfinished')))

    def test_killed_while_saving(self):
        """The same when the whole process is ended from outside, as when the PC goes off"""
        for n in range(8):
            script = os.path.join(self.folder, 'script.txt')
            with open(script, 'w', encoding='utf-8') as f:
                f.write(f'pad 2 {SELECT:x}\n')
            p = subprocess.Popen([self.play_exe, self.family, self.game, self.library, self.folder, script], stdout=subprocess.PIPE, text=True)
            for line in p.stdout:
                if line.startswith('presses'):
                    break
            try:
                p.wait(0.4 + n * 0.0371)
            except subprocess.TimeoutExpired:
                pass
            p.kill()
            p.stdout.close()
            p.wait()
            for name, size in (('whole.bin', 16384), ('place.bin', 2048)):
                if os.path.exists(os.path.join(self.folder, 'saves', 'vita', 'ux0', 'data', name)):
                    data = self.saved(name)
                    self.assertEqual(len(data), 4 * size, n)
                    self.assertEqual(len(set(struct.unpack(f'<{size}I', data))), 1, n)

    def test_refused(self):
        """What the player is told when the game's library isn't there, is another game's, or is no library at all"""
        other = os.path.join(self.folder, 'other.vpk')
        vita_program.package(self.cxx, os.path.join(HERE, 'vita_family.c'), other, title='Another')
        self.assertIn("refused: The game's code was built from another file. Build it again.", self.play('', game=other, code=1))
        self.assertIn("refused: The game's code isn't built yet. Build it, then play.", self.play('', library=os.path.join(self.folder, 'none.dll'), code=1))
        broken = os.path.join(self.folder, 'broken.dll')
        with open(broken, 'wb') as f:
            f.write(b'no library')
        self.assertIn("refused: The game's code can't be opened. Build it again.", self.play('', library=broken, code=1))

    def test_build(self):
        """The game's own files lie beside the library under the names they were given; an encrypted game and other files get a sentence"""
        with open(os.path.join(self.library + '.files', 'Data', 'Hello.txt'), 'rb') as f:
            self.assertEqual(f.read(), b'hello from app0')
        self.assertFalse(os.path.exists(os.path.join(self.library + '.files', 'eboot.bin')))
        self.assertEqual({s[0] for s in self.steps}, {1, 2})
        locked, out = os.path.join(self.folder, 'locked.vpk'), os.path.join(self.folder, 'x.dll')
        vita_program.package(self.cxx, os.path.join(HERE, 'vita_family.c'), locked, secrecy=1)
        self.assertEqual(self.build(locked, out, work='locked'), 'This game is encrypted. RecompArch plays PlayStation Vita homebrew (.vpk) that is not encrypted.')
        self.assertFalse(os.path.exists(out))
        nothing = os.path.join(self.folder, 'nothing.vpk')
        with open(nothing, 'wb') as f:
            f.write(b'PK\3\4 no zip')
        self.assertIn("This file can't be used", self.build(nothing, out, work='nothing'))
        look = lambda path: subprocess.run([self.look_exe, path], capture_output=True, text=True).stdout.strip()
        self.assertEqual([look(p) for p in (self.game, locked, nothing)], ['2 [A Test]', '1 []', '0 []'])
        # cut off anywhere, or with a byte changed: an answer, never a crash
        with open(self.game, 'rb') as f:
            data = f.read()
        for n in range(24):
            hurt = bytearray(data[:len(data) * n // 24] if n % 2 else data)
            if hurt:
                hurt[n * 7919 % len(hurt)] ^= 0xFF
            with open(nothing, 'wb') as f:
                f.write(hurt)
            self.assertRegex(look(nothing), r'^[012] \[.*\]$')

    def test_names_its_files(self):
        """Every file the build step names is there, and none is missing that it includes or imports"""
        top = os.path.join(TOOLS, '..')
        named = set(core_vita.CORE['files'])
        for name in named:
            self.assertTrue(os.path.isfile(os.path.join(top, name)), name)
        used = {os.path.relpath(m.__file__, top).replace(os.sep, '/') for m in list(sys.modules.values())
                if getattr(m, '__file__', None) and re.search(r'[/\\]tools[/\\](arm|vita)[/\\]', m.__file__)}
        self.assertEqual(sorted(used - named - {'tools/vita/known_shaders.py'}), [])
        for folder, _, files in os.walk(os.path.join(self.dir, 'work', 'objs')):
            for name in files:
                if name.endswith('.d'):
                    with open(os.path.join(folder, name), encoding='utf-8') as f:
                        for path in re.findall(r'\S*[/\\]runtime[/\\]\S+', f.read()):
                            path = 'runtime/' + re.split(r'[/\\]runtime[/\\]', path)[-1].replace('\\', '/')
                            self.assertIn(path, named)


if __name__ == '__main__':
    unittest.main()
