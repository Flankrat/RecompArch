# SPDX-License-Identifier: GPL-3.0-or-later
"""The whole way of a Vita game but for the hub: a .vpk of ours (vita_family.c, made by vita_program.py) is looked at as the hub does it
(vita_package.h), built by the hub's build step (tools/library_cores/core_vita.py) and played by the family's library (runtime/vita/vita_family.cpp)
in tools/vita_test/vita_play.cpp: picture, sound, buttons, touch, its own file, saves, pause, stop at any moment, and what is said when it fails.

    RECOMP_VITA_FAMILY=<file>  the family's library, built already (else it is built here, which takes a while)
    RECOMP_VITA_STOPS=<n>   how many different moments the program that saves without a pause is stopped at (default 24)
"""
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import types
import unittest
import zipfile
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.dirname(HERE)
RUNTIME = os.path.join(TOOLS, '..', 'runtime')
sys.path[:0] = [HERE, TOOLS, os.path.join(TOOLS, 'library_cores')]
import build_game_dll  # noqa: E402
import core_vita  # noqa: E402
import vita_program  # noqa: E402
from cxx_compiler import find_cxx  # noqa: E402

LIBRARY = ('vita/vita_family.cpp', 'vita/cpu/vita_code.cpp', 'arm/arm_functions.cpp', 'arm/arm_vfp.cpp',
           *(f'vita/kernel/vita_{n}.cpp' for n in ('clock', 'devices', 'files', 'font', 'functions', 'guard', 'gxm', 'gxm_drawing', 'kernel', 'memory', 'more', 'sync')),
           *(f'vita/gpu/vita_{n}.cpp' for n in ('card', 'known', 'shader')))
A, B, X, Y, UP, DOWN, LEFT, RIGHT, START, SELECT, LB, RB = 0x1000, 0x2000, 0x4000, 0x8000, 1, 2, 4, 8, 0x10, 0x20, 0x100, 0x200         # XInput's
MISSING = "notice: Not everything is there: This game uses something RecompArch doesn't have for the Vita yet, so parts may be missing."

LOOK = '''
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include "vita/vita_package.h"
int main(int, char** v)
{
    std::ifstream in(v[1], std::ios::binary);
    const std::vector<uint8_t> file((std::istreambuf_iterator<char>(in)), {});
    std::string title;
    // (v[2]: only so many bytes of it are at hand; a copy of just these, so that a checker sees who reads on)
    const std::vector<uint8_t> there(file.begin(), v[2] ? file.begin() + std::min<ptrdiff_t>(std::atoi(v[2]), (ptrdiff_t)file.size()) : file.end());
    const vita::PackageKind kind = vita::LookAtPackage({there.data(), there.size()}, &title, file.size());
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
        cls.family = os.environ.get('RECOMP_VITA_FAMILY') or path('family.dll')
        if not os.path.exists(cls.family):
            objects = [path(os.path.basename(name) + '.o') for name in LIBRARY]
            with ThreadPoolExecutor(4) as pool:
                list(pool.map(lambda name, made: run([*flags, *([] if windows else ['-fPIC']), '-frounding-math', '-ffp-contract=off', '-DNOMINMAX', '-DVITA_CHECKS', '-c',
                                                      os.path.join(RUNTIME, *name.split('/')), '-o', made], name), LIBRARY, objects))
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

    def play(self, script, game=None, library=None, code=0, **more):
        """-> what was said, line by line. A full PC can hold a stop up for the five seconds that the hub waits (seen: 5.2 s with 28 busy threads):
        then it is played again, a few times. A program that really doesn't stop doesn't do so in any of them"""
        path = os.path.join(self.folder, 'script.txt')
        with open(path, 'w', encoding='utf-8') as f:
            f.write(script)
        for _ in range(4):
            r = subprocess.run([self.play_exe, self.family, game or self.game, library or self.library, self.folder, path], capture_output=True, text=True, errors='replace', timeout=300, **more)
            if r.returncode != 4 or 'stop() took too long' not in r.stdout:
                break
        self.assertEqual(r.returncode, code, r.stdout[-3000:] + r.stderr[-1000:])
        return r.stdout.splitlines()

    def quickest(self, limit, play):
        """What play() -> lines says when its stop took less than `limit` ms. A busy PC makes a stop longer, never shorter: so one of a few has to be
        in time, and one that waits too long by itself never is"""
        times = []
        for _ in range(6):
            lines = play()
            times.append(int(next(re.search(r'\d+', line)[0] for line in lines if line.startswith('stopped in'))))
            if times[-1] < limit:
                return lines
        self.fail(f'each stop took longer than {limit} ms: {times}')

    def place(self, name):
        return os.path.join(self.folder, 'saves', 'vita', 'ux0', 'data', name)

    def saved(self, name):
        with open(self.place(name), 'rb') as f:
            return f.read()

    def kill(self, script, pictures, microseconds=0):
        """Plays, and ends the whole process from outside at this picture of the program (or so long after it). Not after a fixed time: on a busy PC
        the program may not have got anywhere by then"""
        path = os.path.join(self.folder, 'script.txt')
        with open(path, 'w', encoding='utf-8') as f:
            f.write(script + f'tell {pictures}\n')
        p = subprocess.Popen([self.play_exe, self.family, self.game, self.library, self.folder, path], stdout=subprocess.PIPE, text=True)
        told = any(line == 'told\n' for line in p.stdout)
        time.sleep(microseconds / 1e6)
        p.kill()
        p.stdout.close()
        p.wait()
        self.assertTrue(told, 'the program ended before that picture')

    def whole(self, size, *names):
        """Each of these files, if it is there, has this size and holds one number"""
        for name in names:
            if os.path.exists(self.place(name)):
                data = self.saved(name)
                self.assertEqual((name, len(data), len(set(struct.unpack(f'<{len(data) // 4}I', data)))), (name, size, 1))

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
        self.assertIn("notice: The game stopped: it used memory it doesn't have, at 12345678 (thread main).", lines)

    def test_says_what_is_missing(self):
        """A function we haven't got, after which the program waits for ever: the player hears of it, once. One that only waits says nothing"""
        lines = self.play(f'pad 5 {RB:x}\nstop 40\n')
        self.assertEqual(lines.count(MISSING), 1, lines)
        self.assertIn('[vita] not there yet: sceAvPlayerInit', lines)
        self.assertNotIn(MISSING, self.play(f'pad 5 {UP:x}\nstop 20\n'))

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
        lines = self.play(f'pad 5 {X:x}\npad 8 {LB:x}\n', library=library)
        self.assertIn('far away: 42', lines)
        # and one in Thumb code, which the list says with the lowest bit
        with open(missed, encoding='utf-8') as f:
            both = f.read().split()
        self.assertEqual((both[:1], len(both), int(both[-1], 16) & 1), (places, 2, 1))
        self.assertIsNone(self.build(self.game, library, missed, work='again'))
        lines = self.play(f'pad 5 {X:x}\npad 8 {LB:x}\nstop 15\n', library=library)
        self.assertIn('far away: 42', lines)
        self.assertIn('far away in Thumb: 43', lines)

    def test_stopped_while_saving(self):
        """Programs that save without a pause, stopped at many different moments: each file is whole, the old one or the new one. One saves at once,
        one takes a picture's time for each piece, and removes the old file first or not"""
        times = int(os.environ.get('RECOMP_VITA_STOPS', '24'))
        for n in range(times):
            slow = n % 2
            lines = self.play(f'pad 2 {SELECT | (DOWN if slow else 0):x}\nstop {(20 if slow else 6) + n % 17} {n * 977 % 16667}\n')
            self.assertTrue(any(line.startswith('stopped in') for line in lines), lines)
            self.whole(65536, 'whole.bin'), self.whole(8192, 'place.bin'), self.whole(6144, 'slow.bin', 'anew.bin')
            for name in ('slow.bin', 'anew.bin') if slow and n > 2 else () if slow else ('whole.bin', 'place.bin'):
                self.assertTrue(os.path.exists(self.place(name)), (n, name, lines))
            self.assertFalse(os.path.exists(os.path.join(self.folder, 'saves', 'vita', '.unfinished')))

    def test_stop_does_not_wait_for_the_graphics_card(self):
        """Putting the card away takes six seconds here. Stop still says in time that the game is through (play: else 'stop() took too long')"""
        lines = self.play(f'pad 5 {DOWN:x}\nstop 12\n', env={**os.environ, 'RECOMP_TEST_SLOW_GRAPHICS': '6000'})
        self.assertTrue(any(line.startswith('stopped in') for line in lines), lines)

    def test_killed_while_saving(self):
        """The same when the whole process is ended from outside, as when the PC goes off"""
        there = set()
        for n in range(int(os.environ.get('RECOMP_VITA_STOPS', '24'))):
            self.kill(f'pad 2 {SELECT | (DOWN if n % 2 else 0):x}\n', 24 + n * 9 // 4, n * 977 % 16667)
            self.whole(65536, 'whole.bin'), self.whole(8192, 'place.bin'), self.whole(6144, 'slow.bin', 'anew.bin')
            now = {name for name in ('whole.bin', 'place.bin', 'slow.bin', 'anew.bin') if os.path.exists(self.place(name))}
            self.assertEqual(there - now, set(), n)             # (what was there once doesn't go away)
            there = now
        self.assertEqual(len(there), 4)

    def test_stop_lets_a_save_through(self):
        """Stopped in the middle of a save that takes its time: the program runs on until it is done"""
        begun = 0
        for n in range(16):
            if begun == 8:
                break
            if os.path.exists(self.place('once.bin')):
                os.remove(self.place('once.bin'))
            lines = self.play(f'pad 5 {DOWN:x}\nstop {6 + n % 5} {n * 2003 % 16667}\n')
            if not any(line.startswith('begins') for line in lines):
                continue            # (a busy PC: the button came too late for this stop)
            begun += 1
            self.assertTrue(any(line.startswith('saved') for line in lines), lines)
            self.assertEqual(len(self.saved('once.bin')), 6144)
            self.whole(6144, 'once.bin')
        self.assertGreater(begun, 4)
        # one that rests for three seconds in the middle, over an older one: ended there, the older one stays
        old = self.saved('once.bin')
        self.kill(f'pad 7 {A | DOWN:x}\n', 144)
        self.assertEqual(self.saved('once.bin'), old)

    def test_a_file_that_stays_open(self):
        """A log that is written at each picture and never closed: all of it is there after a stop, nearly all when the process is ended"""
        def play():
            if os.path.exists(self.place('log.bin')):
                os.remove(self.place('log.bin'))
            return self.play(f'pad 5 {LEFT:x}\nstop 200\n')
        self.quickest(1000, play)
        data = self.saved('log.bin')
        there = struct.unpack(f'<{len(data) // 4}I', data)
        self.assertEqual(there, tuple(range(1, len(there) + 1)))
        self.assertGreater(len(there), 190)
        os.remove(self.place('log.bin'))
        self.kill(f'pad 5 {LEFT:x}\n', 240)
        data = self.saved('log.bin')
        there = struct.unpack(f'<{len(data) // 4}I', data)
        self.assertEqual(there, tuple(range(1, len(there) + 1)))
        self.assertGreater(len(there), 40)

    def test_a_log_begun_anew_over_an_older_one(self):
        """Begun empty over an older file and never closed: it may be half a save, so the older one stays, after a stop and after a kill"""
        os.makedirs(os.path.dirname(self.place('x')))
        old = b'the old one, whole' * 1000
        for how in ('stop', 'kill'):
            with open(self.place('log.bin'), 'wb') as f:
                f.write(old)
            self.play(f'pad 5 {LEFT:x}\nstop 420\n') if how == 'stop' else self.kill(f'pad 5 {LEFT:x}\n', 480)
            self.assertEqual(self.saved('log.bin'), old, how)
        # after half a minute it is no save any more, if it isn't the shorter one
        with open(self.place('log.bin'), 'wb') as f:
            f.write(b'old!')
        self.kill(f'pad 5 {LEFT:x}\n', 2400)
        data = self.saved('log.bin')
        self.assertEqual(struct.unpack(f'<{len(data) // 4}I', data), tuple(range(1, len(data) // 4 + 1)))
        self.assertGreater(len(data) // 4, 900)

    def test_saves_that_never_end(self):
        """Stopped while the program sleeps in the middle of a save, picture by picture: changed in place, removed and not written anew, and one that
        follows a long rest in a file that stays open. What was whole stays"""
        os.makedirs(os.path.dirname(self.place('x')))
        # (stopped so many pictures after the program has said that it waits)
        for button, name, stop, wanted in ((UP, 'rests.bin', 50, 7), (UP, 'rests.bin', 190, 7), (DOWN, 'gone.bin', 30, 7), (RIGHT, 'later.bin', 50, 1), (RIGHT, 'later.bin', 170, 1)):
            def play():
                with open(self.place(name), 'wb') as f:
                    f.write(struct.pack('<I', 7) * 2048)
                lines = self.play(f'pad 5 {B | button:x}\nsaid begun\nstop {stop}\n')
                self.assertIn('begun', lines)
                self.assertEqual(self.saved(name), struct.pack('<I', wanted) * 2048, (name, stop))
                return lines
            self.quickest(2500, play)

    def test_saved_often_into_an_open_file(self):
        """All of it every two seconds, never closed: after a stop and after a kill one of the last saves is there, whole"""
        os.makedirs(os.path.dirname(self.place('x')))
        for how in ('stop', 'kill'):
            with open(self.place('often.bin'), 'wb') as f:
                f.write(struct.pack('<I', 0) * 2048)
            self.play(f'pad 5 {B | LEFT:x}\nstop 1200\n') if how == 'stop' else self.kill(f'pad 5 {B | LEFT:x}\n', 1200)
            self.whole(8192, 'often.bin')
            self.assertGreater(struct.unpack('<I', self.saved('often.bin')[:4])[0], 4, how)
        # begun empty over an older one that is as long: not before half a minute, and then in spite of the short rests
        for seconds, least, most in ((14, 0, 0), (42, 10, 30)):
            with open(self.place('empty.bin'), 'wb') as f:
                f.write(struct.pack('<I', 0) * 2048)
            self.kill(f'pad 5 {B | LB:x}\n', seconds * 60)
            self.whole(8192, 'empty.bin')
            number = struct.unpack('<I', self.saved('empty.bin')[:4])[0]
            self.assertTrue(least <= number <= most, (seconds, number))

    def test_begun_anew_while_the_last_is_still_open(self):
        """A program that forgets to close its save and begins the next one: half of that never takes the place of the whole one, and once it is closed it is there"""
        for how in ('stop', 'kill', 'closed'):
            if os.path.exists(self.place('twice.bin')):
                os.remove(self.place('twice.bin'))      # (each from the beginning: a whole one from the round before would rightly stay)
            lines = []
            if how == 'kill':
                self.kill(f'pad 5 {B | RB:x}\n', 660)
            else:
                lines = self.play(f'pad 5 {B | RB:x}\nstop {900 if how == "closed" else 660}\n')
                self.assertIn('closed' if how == 'closed' else 'begun', lines)
            # (after Stop the program runs on without a pace, so it may come through its rest and close the next one: then that one is there)
            self.assertEqual(self.saved('twice.bin'), struct.pack('<I', 2 if 'closed' in lines else 1) * 2048, how)

    def test_saved_while_it_is_read(self):
        """The program has its old save open for reading, and looks at the new one while it writes it: the new one is there all the same"""
        os.makedirs(os.path.dirname(self.place('x')))
        for how in ('stop', 'kill'):
            with open(self.place('held.bin'), 'wb') as f:
                f.write(b'the old one')
            if how == 'stop':
                self.assertTrue(any(line.startswith('held 1 ') for line in self.play(f'pad 5 {RIGHT:x}\nstop 30\n')))
            else:
                self.kill(f'pad 5 {RIGHT:x}\n', 120)
            self.assertEqual(len(self.saved('held.bin')), 4, how)
        self.assertEqual(os.listdir(os.path.dirname(self.place('x'))), ['held.bin'])

    @unittest.skipIf(os.name != 'nt', 'nobody can hold a file so on Linux')
    def test_saved_while_another_program_holds_it(self):
        """Another program lets nobody replace the old save: the player hears of it, the new one is kept, and in its place at the next start"""
        os.makedirs(os.path.dirname(self.place('x')))
        with open(self.place('presses.txt'), 'wb') as f:
            f.write(struct.pack('<I', 5))
        with open(self.place('presses.txt'), 'rb'):         # (Python doesn't allow it)
            lines = self.play(f'pad 5 {DOWN:x}\nstop 8\n')
            self.assertFalse(any(line.startswith("notice: The game's save") for line in lines), lines)       # (another file)
            with open(self.place('once.bin'), 'rb'):
                lines = self.play(f'pad 5 {DOWN:x}\nstop 8\n')
                self.assertEqual(sum(line.startswith("notice: The game's save") for line in lines), 1, lines)
                # still held at the next start: the program gets the newer one, and it stays
                lines = self.play('stop 5\n')
                self.assertTrue(any("still can't take its place" in line for line in lines), lines)
        old = self.saved('once.bin')
        self.assertEqual(len([n for n in os.listdir(os.path.dirname(self.place('x'))) if '.unsaved-' in n]), 1)
        self.assertIn('[vita] the save once.bin from last time is in its place now', self.play('stop 5\n'))
        self.assertEqual(sorted(os.listdir(os.path.dirname(self.place('x')))), ['once.bin', 'presses.txt'])
        self.assertEqual((len(old), len(self.saved('once.bin'))), (6144, 6144))

    @unittest.skipIf(os.name != 'nt', 'nobody can hold a file so on Linux')
    def test_saved_while_a_scanner_reads(self):
        """As a virus scanner does: somebody opens each copy as soon as the program closes it, and lets nobody write or rename it for a moment"""
        import ctypes
        import threading
        from ctypes import wintypes
        kernel32 = ctypes.WinDLL('kernel32')
        kernel32.CreateFileW.restype = wintypes.HANDLE
        kernel32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID, wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
        kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
        folder, over, seen, held = os.path.join(self.folder, 'saves', 'vita', '.unfinished'), [], set(), [0]

        def scan():
            while not over:
                try:
                    names = os.listdir(folder)
                except OSError:
                    continue
                for name in set(names) - seen:
                    handle = kernel32.CreateFileW(os.path.join(folder, name), 0x80000000, 1, None, 3, 0, None)          # to read; others may only read
                    if handle not in (None, wintypes.HANDLE(-1).value):
                        held[0] += 1
                        seen.add(name)          # (once each, as a scanner does)
                        time.sleep(0.1)
                        kernel32.CloseHandle(handle)
        scanner = threading.Thread(target=scan)
        scanner.start()
        try:
            for n in range(8):
                seen.clear()
                lines = self.play(f'pad 2 {SELECT:x}\nstop {90 + n}\n')
                self.assertFalse(any(line.startswith("notice: The game's save") for line in lines), lines)
                self.whole(65536, 'whole.bin'), self.whole(8192, 'place.bin')
                for name in ('whole.bin', 'place.bin'):         # (the program counts its pictures: the last saves are there, not some from the beginning)
                    self.assertGreater(struct.unpack('<I', self.saved(name)[:4])[0], 60, (n, name))
        finally:
            over.append(1)
            scanner.join()
        print(f'the scanner held {held[0]} copies', file=sys.stderr)
        self.assertGreater(held[0], 0)

    @unittest.skipIf(os.name == 'nt', 'Windows has no such limit')
    def test_full_disk(self):
        """No file may grow over 40,000 bytes: the save of 65,536 fails, and the one from before stays"""
        import resource
        self.play(f'pad 2 {SELECT:x}\nstop 8\n')
        old = self.saved('whole.bin')
        # (Python ignores the signal such a write sends, and hands that on)
        lines = self.play(f'pad 2 {SELECT:x}\nstop 8\n', restore_signals=False, preexec_fn=lambda: resource.setrlimit(resource.RLIMIT_FSIZE, (40000, 40000)))
        self.assertEqual(self.saved('whole.bin'), old)
        self.assertEqual(sum(line.startswith("notice: The game's save") for line in lines), 1, lines)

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
        look = lambda path, *most: subprocess.run([self.look_exe, path, *map(str, most)], capture_output=True, text=True).stdout.strip()
        self.assertEqual([look(p) for p in (self.game, locked, nothing)], ['2 [A Test]', '1 []', '0 []'])
        # only the first part of a large file: its list of files, at its end, isn't there
        for path, encrypted in ((self.game, 0), (locked, 1)):
            big = os.path.join(self.folder, 'big.vpk')
            shutil.copy(path, big)
            with zipfile.ZipFile(big, 'a') as z:
                z.writestr('data/big', bytes(200000))
            self.assertEqual(look(big, 100000), '1 []' if encrypted else '2 [A Test]')
        self.assertEqual(look(self.game, 40), '2 []')           # (its first name only)
        with zipfile.ZipFile(big, 'w') as z:
            z.writestr('readme.txt', bytes(200000))
        self.assertEqual(look(big, 100000), '0 []')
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
            self.assertRegex(look(nothing, n * 997 % (len(hurt) + 1)), r'^[012] \[.*\]$')

    def test_the_games_own_files(self):
        """Names that would leave the folder or that a PC can't have are left out; too much, or names that clash, get a sentence, and nothing stays"""
        game, out = os.path.join(self.folder, 'g.vpk'), os.path.join(self.folder, 'g.dll')
        files = {'../out.txt': b'1', 'a/../../out.txt': b'2', 'a/NUL': b'3', 'com1.txt': b'4', 'a/b.txt': b'5', 'x' * 300: b'6', 'a/c:d': b'7'}
        vita_program.package(self.cxx, os.path.join(HERE, 'vita_family.c'), game, files)
        self.assertIsNone(self.build(game, out, work='own'))
        found = sorted(os.path.relpath(os.path.join(d, n), out + '.files').replace(os.sep, '/') for d, _, names in os.walk(out + '.files') for n in names)
        self.assertEqual(found, ['a/b.txt', 'sce_sys/param.sfo'])
        self.assertFalse(os.path.exists(os.path.join(self.folder, 'out.txt')) or os.path.exists(os.path.join(self.dir, 'out.txt')))
        most, core_vita.build_vita_game.MOST_FILES = core_vita.build_vita_game.MOST_FILES, 1000
        try:
            vita_program.package(self.cxx, os.path.join(HERE, 'vita_family.c'), game, {'big': bytes(1001)})
            self.assertEqual(self.build(game, out, work='own'), "The game's files are too large.")
        finally:
            core_vita.build_vita_game.MOST_FILES = most
        self.assertEqual(most, 4 << 30)
        vita_program.package(self.cxx, os.path.join(HERE, 'vita_family.c'), game, {'a': b'1', 'a/b': b'2'})
        self.assertIn("The game's own files can't be put on this computer", self.build(game, out, work='own') or '')
        self.assertFalse(os.path.exists(out + '.files.new'))
        self.assertTrue(os.path.exists(os.path.join(out + '.files', 'a', 'b.txt')))         # (the ones from before)

    def test_names_its_files(self):
        """Every file the build step names is there, and none is missing that it includes or imports"""
        top = os.path.join(TOOLS, '..')
        named = {*core_vita.CORE['files'], 'runtime/cpu/game_dll_stack_probe.h'}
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
