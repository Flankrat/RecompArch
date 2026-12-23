# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of the Dreamcast machine (runtime/dreamcast): memory, timers, interrupts, transfers,
controllers, memory units and the reference renderer. All need a C++ compiler.

tools/dreamcast_test/demo.bin is a Dreamcast program of our own (demo.c beside it, with how to build
it). It checks the machine from the inside and draws a picture; here it runs interpreted and
recompiled, and both must say and show the same.

  python -m unittest discover -s tools/tests      (from the repo root)
  python tools/tests/test_dreamcast.py
"""
import glob
import os
import struct
import subprocess
import sys
import tempfile
import unittest

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROOT = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cxx_compiler import find_cxx   # noqa: E402
from dreamcast import font, program   # noqa: E402
from superh import cgen, flow, isa   # noqa: E402

CXX = find_cxx()
FOLDER = os.path.join(TOOLS, 'dreamcast_test')
DEMO = os.path.join(FOLDER, 'demo.bin')
BASE = 0x8C010000
FLAGS = ['-std=c++20', '-O1', '-Wall', '-Wextra', '-Wno-unused-function', '-Wno-unused-parameter',
         '-ffp-contract=off', '-frounding-math', '-D_CRT_SECURE_NO_WARNINGS', '-I', ROOT, '-I', os.path.join(ROOT, 'runtime')]

# Dots of the demo's picture worked out by hand from what demo.c draws; the screen keeps 5, 6 and 5
# bits a colour. Each may be one step off in a colour (how the chip rounds isn't known).
PIXELS = {
    (5, 5): 0x102040,           # the background
    (140, 21): 0x00F800,        # the triangle's green corner
    (300, 100): 0xF80000,       # wall: upper left field
    (400, 100): 0xF80000,       # its middle is at 408, not at 360: the right edge is four times as far away
    (416, 100): 0x0000F8,
    (408, 134): 0x000000,       # the hole's dots are opaque black here
    (544, 100): 0xF8FCF8,       # the nearer square, though the other came later
    (590, 150): 0x808080,
    (42, 300): 0x0000F0,        # the palette's first and eleventh entry: 5 dots a stripe
    (92, 300): 0x500050,
    (122, 300): 0x0000F0,       # the 17th stripe starts again
    (270, 270): 0x881020,       # red half over the background
    (330, 320): 0x804810,       # red over green over the background, though red was sent first
    (430, 430): 0x0810A0,
    (544, 284): 0x102040,       # the dots with alpha 0 are left out
    (490, 230): 0xF80000,
    (600, 340): 0xF8FC00,
    (550, 400): 0x8890A0,       # the sprite, half white
}


def make_gdrom(folder, data, name=b'1ST_READ.BIN'):
    """A made-up GD-ROM as a CUE sheet with three BIN files: a data track and a music track in the first area, and the high
    density area's data track from sector 45000 with a boot area that names 1ST_READ.BIN (nothing else in it) and an ISO 9660
    file system holding `data` as `name`. Returns the sheet's path."""
    os.makedirs(folder, exist_ok=True)
    both = lambda v: struct.pack('<I', v) + struct.pack('>I', v)
    both2 = lambda v: struct.pack('<H', v) + struct.pack('>H', v)

    def record(sector, size, kind, n):
        r = bytes([0, 0]) + both(sector) + both(size) + bytes([99, 1, 2, 3, 4, 5, 0, kind, 0, 0]) + both2(1) + bytes([len(n)]) + n
        r += bytes(len(r) % 2)
        return bytes([len(r)]) + r[1:]

    def raw(sector, d):                         # Mode 1, 2352 bytes: sync, address in BCD, mode, data (checksums left 0)
        n = sector + 150
        bcd = lambda x: x // 10 * 16 + x % 10
        return b'\0' + b'\xff' * 10 + b'\0' + bytes([bcd(n // 4500), bcd(n // 75 % 60), bcd(n % 75), 1]) + d.ljust(2048, b'\0') + bytes(288)

    base, files = 45000, (len(data) + 2047) // 2048
    area = [b''] * (40 + files)
    area[0] = bytes(0x60) + b'1ST_READ.BIN'.ljust(16)       # the boot area: only the name of the program's file
    root = base + 20
    area[20] = record(root, 2048, 2, b'\0') + record(root, 2048, 2, b'\1') + record(base + 40, len(data), 0, name + b';1')
    path = lambda order: bytes([1, 0]) + struct.pack(order + 'IH', root, 1) + b'\0\0'
    area[18], area[19] = path('<'), path('>')
    first = bytearray(2048)
    first[0:7] = b'\x01CD001\x01'
    first[80:88] = both(base + len(area))
    first[120:124] = first[124:128] = both2(1)
    first[128:132] = both2(2048)
    first[132:140] = both(len(path('<')))
    first[140:144], first[148:152] = struct.pack('<I', base + 18), struct.pack('>I', base + 19)
    first[156:190] = record(root, 2048, 2, b'\0')
    first[881] = 1
    area[16], area[17] = bytes(first), b'\xffCD001\x01'
    for i in range(files):
        area[40 + i] = data[i * 2048:(i + 1) * 2048]
    with open(os.path.join(folder, 't1.bin'), 'wb') as f:
        f.write(b''.join(raw(s, bytes([s & 255]) * 2048) for s in range(300)))
    with open(os.path.join(folder, 't2.bin'), 'wb') as f:
        f.write(bytes(2352 * 450))              # music: 150 sectors of gap, 300 of silence
    with open(os.path.join(folder, 't3.bin'), 'wb') as f:
        f.write(b''.join(raw(base + i, d) for i, d in enumerate(area)))
    sheet = os.path.join(folder, 'gd.cue')
    with open(sheet, 'w') as f:
        f.write('REM SINGLE-DENSITY AREA\nFILE "t1.bin" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n'
                'FILE "t2.bin" BINARY\n  TRACK 02 AUDIO\n    INDEX 00 00:00:00\n    INDEX 01 00:02:00\n'
                'REM HIGH-DENSITY AREA\nFILE "t3.bin" BINARY\n  TRACK 03 MODE1/2352\n    INDEX 01 00:00:00\n')
    return sheet


class Program:
    """The demo as flow.find wants it."""
    arch = isa.SH4

    def __init__(self, data):
        self.data = data

    def read(self, addr, size):
        at = addr - BASE
        return int.from_bytes(self.data[at:at + size], 'little') if 0 <= at and at + size <= len(self.data) else None


@unittest.skipUnless(CXX, 'needs a C++ compiler')
class Dreamcast(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.objects = []
        for source in sorted(glob.glob(os.path.join(ROOT, 'runtime', 'dreamcast', '**', '*.cpp'), recursive=True)):
            cls.objects.append(os.path.join(cls.temp.name, os.path.basename(source) + '.o'))
            # (as CMakeLists.txt builds them: clang without -frounding-math, the files say what they need)
            cls.compile(['-c', source, '-o', cls.objects[-1]] + (['-fno-rounding-math', '-O2', '-fsigned-char'] if 'clang' in CXX[0] else []))
        cls.plain = cls.link('plain', [])
        cls.args = ['--buttons', '4'] + [x for p in PIXELS for x in ('--pixel', '%d,%d' % p)]
        cls.interpreted = cls.run_demo(cls.plain)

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
    def link(cls, name, extra):
        exe = os.path.join(cls.temp.name, name + ('.exe' if os.name == 'nt' else ''))
        cls.compile(extra + [os.path.join(FOLDER, 'main.cpp')] + cls.objects + ['-o', exe] + ([] if os.name == 'nt' else ['-lm']))
        return exe

    @classmethod
    def run_demo(cls, exe):
        r = subprocess.run([exe, DEMO] + cls.args, capture_output=True, text=True, timeout=300)
        if r.returncode:
            raise AssertionError(r.stdout[-3000:] + r.stderr[-3000:])
        return r.stdout.replace('\r', '')

    def test_machine(self):
        r = subprocess.run([self.plain, '--check'], capture_output=True, text=True, timeout=300)
        self.assertEqual((r.returncode, r.stdout.strip()), (0, 'all right'))

    def test_system_calls(self):
        """The units behind the system calls, each alone with a pretended machine; and the demo started by them."""
        for unit in ('start', 'disc', 'system'):
            exe = os.path.join(self.temp.name, 'unit_' + unit + ('.exe' if os.name == 'nt' else ''))
            self.compile([os.path.join(ROOT, 'runtime', 'dreamcast', 'bios', unit + '.cpp'), os.path.join(FOLDER, 'bios', f'test_{unit}.cpp'), '-o', exe])
            r = subprocess.run([exe], capture_output=True, text=True, timeout=300)
            self.assertEqual(r.returncode, 0, (r.stdout + r.stderr)[-2000:])
        r = subprocess.run([self.plain, DEMO, '--calls'] + self.args, capture_output=True, text=True, timeout=300)
        self.assertEqual(r.returncode, 0, r.stderr[-2000:])
        # (started another way, so not at the same times)
        shown = lambda text: [x.split(',')[0] if x.startswith('== picture') else x for x in text.replace('\r', '').split('\n') if not x.startswith('== run')]
        self.assertEqual(shown(r.stdout), shown(self.interpreted))

    def test_image(self):
        """--image: the demo on a made-up GD-ROM (a CUE sheet with three BIN files, as the player's discs come), started from the
        disc by our own system calls, says, shows and does just what it does when started from memory with --calls."""
        objects = []
        for source in [os.path.join(ROOT, 'runtime', 'disc', f'disc_{n}.cpp') for n in ('image', 'file', 'sheets')] + [os.path.join(FOLDER, 'no_packed.cpp')]:
            objects.append(os.path.join(self.temp.name, 'image_' + os.path.basename(source) + '.o'))
            self.compile(['-c', source, '-o', objects[-1]])
        exe = self.link('image', ['-DDC_IMAGE'] + objects)
        with open(DEMO, 'rb') as f:
            cue = make_gdrom(os.path.join(self.temp.name, 'gd'), f.read())
        r = subprocess.run([exe, '--image', cue] + self.args, capture_output=True, text=True, timeout=300)
        self.assertEqual(r.returncode, 0, r.stderr[-2000:])
        plain = subprocess.run([self.plain, DEMO, '--calls'] + self.args, capture_output=True, text=True, timeout=300)
        # the same to the last line but memory's hash: the disc's boot area lies in memory too
        same = lambda text: [x.split(' memory ')[0] for x in text.replace('\r', '').split('\n')]
        self.assertEqual(same(r.stdout), same(plain.stdout))
        # the tracks as the system calls report them: the music track is music, only the high density area's is area 1,
        # and of two whole sectors the second starts 2352 bytes on (its header: sector 45001 + 150 = 10:02:01, mode 1)
        r = subprocess.run([exe, '--image', cue, '--tracks'], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stderr[-2000:])
        tracks = [line.split() for line in r.stdout.replace('\r', '').split('\n') if line.startswith('track ')]
        self.assertEqual([(t[1], t[5], t[11]) for t in tracks], [('1', '0', '0'), ('2', '1', '0'), ('3', '0', '1')], r.stdout)
        self.assertEqual(tracks[2][7], '45000')
        self.assertEqual(' '.join(tracks[2][13:]), '00 ff ff ff ff ff ff ff ff ff ff 00 10 02 01 01')
        # a disc that isn't there, and one whose boot area names a file that isn't on it: one sentence, no start
        r = subprocess.run([exe, '--image', os.path.join(self.temp.name, 'none.cue')], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 2)
        cue = make_gdrom(os.path.join(self.temp.name, 'gd2'), b'\x09\x00' * 8, name=b'OTHER.BIN')
        r = subprocess.run([exe, '--image', cue], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 2)
        self.assertIn('the start failed: 5', r.stderr)     # DC_START_NO_SUCH_FILE

    def test_font(self):
        """The files font.py wrote, unpacked by it and by dc_font.cpp, are the same font."""
        layers = [font.unpack(font.read(os.path.join(font.OUT, f))) for f in font.FILES]
        out = os.path.join(self.temp.name, 'font.bin')
        subprocess.run([self.plain, '--font', out], check=True, timeout=60)
        with open(out, 'rb') as f:
            self.assertEqual(f.read(), font.font_bytes(*layers))
        shown = [any(g is not None for g in both) for both in zip(*layers)]
        missing = [t for t, s in zip(font.letters(), shown) if t and not s]
        self.assertEqual(missing, [])

    def test_demo(self):
        lines = self.interpreted.split('\n')
        self.assertNotIn('BAD', self.interpreted)
        self.assertEqual(sum(x.startswith('ok ') for x in lines), 11, self.interpreted)
        self.assertIn('buttons 1234FFFB 80807856', lines)
        self.assertIn('done', lines)
        self.assertRegex(self.interpreted, r'== picture 640x480 [0-9a-f]{16}, \d+ shown, stopped 1, unknown 0')

    def test_picture(self):
        for (x, y), want in PIXELS.items():
            line = next(s for s in self.interpreted.split('\n') if s.startswith(f'== pixel {x},{y} '))
            got = int(line.split()[-1], 16)
            for shift, step in ((16, 8), (8, 4), (0, 8)):
                self.assertLessEqual(abs((got >> shift & 255) - (want >> shift & 255)), step, f'{line}, expected {want:06X}')

    def test_recompiled(self):
        with open(DEMO, 'rb') as f:
            data = f.read()
        program = Program(data)
        found = flow.find(program, [BASE])
        found = flow.find(program, [BASE] + flow.pointers(program, BASE, BASE + len(data), found))
        self.assertGreater(len(found), 5)
        pieces = [(f, f'f_{a:08X}', data[f.first - BASE:f.end - BASE]) for a, f in sorted(found.items())]
        code = os.path.join(self.temp.name, 'code.inc')
        with open(code, 'w', encoding='utf-8') as f:
            f.write('\n'.join(cgen.emit_function(fn, name, cost='exact') for fn, name, _ in pieces))
            f.write(cgen.emit_table(pieces, 'code'))
        exe = self.link('native', ['-DDC_CODE="' + code.replace('\\', '/') + '"'])
        out = self.run_demo(exe).split('\n')
        left = next(x for x in out if x.startswith('== interpreted '))
        self.assertNotIn('BAD', '\n'.join(out))
        # what runs once at the start, the exception table, and at each interrupt and timer the few instructions up to it
        interrupts = int(next(x for x in out if x.startswith('== run ')).split()[4])
        self.assertLess(int(left.split()[2]), 2000 + 100 * interrupts)
        # every line is the same: also how many pictures were shown, and "== run", at which instruction each interrupt came
        self.assertEqual([x for x in out if not x.startswith('== interpreted')], self.interpreted.split('\n'))

    def test_build_step(self):
        """tools/dreamcast/program.py: built, run, built again with what the run found, and nothing changes but the share."""
        with open(DEMO, 'rb') as f:
            data = f.read()
        folder, report = os.path.join(self.temp.name, 'program'), os.path.join(self.temp.name, 'report.txt')
        # as if nothing had been found but the first function: no pointers, no calls
        image = program.Image(data)
        first = {a: f for a, f in flow.find(image, [BASE]).items() if a == BASE}
        interpreted = []
        for turn in range(3):
            if turn == 0:
                program.write(folder, program.emit(image, first))
            else:
                with open(report, encoding='utf-8') as f:
                    entries = program.found_in(f.read())
                if turn == 1:                       # (after that nothing may be left)
                    self.assertGreater(len(entries), 2)
                found, _ = program.build(data, folder, entries=entries)
                self.assertGreater(len(found), len(first))
            sources = sorted(glob.glob(os.path.join(folder, '*.cpp')))
            exe = self.link(f'built{turn}', ['-DDC_PROGRAM'] + sources)
            r = subprocess.run([exe, DEMO, '--report', report] + self.args, capture_output=True, text=True, timeout=300)
            self.assertEqual(r.returncode, 0, r.stderr[-2000:])
            self.assertEqual(r.stdout.replace('\r', ''), self.interpreted)
            with open(report, encoding='utf-8') as f:
                text = f.read()
            interpreted.append(int(text.split(',')[1].split()[0]))
            self.assertEqual(turn == 0, bool(program.found_in(text)), text[:2000])
        self.assertGreater(interpreted[0], 10000, interpreted)
        self.assertLess(interpreted[1], 5000, interpreted)          # (the few instructions up to each interrupt and timer)
        self.assertEqual(interpreted[1], interpreted[2])            # and the third build hasn't forgotten what the first run found
        self.assertEqual(program.write(folder, program.emit(image, found)), 0)      # the same again: nothing is written

    def test_behind_the_end(self):
        """A place near a program's end, named by a call or a run's report, whose constant lies behind the end: left out, and the rest is built."""
        with open(DEMO, 'rb') as f:
            data = f.read()
        at = BASE + len(data)
        image = program.Image(data + bytes.fromhex('0fd1' '0b41' '0900' '0b00' '0900'))     # mov.l @(60,PC),r1; jsr @r1; nop; rts; nop
        self.assertGreater(program._all(image, {BASE, at})[at].end, image.end)
        found = program.functions(image, {BASE, at})
        self.assertEqual(set(found), set(program.functions(program.Image(data), {BASE})))
        self.assertIn('program.cpp', program.emit(image, found))

    def test_parts(self):
        """Many parts and few: leftovers of a larger result go away, other files stay."""
        with open(DEMO, 'rb') as f:
            image = program.Image(f.read())
        folder, size = os.path.join(self.temp.name, 'parts'), program.PART_BYTES
        found = program.functions(image, {BASE})
        try:
            program.PART_BYTES = 256
            many = program.emit(image, found)
        finally:
            program.PART_BYTES = size
        few = program.emit(image, found)
        self.assertGreater(len(many), len(few))
        self.assertEqual(sum(t.count('\nstatic const uint32_t f_') for t in many.values()), len(found))
        program.write(folder, many)
        with open(os.path.join(folder, 'notes.txt'), 'w') as f:
            f.write('mine')
        program.write(folder, few)
        self.assertEqual(sorted(os.listdir(folder)), sorted([*few, 'notes.txt']))


if __name__ == '__main__':
    unittest.main()
