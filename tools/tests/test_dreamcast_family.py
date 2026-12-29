# SPDX-License-Identifier: GPL-3.0-or-later
"""The Dreamcast as the program sees it: runtime/dreamcast built as the family's library, a game's code built by
tools/build_rom_code.py as on the player's PC (no C library), both played by a made-up hub (tools/dreamcast_test/
family_main.cpp). The game is a program of our own, tools/dreamcast_test/family.c with how to build it: it says what the
controller holds, shows it as a colour, plays a tone, saves in the memory unit, and ends. On discs: tools/dreamcast_test/disc.c, put
on made-up ones by make_disc.py.

  python -m unittest discover -s tools/tests -p test_dreamcast_family.py -v
"""
import array
import contextlib
import ctypes
import glob
import io
import os
import random
import re
import struct
import subprocess
import sys
import tempfile
import time
import unittest
import wave

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROOT = os.path.dirname(TOOLS)
sys.path[:0] = [TOOLS, os.path.dirname(os.path.abspath(__file__))]
import build_game_dll                   # noqa: E402
import build_rom_code                   # noqa: E402
from cxx_compiler import find_cxx, with_sdk   # noqa: E402
from dreamcast import program           # noqa: E402
from dreamcast_test import make_disc    # noqa: E402

CXX = find_cxx()
FOLDER = os.path.join(TOOLS, 'dreamcast_test')
SAVER = os.path.join(FOLDER, 'saver.elf')
GAME, PLAIN = (os.path.join(FOLDER, 'family' + e) for e in ('.elf', '.bin'))
DISC = os.path.join(FOLDER, 'disc.elf')
WIN = os.name == 'nt'
FLAGS = ['-std=c++20', '-O1', '-Wall', '-Wextra', '-Wno-unused-function', '-Wno-unused-parameter', '-ffp-contract=off',
         '-D_CRT_SECURE_NO_WARNINGS', '-I', os.path.join(ROOT, 'runtime')] + ([] if WIN else ['-fPIC', '-fvisibility=hidden'])
if CXX and 'clang' in os.path.basename(CXX[0]):
    FLAGS += ['-fno-rounding-math', '-fsigned-char']
A, B, X, Y, START, UP, DOWN, LEFT, RIGHT = 0x1000, 0x2000, 0x4000, 0x8000, 0x10, 1, 2, 4, 8


def setUpModule():
    if not CXX:
        raise unittest.SkipTest('needs a C++ compiler')


def pad(picture, buttons=0, *rest):
    return f'--pad={picture}:' + ','.join(str(v) for v in (buttons, *rest, *(0, 0, 0, 0)[len(rest):]))


class Family(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)     # (Windows: a virus scanner may still hold a program)
        t = cls.temp.name
        objects = []
        # (no_packed.cpp: the disc reader without libchdr, which only the CMake build fetches)
        reader = [os.path.join(ROOT, 'runtime', 'disc', f'disc_{n}.cpp') for n in ('image', 'file', 'sheets')] + [os.path.join(FOLDER, 'no_packed.cpp')]
        for source in sorted(glob.glob(os.path.join(ROOT, 'runtime', 'dreamcast', '**', '*.cpp'), recursive=True)) + reader:
            objects.append(os.path.join(t, os.path.basename(source) + '.o'))
            cls.compile(['-c', source, '-o', objects[-1]])
        cls.library = os.path.join(t, 'recomparch_dreamcast.dll' if WIN else 'librecomparch_dreamcast.so')
        cls.compile(['-shared', *objects, '-o', cls.library] + (['-luser32'] if WIN else ['-lm', '-ldl', '-lpthread']))
        cls.hub = os.path.join(t, 'hub.exe')
        cls.compile([os.path.join(FOLDER, 'family_main.cpp'), '-o', cls.hub] + ([] if WIN else ['-ldl', '-lpthread']))
        cls.code = cls.build('game', GAME)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    @classmethod
    def compile(cls, args):
        r = subprocess.run(CXX + FLAGS + args, capture_output=True, text=True)
        if r.returncode:
            raise AssertionError('compiler: ' + (r.stdout + r.stderr)[-6000:])
        if r.stderr.strip():
            print(r.stderr[:3000])

    @classmethod
    def build(cls, name, rom, *options, fails=False):
        """The game's library as the hub builds it; the console's entry is added here until the shared list has it."""
        try:
            build_game_dll.tool(build_game_dll.find_llvm(None), 'ld.lld' if not WIN else 'lld-link')
        except (SystemExit, OSError):
            raise unittest.SkipTest('needs clang and lld') from None
        out = os.path.join(cls.temp.name, name + ('.dll' if WIN else '.so'))
        start = ('import sys; sys.path.insert(0, sys.argv.pop(1)); import build_rom_code as b; from dreamcast import program; '
                 'b.CORES.setdefault("core_dc", program.CORE); sys.exit(b.main())')
        r = subprocess.run([sys.executable, '-B', '-c', start, TOOLS, '--core', 'core_dc', '--rom', rom, '--out', out, '--jobs', '2', *options],
                           capture_output=True, text=True)
        if fails:
            assert r.returncode, r.stdout
            return r.stdout
        if r.returncode:
            raise AssertionError((r.stdout + r.stderr)[-4000:])
        cls.said = r.stdout
        return out

    def folder(self, name):
        path = os.path.join(self.temp.name, 'games é', name)         # (paths are UTF-8, not whatever Windows likes)
        os.makedirs(path, exist_ok=True)
        return path

    def play(self, folder, *options, game=GAME, code=None, status=0, fast=True):
        env = dict(os.environ, RECOMP_DC_CLOCK='fixed', RECOMP_DC_FAST='1' if fast else '0')
        code = self.code if code is None else code
        r = subprocess.run([self.hub, self.library, game, self.folder(folder), *([f'--code={code}'] if code else []), *options],
                           capture_output=True, env=env, timeout=300)
        text = r.stdout.decode('utf-8', 'replace').replace('\r', '')
        self.assertEqual(r.returncode, status, text + r.stderr.decode('utf-8', 'replace'))
        return text

    @staticmethod
    def program_said(text):
        return re.findall(r'^\[dc info\] program: (.*)$', text, re.M)

    def test_from_start_to_end(self):
        """Controller, picture, saves and the end; compiled and interpreted say, show and play the same, from both kinds of file."""
        keys = [pad(5, A), pad(10, UP, 20000, -20000, 9, 250), pad(15, 0, -32768, 32767), pad(20, X), pad(25, A | START)]
        text = self.play('compiled', *keys)
        self.assertEqual(self.program_said(text), [
            'RecompArch Dreamcast family test', 'pad 00000000 80808080', 'pad 00000004 80808080', 'saved 00000001',
            'pad 09FA0010 8080CECE', 'pad 00000000 80800000', 'pad 00000400 80808080', 'hidden B6D41DB9', 'fmac 33800000',
            'pad 0000000C 80808080', 'saved 00000002', 'bye'])
        self.assertIn('the program has ended', text)
        share = float(re.search(r'compiled ([0-9.]+) %', text)[1])
        self.assertGreater(share, 99)
        self.assertRegex(text, r'== 2[56] pictures, the last 320 x 240 in 1\.333, all of them [0-9a-f]{16}, \d+ samples of sound \([0-9a-f]{16}, the loudest 16384\), 0 notices')      # (the tone, not silence)
        same = lambda t: [x for x in t.split('\n') if 'compiled' not in x]
        # (a memory unit that isn't new says another number: each of these runs has a folder of its own)
        interpreted = self.play('interpreted', *keys, '--set=compiled=0')
        self.assertIn('compiled code is switched off', interpreted)
        self.assertEqual(same(interpreted), same(text))
        self.assertEqual(same(self.play('without', *keys, code='')), same(text))
        self.assertEqual(same(self.play('plain', *keys, game=PLAIN)), same(text))
        self.assertGreater(int(re.search(r'(\d+) samples of sound', text)[1]), 25 * 44100 // 61)

    def test_the_demo(self):
        """The machine's own test program (demo.c: interrupts, transfers, floating point, the graphics chip) as a library: it says and
        shows the same as interpreted."""
        demo = os.path.join(FOLDER, 'demo.bin')
        shown = lambda t: (self.program_said(t), re.search(r'all of them [0-9a-f]+', t)[0], re.search(r'\(([0-9a-f]+), the loudest', t)[1])
        options = ['--count=60', '--at=60:stop']
        text = self.play('demo', *options, game=demo, code=self.build('demo', demo))
        self.assertEqual(self.program_said(text)[-1], 'done')
        self.assertNotIn('BAD', text)
        self.assertGreater(float(re.search(r'compiled ([0-9.]+) %', text)[1]), 90)
        self.assertEqual(shown(text), shown(self.play('demo i', *options, '--set=compiled=0', game=demo)))

    def test_saves(self):
        """The memory unit is a file of 128 KB from the first save on, is there again the next time, and survives a reset."""
        file = os.path.join(self.folder('saves test'), 'saves', 'vmu_a1.bin')
        self.assertIn('the loudest 0)', self.play('saves test', pad(3, START)))
        self.assertFalse(os.path.exists(file))              # nothing saved, no file
        self.play('saves test', pad(3, A), pad(6), pad(9, START))
        with open(file, 'rb') as f:
            data = f.read()
        self.assertEqual((len(data), struct.unpack_from('<3I', data, 100 * 512)), (128 * 1024, (1, 2, 3)))
        said = self.program_said(self.play('saves test', pad(3, A), pad(6), '--at=8:reset', pad(100, A), pad(110, START)))     # (the reset waits half a second for the save)
        self.assertEqual([x for x in said if x.startswith('saved')], ['saved 00000002', 'saved 00000003'])
        self.assertEqual(said.count('RecompArch Dreamcast family test'), 2)
        # a file that can't be a memory unit: kept, told, and the game starts with an empty one
        with open(file, 'wb') as f:
            f.write(b'something else')
        text = self.play('saves test', pad(3, A | START))
        self.assertIn('[notice] Saves: ', text)
        self.assertIn('saved 00000001', text)
        with open(file + '.damaged', 'rb') as f:
            self.assertEqual(f.read(), b'something else')
        # a program whose process just ends (a crash, a closed window) has saved all but the last half second
        text = self.play('ended', pad(3, A), pad(6), '--at=100:die')
        self.assertIn('the process ends', text)
        self.assertTrue(os.path.exists(os.path.join(self.folder('ended'), 'saves', 'vmu_a1.bin')))
        # stop and pause return only when what was just written is on the disk: the hub ends the process right then
        for what in ('stop', 'pause'):
            text = self.play(what + ' ends', pad(3, A), f'--at=4:{what}-die')
            self.assertIn('the process ends', text)
            with open(os.path.join(self.folder(what + ' ends'), 'saves', 'vmu_a1.bin'), 'rb') as f:
                self.assertEqual(struct.unpack_from('<I', f.read(), 100 * 512)[0], 1)

    def saved(self, folder):
        """The number in the memory unit's file, which must be a whole save (saver.c); 0 when there is no file yet"""
        end = time.monotonic() + 5
        while True:
            try:
                with open(os.path.join(self.folder(folder), 'saves', 'vmu_a1.bin'), 'rb') as f:
                    data = f.read()
                break
            except FileNotFoundError:
                return 0
            except PermissionError:   # (Windows, in the moment in which a new save takes the file's place)
                if time.monotonic() > end:
                    raise
                time.sleep(0.005)
        self.assertEqual(len(data), 128 * 1024)
        words = struct.unpack_from('<128I', data, 100 * 512)
        self.assertEqual(words, tuple(range(words[0], words[0] + 128)))
        return words[0]

    @staticmethod
    def said_saved(text):
        """The last save the program was through with, and the one it found at its start"""
        found = lambda what: [int(x, 16) for x in re.findall(what + r' ([0-9A-F]{8})$', text, re.M)]
        return (found('program: saved') or found('program: found'))[-1], found('program: found')[0]

    def check_last(self, folder, text, last):
        """The file holds the last save that the program was through with; or, if it saved on for as long as the console waits (which can
        be short on a busy computer), perhaps the one before"""
        self.assertIn(last - self.saved(folder), (0, 1) if 'its last whole save counts' in text else (0,))

    def test_stop_in_the_middle(self):
        """A program that saves all the time, stopped at 24 moments, by a hub that ends its process as soon as the stop has returned: the
        file holds the last save the program was through with, whole. A pause does the same, and so does a stop right after a reset."""
        code = self.build('saver', SAVER)
        luck = random.Random(8)
        for turn in range(24):
            key, options = (A, B)[turn % 2], ['--set=compiled=0'] if turn % 4 > 1 else []
            folder = f'stopped {turn % 4}'
            at = luck.randrange(3, 500)
            with self.subTest(turn=turn, at=at):
                before = self.saved(folder)
                text = self.play(folder, pad(0, key), f'--at={at}:{"pause" if turn % 6 == 5 else "stop"}-die', *options, game=SAVER, code=code)
                self.assertIn('the process ends', text)
                last, found = self.said_saved(text)
                self.assertEqual(found, before)
                self.check_last(folder, text, last)
        for turn in range(8):
            key, folder, at = (A, B)[turn % 2], f'reset {turn % 2}', luck.randrange(3, 400)
            with self.subTest(reset=turn, at=at):
                text = self.play(folder, pad(0, key), f'--at={at}:reset', f'--at={at + luck.randrange(1, 4)}:stop-die', game=SAVER, code=code)
                self.check_last(folder, text, self.said_saved(text)[0])

    def test_kill(self):
        """The same programs, ended from outside at 24 moments: the file is always a whole save, and never an older one than before."""
        code = self.build('saver', SAVER)
        luck = random.Random(9)
        for turn in range(24):
            key, options = (A, B)[turn % 2], ['--set=compiled=0'] if turn % 4 > 1 else []
            folder = f'killed {turn % 4}'
            before = self.saved(folder)
            env = dict(os.environ, RECOMP_DC_CLOCK='fixed', RECOMP_DC_FAST='1')
            p = subprocess.Popen([self.hub, self.library, SAVER, self.folder(folder), f'--code={code}', pad(0, key), *options], stdout=subprocess.DEVNULL, env=env)
            # (the first ones at any moment; the later ones while it saves, however busy the computer is)
            end = time.monotonic() + (60 if turn >= 8 else 0)
            while time.monotonic() < end and self.saved(folder) == before:
                time.sleep(0.005)
            time.sleep(luck.uniform(0.05, 1.5) if turn < 8 else luck.uniform(0, 0.3))
            p.kill()
            self.assertNotEqual(p.wait(), 0)
            with self.subTest(turn=turn):
                self.assertGreaterEqual(self.saved(folder), before)
        self.assertGreater(min(self.saved(f'killed {i}') for i in range(4)), 0)

    def test_a_full_disk(self):
        """A save that doesn't fit on the disk: the one from before stays, whole, and the player is told."""
        code = self.build('saver', SAVER)
        self.play('full', pad(0, A), '--at=200:stop', game=SAVER, code=code)
        before = self.saved('full')
        self.assertGreater(before, 0)
        if WIN:
            self.skipTest('needs a limit for the size of files')
        import resource
        import signal

        def limit():
            signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
            resource.setrlimit(resource.RLIMIT_FSIZE, (100000, 100000))
        r = subprocess.run([self.hub, self.library, SAVER, self.folder('full'), f'--code={code}', pad(0, A), '--at=300:stop'], capture_output=True, preexec_fn=limit,
                           env=dict(os.environ, RECOMP_DC_CLOCK='fixed', RECOMP_DC_FAST='1'), timeout=300)
        text = r.stdout.decode('utf-8', 'replace')
        self.assertEqual(r.returncode, 0, text)
        self.assertIn('[notice] Saves: ', text)
        self.assertEqual(self.saved('full'), before)

    def test_a_save_that_is_open(self):
        """Another program has the save open the way Windows' programs do: at the latest the next start has the new one."""
        code = self.build('saver', SAVER)
        self.play('open', pad(0, A), '--at=200:stop', game=SAVER, code=code)
        with open(os.path.join(self.folder('open'), 'saves', 'vmu_a1.bin'), 'rb'):
            text = self.play('open', pad(0, A), '--at=400:stop', game=SAVER, code=code)
        last = self.said_saved(text)[0]
        self.assertEqual('[notice] Saves: ' in text, WIN)
        self.assertEqual(self.said_saved(self.play('open', pad(0, A), '--at=5:stop', game=SAVER, code=code))[1], last)

    def test_programs_that_hang(self):
        """A stop ends a program that doesn't listen to anything any more."""
        code = self.build('saver', SAVER)
        for name, key in {'no interrupts': X, 'exceptions': Y, 'its own code': UP, 'system calls': DOWN}.items():
            for options in ([], ['--set=compiled=0']):
                with self.subTest(name, options=options):
                    start = time.time()
                    text = self.play('hang', pad(0, key), '--after=300:stop', *options, game=SAVER, code=code)
                    self.assertLess(time.time() - start, 20)
                    self.assertIn('program: held', text)
                    self.assertNotIn('BAD', text)
                    self.assertNotIn('has ended', text)
                    self.assertNotIn('has crashed', text)

    def test_four_units(self):
        """Each port's controller has a memory unit, and a file, of its own."""
        folder = os.path.join(self.folder('four'), 'saves')
        for port, key in enumerate((0, RIGHT, LEFT, DOWN)):
            text = self.play('four', '--pads=4', pad(3, key), pad(5, key | A), pad(8, START))
            self.assertEqual([x for x in self.program_said(text) if x.startswith('saved')], ['saved 00000001'])
            self.assertEqual(sorted(x for x in os.listdir(folder) if x.startswith('vmu')), [f'vmu_{c}1.bin' for c in 'abcd'[:port + 1]])
        self.assertIn('saved 00000002', self.play('four', '--pads=4', pad(3, LEFT), pad(5, LEFT | A), pad(8, START)))

    def test_sound(self):
        """The tone as it reaches the host: 50 samples up and 50 down without a gap, also after a reset."""
        path = os.path.join(self.temp.name, 'tone.wav')
        self.assertIn('the loudest 16384)', self.play('tone', '--at=5:reset', pad(12, A), pad(40, START), f'--sound={path}'))
        with wave.open(path, 'rb') as f:
            heard = array.array('h', f.readframes(f.getnframes()))
        left, right = heard[::2], heard[1::2]
        self.assertEqual(left, right)
        first = next(i for i, v in enumerate(left) if v)
        self.assertGreater(len(left) - first, 10000)
        for i, v in enumerate(left[first:]):
            if v != (16384 if i % 100 < 50 else -16384):
                self.fail(f'sample {i} of the tone is {v}')

    def test_pause_stop_and_speed(self):
        """Pause stands still and goes on, a stop saves what was just written, and the console keeps its own speed."""
        text = self.play('stop', pad(3, A), '--at=10:pause', '--at=30:stop', fast=False)
        self.assertNotIn('bye', text)
        self.assertTrue(os.path.exists(os.path.join(self.folder('stop'), 'saves', 'vmu_a1.bin')))
        self.play('stop', '--stop=before')
        r = subprocess.run([sys.executable, '-c', 'import subprocess, sys, time; t = time.time(); subprocess.run(sys.argv[1:], check=True, '
                            'stdout=subprocess.DEVNULL); print(time.time() - t)', self.hub, self.library, GAME, self.folder('speed'), f'--code={self.code}', '--at=120:stop'],
                           capture_output=True, text=True, timeout=300, check=True)
        self.assertGreater(float(r.stdout), 1.9)            # 120 pictures at 60 a second; a busy PC may take longer

    def test_a_pad_goes(self):
        said = self.program_said(self.play('unplugged', '--pad=4:-', pad(8, START)))
        self.assertEqual(said[1:], ['pad 00000000 80808080', 'no pad 00000000 00000000', 'pad 00000008 80808080', 'bye'])

    def test_what_was_missed(self):
        """Code only a run can find is interpreted, gets into the list, and is compiled by the next build."""
        folder = self.folder('missed')
        listed = os.path.join(folder, 'missed_code.txt')
        first = self.play('missed', pad(4, X), pad(8, START))
        self.assertIn('1 more places of the program can be compiled', first)
        with open(listed, encoding='ascii') as f:
            found = f.read()
        self.assertRegex(found, r'\Astart 8C01[0-9A-F]{4}\n\Z')
        # what an earlier session found stays in the list
        with open(os.path.join(self.folder('missed before'), 'missed_code.txt'), 'w', encoding='ascii', newline='\n') as f:
            f.write('start 8C010002\n')
        self.play('missed before', pad(4, X), pad(8, START))
        with open(os.path.join(self.folder('missed before'), 'missed_code.txt'), encoding='ascii') as f:
            self.assertEqual(f.read(), 'start 8C010002\n' + found)
        code = self.build('again', GAME, '--missed', listed)
        self.assertIn('4 functions', self.said)
        before = os.stat(listed).st_mtime_ns
        second = self.play('missed', pad(4, X), pad(8, START), code=code)
        self.assertNotIn('more places', second)
        self.assertEqual(os.stat(listed).st_mtime_ns, before)       # (the hub offers a new build when it is newer than the last one)
        count = lambda t: int(re.search(r'(\d+) instructions interpreted', t)[1])
        self.assertLess(count(second), count(first) - 300)

    def test_a_crash(self):
        text = self.play('crash', pad(4, B))
        self.assertIn('illegal instruction FFFD', text)
        self.assertIn('[notice] The program stopped: ', text)
        self.assertNotIn('bye', text)
        # a program that never stops talking doesn't fill the log
        text = self.play('talker', pad(4, Y), '--at=6:stop')
        self.assertLess(text.count('on and on'), 2002)
        # nor does one that starts the console again for ever
        text = self.play('again', pad(1, DOWN | Y), '--at=4000:stop')
        self.assertIn('starts the console again', text)
        self.assertLess(text.count('[dc info]'), 4100)

    def test_code_that_does_not_fit(self):
        """A library that isn't one, one of another version, and one of another program: said once, and everything is interpreted."""
        end = [pad(4, START)]
        text = self.play('none', *end, code=GAME)
        self.assertIn("compiled code can't be used", text)
        self.assertIn('bye', text)
        text = self.play('hub as code', *end, code=self.library)
        self.assertIn('it holds no Dreamcast code', text)
        self.assertIn('bye', text)
        # libraries of another version: another number, another ShCpu, and one that refuses this program itself
        llvm = build_game_dll.find_llvm(None)
        cc, clang = build_game_dll.tool(llvm, 'clang')
        for name, answer in (('number', '{DC_GAME_ABI + 1, sizeof(ShCpu), 0, 0}'), ('cpu', '{DC_GAME_ABI, sizeof(ShCpu) + 8, 0, 0}'), ('refuses', None)):
            source = os.path.join(self.temp.name, name + '.c')
            with open(source, 'w', encoding='ascii') as f:
                f.write('#include "dreamcast/dc_program.h"\n' + ('__declspec(dllexport) ' if WIN else '') + 'const DcGame* recomp_dc_game(uint32_t abi, const DcHostCalls* host) { '
                        + (f'static const DcGame g = {answer}; return &g;' if answer else 'return 0;') + ' }\n')
            old = os.path.join(self.temp.name, name + ('.dll' if WIN else '.so'))
            subprocess.run([*with_sdk(cc), '-shared', *([] if WIN else ['-fPIC']), '-I', os.path.join(ROOT, 'runtime'), source, '-o', old], executable=clang, check=True)
            text = self.play('old ' + name, *end, code=old)
            self.assertIn('it was built for another version of RecompArch', text)
            self.assertIn('bye', text)
        # and a game's library takes only the table it was built for
        get = ctypes.CDLL(self.code).recomp_dc_game
        get.restype, get.argtypes = ctypes.c_void_p, [ctypes.c_uint32, ctypes.c_void_p]
        for abi, size, cpu in ((2, 0, 0), (1, 8, 0), (1, 0, 8)):
            self.assertIsNone(get(abi, (ctypes.c_uint32 * 64)(size, cpu)))
        self.assertIsNone(get(1, None))
        text = self.play('other program', *end, code=self.build('other', os.path.join(FOLDER, 'demo.bin')))
        self.assertIn('compiled 0.0000 %', text)
        self.assertIn('bye', text)

    def test_files(self):
        """What isn't a program is refused with a sentence, by the console and by the build alike; an ELF is its plain image."""
        with open(GAME, 'rb') as f:
            elf = f.read()
        with open(PLAIN, 'rb') as f:
            plain = f.read()
        self.assertEqual(program.image_of(elf), plain)
        self.assertEqual(program.image_of(plain), plain)
        change = lambda at, form, *v: elf[:at] + struct.pack(form, *v) + elf[at + struct.calcsize(form):]
        cases = {'empty': (b'', 'is empty'), 'short': (elf[:40], 'not a program for the SH-4'), 'arm': (change(18, '<H', 40), 'not a program for the SH-4'),
                 'big': (change(5, 'B', 2), 'not a program for the SH-4'), 'cut': (elf[:600], 'damaged'), 'headers': (change(28, '<I', 0xFFFFFFF0), 'damaged'),
                 'elsewhere': (change(24, '<I', 0x8C020000), 'starts at 8C020000'), 'none': (change(52, '<I', 6), 'no program'),
                 'over each other': (change(44, '<H', 700)[:52] + 700 * struct.pack('<8I', 1, 0, 0x8C010000, 0, 0x8000, 0x8000, 7, 4) + bytes(0x8000), 'fit into the console'),
                 'too far': (change(60, '<I', 0x8CFFFF00), 'fit into the console'), 'large': (bytes(0xFF0001), 'larger than the memory')}
        for name, (data, why) in cases.items():
            with self.subTest(name):
                path = os.path.join(self.temp.name, 'file ' + name)
                with open(path, 'wb') as f:
                    f.write(data)
                self.assertIn(why, self.play('files', game=path, code='', status=1))
                with self.assertRaisesRegex(program.BadFile, why):
                    program.image_of(data)
        self.assertIn('is empty', self.build('nothing', os.path.join(self.temp.name, 'file empty'), fails=True))
        # an ELF whose segment begins in front of the program, with the file's own headers, as linkers like to make them
        moved = change(56, '<4I', 0, 0x8C010000 - 0x80, 0x8C010000 - 0x80, 0x80 + len(plain))
        self.assertEqual(program.image_of(moved), plain)
        path = os.path.join(self.temp.name, 'moved.elf')
        with open(path, 'wb') as f:
            f.write(moved)
        self.assertIn('bye', self.play('moved', pad(4, START), game=path))

    def disc(self, name, *options, program=DISC):
        """A made-up disc; the path of its image"""
        folder = self.folder('discs ' + name.rsplit('.', 1)[0])
        with contextlib.redirect_stdout(io.StringIO()):
            make_disc.main([program, os.path.join(folder, name), *options])
        return os.path.join(folder, name)

    def test_discs(self):
        """A GD-ROM, an ordinary CD (its program is stored out of order there) in two kinds of file and its second session alone: the program is
        found, its code is the file's, it reads files both ways and plays music. Compiled and interpreted are the same."""
        code = self.build('disc', DISC)
        data = make_disc.DATA
        total = 2166136261
        for b in data:
            total = (total ^ b) * 16777619 & 0xFFFFFFFF
        read = [f'{how} {total:08X} {len(data):08X}' for how in ('by processor', 'by DMA')]
        low = ['track 00000001 41000096', 'track 00000002 01000384', 'end 00000000 000004B0']
        high = ['high track 00000003 4100B05E', 'high track 00000004 0100B34C', 'high track 00000005 4100B5A4']
        tracks = {'game.gdi': ('00000080', low + high), 'game.cue': ('00000020', ['track 00000001 01000096', 'track 00000002 41002E4C']),
                  'game.iso': ('00000010', ['track 00000001 41002E4C'])}
        tracks['game.cdi'] = tracks['game.cue']
        for name, (kind, listed) in tracks.items():
            with self.subTest(name):
                image = self.disc(name)
                text = self.play('disc ' + name, game=image, code=code)
                said = self.program_said(text)
                self.assertEqual(said[1].split()[2], kind)
                self.assertEqual([x for x in said if 'track' in x or x == low[2]], listed)
                self.assertIn('header in memory', said)
                self.assertEqual([x for x in said if x.startswith('by ')], read)
                self.assertIn('nothing behind the end', said)
                self.assertEqual(said[-1], 'bye')
                # (not the share of the time, which is mostly the drive's here: a few instructions at the end of each stretch of time)
                self.assertLess(int(re.search(r'(\d+) instructions interpreted', text)[1]), 100000)
                music = name != 'game.iso'
                self.assertIn(('the loudest 6000)' if music else 'the loudest 0)'), text)
                if music:       # twice round the last music track: 6 seconds, or twice 302 sectors; and it stood still for half a second
                    self.assertEqual([x.split()[:2] for x in said if x.startswith(('playing', 'paused'))], [['playing', '00000003'], ['paused', '00000001']])
                    over = [x.split() for x in said if x.startswith('over')][0]
                    self.assertEqual(over[1], '00000002')
                    self.assertAlmostEqual(int(over[2], 16), (12 * 60 if name == 'game.gdi' else 604 / 75 * 60) - 30, delta=4)
                same = lambda t: [x for x in t.split('\n') if 'compiled' not in x]
                self.assertEqual(same(self.play('disc i ' + name, '--set=compiled=0', game=image, code=code)), same(text))
                # a reset starts it from the disc again
                self.assertEqual(self.program_said(self.play('disc r ' + name, '--at=3:reset', '--at=9:stop', game=image, code=code)).count(said[0]), 2)

    def test_disc_music(self):
        """What is heard is what is on the disc: sample for sample, the left side louder than the right one."""
        file = os.path.join(self.temp.name, 'music.wav')
        self.play('music', '--sound=' + file, game=self.disc('music.gdi'))
        with open(file, 'rb') as f:
            samples = struct.unpack(f'<{(os.path.getsize(file) - 44) // 2}h', f.read()[44:])
        left, right = samples[0::2], samples[1::2]
        start = next(i for i, v in enumerate(left) if v)
        heard = [v for v in left if v]
        self.assertEqual(len(heard), 2 * 450 * 588)
        self.assertEqual(left[start:start + 200], tuple([-6000] * 50 + [6000] * 50) * 2)
        self.assertEqual(right[start:start + 200], tuple([-3000] * 50 + [3000] * 50) * 2)
        self.assertTrue(all(a == 2 * b for a, b in zip(left, right)))

    def test_discs_that_can_not_be_played(self):
        """What the console says of a disc that isn't its own, is damaged, or holds no program: one sentence, and nothing is played."""
        image = self.disc('bad.iso')
        with open(image, 'rb') as f:
            good = f.read()
        change = lambda at, data: good[:at] + data + good[at + len(data):]
        cases = {'saturn': (change(0, b'SEGA SEGASATURN '), 'not a Dreamcast disc'), 'cut': (good[:22 * 2048], "can't be read"),
                 'cut early': (good[:15 * 2048], "list of files can't be read"),
                 'no name': (change(0x60, b' ' * 16), 'no program to start'), 'other name': (change(0x60, b'OTHER.BIN'.ljust(16)), "(OTHER.BIN) isn't there")}
        for name, (data, why) in cases.items():
            with self.subTest(name):
                path = os.path.join(os.path.dirname(image), name + '.iso')
                with open(path, 'wb') as f:
                    f.write(data)
                text = self.play('bad discs', game=path, code='', status=1)
                self.assertIn(why, text)
                self.assertRegex(text, r'not opened: [A-Z].*\.\n')
        image = self.disc('gone.gdi')
        os.remove(image.replace('.gdi', '-track05.bin'))
        self.assertIn('gone-track05.bin', self.play('bad discs', game=image, code='', status=1))

    def test_out_of_order(self):
        """The order of a program's pieces on an ordinary CD, against the homebrew tool that makes them, where it is installed."""
        tool = os.path.join(self.temp.name, 'scramble')
        source = os.path.join(os.environ.get('KOS_BASE', '/none'), 'utils', 'scramble', 'scramble.c')
        if not os.path.exists(source):
            self.skipTest('needs KallistiOS (KOS_BASE)')
        subprocess.run(['cc', '-w', source, '-o', tool], check=True)
        for size in (1, 31, 32, 33, 2048, 65536 + 5, 1000003, (2 << 20) + 100001, (5 << 20) + 12345):
            plain = bytes((i * 2654435761 >> 21) & 255 for i in range(size))
            with open(tool + '.in', 'wb') as f:
                f.write(plain)
            subprocess.run([tool, tool + '.in', tool + '.out'], check=True)
            with open(tool + '.out', 'rb') as f:
                self.assertEqual(f.read(), make_disc.out_of_order(plain), size)

    def test_the_entry(self):
        """What build_rom_code.py needs of this console: every file of its list is there, and what a game's code includes is on it."""
        for rel in program.CORE['files']:
            self.assertTrue(os.path.isfile(os.path.join(ROOT, *rel.split('/'))), rel)
        gen = os.path.join(self.temp.name, 'game' + ('.dll' if WIN else '.so') + '.build', 'objs')
        listed = {os.path.normcase(os.path.join(ROOT, *rel.split('/'))) for rel in program.CORE['files']}
        for name in glob.glob(os.path.join(gen, '*.d')):
            with open(name, encoding='utf-8') as f:
                used = re.findall(r'(?:\\ |[^\s\\]|\\(?!\s))+', f.read())
            for path in used:
                path = os.path.normcase(os.path.abspath(path.replace('\\ ', ' ').rstrip(':')))
                if path.startswith(os.path.normcase(os.path.join(ROOT, 'runtime'))):
                    self.assertIn(path, listed)


if __name__ == '__main__':
    unittest.main()
