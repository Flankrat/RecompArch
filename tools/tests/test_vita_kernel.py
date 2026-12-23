# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of runtime/vita/kernel: vita_threads.c, vita_system.c and vita_sync.c (ours) are compiled for the Vita's processor, recompiled, and
run by the kernel: threads, locks and times; hard cases of locks, files and folders, and buttons, touch and sound;
event flags, condition variables, callbacks, message pipes and dates. Skipped where clang can't build for ARM."""
import os
import re
import subprocess
import sys
import tempfile
import unittest

try:
    import resource
except ImportError:         # (Windows)
    resource = None

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, '..')]
from arm import emit_functions, flow, isa  # noqa: E402
from cxx_compiler import find_cxx  # noqa: E402
from test_arm_v7_programs import read_elf  # noqa: E402

RUNTIME = os.path.join(HERE, '..', '..', 'runtime')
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
        for source in (*(os.path.join(RUNTIME, 'vita', 'kernel', n) for n in ('vita_kernel.cpp', 'vita_functions.cpp', 'vita_files.cpp', 'vita_devices.cpp', 'vita_sync.cpp', 'vita_clock.cpp', 'vita_memory.cpp')), os.path.join(RUNTIME, 'vita', 'cpu', 'vita_code.cpp'),
                       *(os.path.join(RUNTIME, 'arm', n) for n in ('arm_functions.cpp', 'arm_vfp.cpp')), os.path.join(HERE, '..', 'vita_test', 'vita_run.cpp')):
            made = os.path.join(cls.dir, os.path.basename(source) + '.o')
            run([*cls.cxx, *FLAGS, '-c', source, '-o', made], source)
            cls.shared.append(made)

    def program(self, name, options, player=None, game=''):
        """-> the program's text. player: what vita_run's --input says. Each run gets an empty folder for its files. game: the text of g.txt in the game's own"""
        source = os.path.join(HERE, name + '.c')
        d = os.path.join(self.dir, name + re.sub(r'\W', '', options))
        os.makedirs(os.path.join(d, 'memory'))
        elf = os.path.join(d, 'threads.elf')
        cc = [c for c in self.cxx if c != '--driver-mode=g++'] + ['-x', 'c']
        r = subprocess.run([*cc, '--target=armv7a-none-eabihf', '-mcpu=cortex-a9', '-mfpu=neon', '-ffreestanding', '-nostdlib', '-fuse-ld=lld', '-w', *options.split(), source,
                            '-Wl,--image-base=0x81000000,-e,start', '-o', elf], capture_output=True, text=True, errors='replace')
        if r.returncode and re.search(r'unable to create target|No available targets|invalid linker|unknown target', r.stderr):
            self.skipTest('this clang does not build for ARM')
        self.assertEqual(r.returncode, 0, r.stderr[-3000:])
        entry, parts = read_elf(elf)
        program = flow.discover(flow.Image([flow.Segment(a, b, code=x, constant=c) for a, b, x, c in parts if b]), [(entry & ~1, bool(entry & 1))], isa.V7A)
        report = emit_functions.write(program, d, emit_functions.Options(header='vita/cpu/vita_code.h', name='vita_program', leaves=True))
        self.assertEqual((report.unknown, report.bad, report.missing), ([], [], []))
        with open(source, encoding='utf-8') as f:
            names = re.findall(r'^SYSTEM\((0x\w+), (\w+)', f.read(), re.M)
        segments = []
        for n, (address, data, _, constant) in enumerate(parts):
            with open(os.path.join(d, 'memory', f'{n}.bin'), 'wb') as f:
                f.write(data)
            segments.append(f'{{0x{address:x}u, 0x{len(data) + (0 if constant else 0x4000):x}u, "{n}.bin", {str(not constant).lower()}}}')     # (its zeroed memory lies behind)
        with open(os.path.join(d, 'game.cpp'), 'w', encoding='utf-8') as f:
            f.write('#include "vita/vita_game.h"\n'
                    f'static const VitaSegment segments[] = {{{", ".join(segments)}}};\nstatic const uint32_t starts[] = {{0x{entry:x}u}};\n'
                    f'static const VitaImport imports[] = {{{", ".join(f"{{{n}, 0, {chr(34)}Test{chr(34)}, {chr(34)}{name}{chr(34)}}}" for n, name in names)}}};\n'
                    f'extern const VitaGame vita_game;\nconst VitaGame vita_game = {{segments, {len(segments)}, starts, 1, imports, {len(names)}}};\n')
        exe = os.path.join(d, 'threads.exe')
        run([*self.cxx, *FLAGS, '-w', os.path.join(d, 'game.cpp'), *(os.path.join(d, n) for n in report.files), *self.shared, '-o', exe], options)
        with open(os.path.join(d, 'player.txt'), 'w', encoding='utf-8') as f:
            f.write(player or '')
        own = os.path.join(d, 'game')
        os.mkdir(own)
        with open(os.path.join(own, 'g.txt'), 'w', encoding='utf-8') as f:
            f.write(game)
        texts = []
        for n in range(3):
            folder = os.path.join(d, f'data{n}')
            os.mkdir(folder)
            texts.append(subprocess.run([exe, '--input', os.path.join(d, 'player.txt'), os.path.join(d, 'memory'), own, folder], capture_output=True, text=True, timeout=30).stdout)
        self.last = [exe, os.path.join(d, 'memory')]
        self.assertEqual(len(set(texts)), 1, 'not the same in every run')       # (with the sum over who ran when)
        return texts[0]

    def test_threads(self):
        for options in ('-mthumb -O2', '-marm -O2', '-mthumb -O0'):
            with self.subTest(options):
                lines = self.program('vita_threads', options).splitlines()
                self.assertEqual([line.split(':')[0] for line in lines[:4]], [f'worker {n}' for n in (1, 2, 3, 4)], lines)
                for n, line in enumerate(lines[:4], 1):
                    self.assertEqual(int(line.split()[-1]) % 10, n + 4)         # its number, and the size of its argument
                self.assertEqual(lines[4:8], ['shared 160, clashes 0, atomic 400', 'consumer 45, twice 80028021', 'late 80028005, left 0, took as long as asked',
                                              '[vita] not there yet: sceKernelNobodyHasThis'])
                self.assertEqual(lines[8:12], ['spinner 77, try 80028141, not there', ' 2.50 text x 00000abc 78187493530 7   |', 'order abBAcC', 'mark refused 1, left 7'])
                self.assertRegex(lines[-1], r'^\[end: code 5, 0x0 picture \w+, \d+ switches, order \w+, \d+ us\]$')

    def test_system(self):
        player = 'pad 0 0 10 20 30 40\npad 99 4008 200 1 2 3\ntouch 0 0 1 100 5 6 2 100 700 800\ntouch 0 1' + ' 1 100 5 6' * 5 + '\n'
        for options in ('-mthumb -O2', '-marm -O0'):
            with self.subTest(options):
                lines = self.program('vita_system', options, player, game='mine').splitlines()
                self.assertEqual(lines[:-3], [
                    'picture 0 0, shown at the next beat, refused 80020005', 'ff -1 9029 -32768|1.500000|7   |5',
                    'behind one that gave up: 0 2 1', 'more urgent: 0 1', 'other priority: 0 0 1',
                    *['heir 80028145 80028146'] * 3, 'too often 80028143, no time there 80020006', 'a thousand yields: short', 'stacks apart, before one 80020006',
                    'woken: 0 before it slept, 0 with too much time left, 0 not', 'held: 80028005 1, three of two 80028144, two 0', 'behind an equal one 80028005',
                    'game: 4 mine, 80010009 0, write 8001000d, new 8001000d, remove 8001000d', 'moved 8001000d 8001000d 8001000d, onetwo, blind 80010009 1 0 0 80010009',
                    'new 5, only new 80010011, still 5 first', 'folder: state 0 1000 10 0, open 80010015, remove 80010015 80010015', 'file: 2000 20 5',
                    'folders 0 80010011 8001005a 0 0 8001000d', '[a 2000] [save 2000] [two 2000] [z 1000] 0', 'names: 9 refused, 4 taken, ',
                    'at rest: ffffffff, sticks 128 128, off 0 touches, on: sticks 10 40, back 4 touches', 'touches a beat apart',
                    'start with 200 3, 0 not a beat apart, 2 touches, second at 700 800', 'sound refused: 80260009 80260004 80260004 80260006 80260006',
                    'sound: ten blocks in time, all in time, bad rate 80260008', ], lines)
                self.assertRegex(lines[-2], r'^\[sound: 12 blocks, \w+\]$')
                self.assertRegex(lines[-1], r'^\[end: code 0, 8x2 picture')
                with tempfile.TemporaryDirectory() as folder:
                    os.makedirs(os.path.join(folder, 'ux0', 'data', 'fault'))
                    r = subprocess.run([*self.last[:1], '--input', os.path.join(os.path.dirname(self.last[0]), 'player.txt'), self.last[1], '', folder], capture_output=True, text=True, timeout=30)
                self.assertEqual((r.returncode, r.stdout.splitlines()[-1]), (3, '[stopped: no memory at 12345678 (thread main)]'))
                if resource:
                    # A disk that is full, or nearly: no file may be larger than 40960 bytes. Neither the write nor the end may say that all went well
                    with tempfile.TemporaryDirectory() as folder:
                        os.makedirs(os.path.join(folder, 'ux0', 'data', 'full'))
                        limit = lambda: resource.setrlimit(resource.RLIMIT_FSIZE, (40960, 40960))
                        r = subprocess.run([*self.last, '', folder], capture_output=True, text=True, timeout=30, preexec_fn=limit, restore_signals=False)    # (Python ignores SIGXFSZ: the write fails)
                    self.assertEqual(r.stdout.splitlines()[:2], ['full: 40960 written, 1 not 80010005, sync 80010005, close 0', 'full: 40960 written, 1 not 80010005, sync 0, close 80010005'])

    def test_sync(self):
        """Event flags, condition variables, callbacks, message pipes, dates and power. The dates are what Python's datetime says"""
        for options in ('-mthumb -O2', '-marm -O0'):
            with self.subTest(options):
                lines = self.program('vita_sync', options, 'clock 1766000000\nzone 90\n').splitlines()
                self.assertEqual(lines[:-2], [
                    'poll 800280e3 0 saw 10, nothing asked 80020005',
                    'info 56 flag 1000 10 10 4',
                    'two: b 12',
                    'then: bacd 16 16 80028005',
                    'cleared 12, all gone 800280e3',
                    'deleted 0 80028006, again 800280e1',
                    'only one 800280e2',
                    'without the lock 80028146, no lock 80028141',
                    "somebody else's 80028146, 100",
                    'order abcdCCAA-BBDD, 0',
                    'late 80028005, left 0, still mine 0 80028146',
                    'deleted 800281a4 aAA, again 800281a1',
                    'light 1L, unknown 800281c1',
                    'nobody yet, 3 waiting',
                    'called: 3 times, 3, with this',
                    'check 1 0',
                    'called: 1 times, 4, with this',
                    'slept as long as asked',
                    'called: 1 times, 5, with this',
                    'semaphore 0, in time',
                    'called: 1 times, 5, with this',
                    'late 80028005, left 0',
                    'called: 1 times, 5, with this',
                    'condition 0, mine 0',
                    'called: 1 times, 5, with this',
                    'signalled in time 0, mine 0',
                    'order csccct, 21',
                    'called: 1 times, 9, mine',
                    'once 1, then 800280a1',
                    'with its thread 800280a1',
                    'power 0 802b0001 802b0000 0 802b0002, 333 444',
                    'type 8002000c, empty 80028223 0, too long 8002000b, nowhere 80020006, nothing 0 0',
                    'ones 3 abc, 0 defghi, 10 defghijklm, sent 7',
                    'look 0 3, not all 80028223, no 77',
                    'full 80028222 80028222, info 60 pipe c 4096 96 2 0, 0, CD 200 46',
                    '3849, 0c, rest 245 c d, late 80028005 4, left 0',
                    'with what waits 0, more 80028223, the rest 0',
                    'emptied 0 80028223',
                    'looked ef 8 12345678, 5 12345',
                    'cancelled 0 0 2, 80028007, deleted 0, 80028006, again 80028221',
                    'urgent bcda, begun 2 67, 1 8',
                    'tick 63901596800000000',
                    'local 2025-12-17 21:3:20.000000',
                    '1:1/31 1900:3/28 2000:2/29 2024:2/31 9999:5/31 80251083 80251082',
                    '0 63169167600000000',
                    '0 63169167600050000',
                    '0 63169167600000000',
                    '0 63169167600000000',
                    '80251080 0',
                    '80251080 0',
                    '80251080 0',
                    'strictly 80251080',
                    'a month later 2024-2-29 23:59:58.123456',
                    'eleven earlier 2023-2-28 23:59:58.123456',
                    'before ffffffff, same 0, too far 80251000',
                    'Wed, 31 Jan 2024 22:29:58 -0130 | 2024-02-01T05:29:58.12+05:30 | 2024-01-31T23:59:58.12Z | 2024-02-01T01:29:58.12+01:30',
                    'dos 583fbf7d is 2024-1-31 23:59:58.000000',
                    'windows 133512191981234560 is 2024-1-31 23:59:58.123456',
                    'unix 1706745598, not valid 80251083, nowhere 80251001',
                ])
                self.assertRegex(lines[-1], r'^\[end: code 0, ')


if __name__ == '__main__':
    unittest.main()
