# SPDX-License-Identifier: GPL-3.0-or-later
"""PlayStation programs in the whole core (runtime/ps1 on Beetle PSX), once compiled by tools/mips and once in the core's
interpreter: both must leave the numbers written down here and the same picture. The programs (ps1/*.c) are ours,
set the hardware up themselves and need no system file; the disc is made here.

The compiled programs are kept in ps1/programs.zip, because not every clang makes MIPS code. Make it anew with
  python tools/tests/test_ps1_core.py --make      (needs a clang with MIPS support and ld.lld)

Skipped without a C compiler, and where the core hasn't been fetched (python tools/ps1/fetch_core.py).

  python -m unittest discover -s tools/tests -p test_ps1_core.py
"""
import os
import re
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.dirname(HERE)
sys.path[:0] = [HERE, TOOLS, os.path.join(TOOLS, 'ps1')]
import build_core                                               # noqa: E402
import disc_sectors                                             # noqa: E402
import fetch_core                                               # noqa: E402
from cxx_compiler import find_cxx                               # noqa: E402
from mips import emit, flow, isa                                # noqa: E402
from ps1 import exe                                             # noqa: E402
from test_disc_images import FILES, volume                      # noqa: E402
from test_mips_programs import FOR_MIPS, linker, loaded_bytes   # noqa: E402

CXX = find_cxx()
CACHE = os.path.abspath(fetch_core.default_cache())
KEPT = os.path.join(HERE, 'ps1', 'programs.zip')
LEVELS = ('-O0', '-O2')

SECTORS = volume(FILES)
FILE_AT = next(n for n, s in enumerate(SECTORS) if s == FILES['GAME/BIG.DAT'][:2048])


def file_sum():
    total = 0
    for w in struct.unpack('<1536I', b''.join(SECTORS[FILE_AT:FILE_AT + 3])):
        total = (total * 31 + w) & 0xFFFFFFFF
    return total


WORD = struct.Struct('<I')
PRODUCT = 0x12345678 * 0x9ABCDEF0
HI_LO = (PRODUCT >> 32 ^ PRODUCT) & 0xFFFFFFFF
# program: (frames to run, what it leaves, picture size). None: only "the same both ways"
PROGRAMS = {
    # two pixels each: the background, a rectangle, the triangle's middle, the see-through rectangle on it, the texture's
    # first two texels (a hole and 0x8061), background again, the copied rectangle, texture below
    'picture': (30, [0x20802080, 0x7FFF7FFF, None, None, None, 0x20802080, None, None], '350x240'),
    # RTPS by hand: 110, 220, 2000; depth; 160 + 110 * 256 / 2000 and 120 + 220 * 256 / 2000; no flags; NCLIP; two words; zeros
    'geometry': (5, [110, 220, 2000, 2000, 148 << 16 | 174, 0, 5000, 200 << 16 | 100, 1000, 15], None),
    # the pad's answers (nothing, nothing, then frame * 111h pressed), five blanks, timer ticks, undisturbed
    'irqpad': (30, [0x415AFFFF, 0x415AFFFF, 0x415AEEFE, 0x415ADDFD, 0x415ACCFC, 5, None, 1, 1], '350x240'),
    'disc': (60, [3, 2, 3, 2, 3, 2, 0, int.from_bytes(b'SCEA', 'big'), 3, 1, WORD.unpack(b'\1CD0')[0], WORD.unpack(b'TEST')[0], 1, 1, 1, file_sum()], None),
    # the program's way out sees the drive's, a timer's and the blank's interrupt, a function runs on after that; ticks; chains
    # (no answer, taken out, not there; order, answer, both; not called any more); jumps; depth; memmove; new code
    'interrupts': (60, [4, 0x20, 1, 1, 1, 0, 1, 0, 1, 0x55, 1, 0, 20, 20, 10, 0x447A3, 1, 21, 0x1F24, 0x1F1C, 8], None),
    # the same program with a disc that has no region letters
    'unmarked': (60, [3, 2, 3, 2, 3, 5, 0x80], None),
    'corners': (60, [5 * 1500 + 50, 11, 12, 13, 14, 6, 110, 210, 15, 0xFFFFFF, 510, 16, 17, 5 << 16 | 77, 77, 1, 1, 1, 1], '350x240'),
    'services': (60, [0x4321, 12, 0, 1, HI_LO, 0, 1, 1, 1, 0x41, 1, 1, 0x10002, 0x400080, 0x400080, 0x1F001F, 0x03E003E0], '350x240'),
    'system': (30, [6, 0, 1, -1234 & 0xFFFFFFFF, 1, 1, 0, 1, 12, 1, 0, 0, 0, 1, 0, 2, 123, 1, 1, 1, None, 0x41, None, 1, 1, 1], None),
}

SOURCE = {'unmarked': 'disc'}
DISC_LETTERS = {'disc': 'SCEA', 'unmarked': '-'}


def compile_all():
    out = {}
    with tempfile.TemporaryDirectory() as tmp:
        x = os.path.join(tmp, 'x')
        with open(x + '.ld', 'w') as f:
            f.write('SECTIONS { . = 0x80010000; .all : { *(.start) *(.text*) *(.rodata*) *(.data*) *(.bss*) *(COMMON) }'
                    ' /DISCARD/ : { *(.reginfo) *(.MIPS*) *(.pdr) *(.comment) *(.note*) } }')
        for name in sorted(set(PROGRAMS) - set(SOURCE)):
            for level in LEVELS:
                subprocess.run([*CXX, '-x', 'c', *FOR_MIPS, level, f'-DFILE_AT={FILE_AT}', os.path.join(HERE, 'ps1', name + '.c'), '-o', x + '.o'], check=True)
                subprocess.run([linker(), '-T', x + '.ld', '-e', '_start', x + '.o', '-o', x], check=True)
                start, data = loaded_bytes(x)
                with open(x, 'rb') as f:
                    out[name + level] = exe.build(start, struct.unpack_from('<I', f.read(28), 24)[0], data)
    return out


@unittest.skipUnless(CXX, 'no C compiler')
@unittest.skipUnless(fetch_core.is_fetched(CACHE), 'the PlayStation core is not fetched (python tools/ps1/fetch_core.py)')
class Core(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.objects = build_core.objects(CXX, os.path.join(CACHE, 'ps1-core-objects'))
        with zipfile.ZipFile(KEPT) as z:
            cls.programs = {n: z.read(n) for n in z.namelist()}

    def run_one(self, tmp, name, level, disc):
        program = self.programs[SOURCE.get(name, name) + level]
        game = exe.PsxExe.read(program)
        prog = flow.Program(isa.R3000A, [flow.Piece(game.base, game.data)], [game.entry]).find()
        for file, text in emit.write(prog, bus='ps1_bus.h').items():
            with open(os.path.join(tmp, file), 'w') as f:
                f.write(text)
        with open(os.path.join(tmp, 'program'), 'wb') as f:
            f.write(program)
        host = os.path.join(tmp, 'host.exe')
        includes = [f'-I{d}' for d in (tmp, os.path.join(build_core.RUNTIME, 'ps1'), os.path.join(build_core.RUNTIME, 'mips'))]
        subprocess.run([*CXX, '-x', 'c', '-O1', '-Wall', '-Werror', '-Wno-unused', '-D_CRT_SECURE_NO_WARNINGS', *includes,
                        os.path.join(HERE, 'ps1', 'host.c'), *[os.path.join(tmp, n) for n in os.listdir(tmp) if n.endswith('.c')],
                        '-x', 'none', *self.objects, *([] if os.name == 'nt' else ['-lm', '-lpthread', '-ldl']), '-o', host], check=True)
        out = []
        for how in ('compiled', 'interpreted'):
            r = subprocess.run([host, os.path.join(tmp, 'program'), str(PROGRAMS[name][0]), how, *([disc, DISC_LETTERS[name]] if name in DISC_LETTERS else [])],
                               capture_output=True, text=True, timeout=300)
            self.assertEqual(r.returncode, 0, r.stdout[-500:] + r.stderr[-500:])
            numbers, _, rest = r.stdout.partition('\n')
            out.append(([int(x, 16) for x in numbers.split()], dict(re.findall(r'(\w+)=(\S+)', rest)), r.stderr))
        return out

    def test_left_out(self):
        # what fetch_core.py leaves out stays out when the commit is moved
        for folder, _, names in os.walk(fetch_core.folder_of(CACHE)):
            for name in names:
                with open(os.path.join(folder, name), encoding='utf-8', errors='replace') as f:
                    text = f.read()
                self.assertNotRegex(text, r'LoadSBI|SBI\\0|\.sbi"|OpenBIOS|stb_vorbis|rvorbis_open', name)
                where = os.path.relpath(os.path.join(folder, name), fetch_core.folder_of(CACHE)).replace(os.sep, '/')
                if where in fetch_core.NOT_TAKEN:
                    self.assertIn('Written for RecompArch', text, where)

    def test_programs(self):
        with tempfile.TemporaryDirectory() as disc_folder:
            with open(os.path.join(disc_folder, 'd.bin'), 'wb') as f:
                for n, s in enumerate(SECTORS + [bytes(2048)] * 150):
                    f.write(disc_sectors.mode2(s, n))
            disc = os.path.join(disc_folder, 'd.cue')
            with open(disc, 'w') as f:
                f.write('FILE "d.bin" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n')
            for name, (_, want, size) in PROGRAMS.items():
                for level in LEVELS:
                    with self.subTest(program=name, level=level), tempfile.TemporaryDirectory() as tmp:
                        (numbers, info, text), (other, other_info, other_text) = self.run_one(tmp, name, level, disc)
                        self.assertEqual(info['ended'], '1')
                        self.assertEqual([w if w is None else n for n, w in zip(numbers, want)] + numbers[len(want):], want)
                        self.assertEqual(numbers, other)
                        self.assertEqual((info['picture'], text), (other_info['picture'], other_text))
                        self.assertNotIn('unknown', info)
                        if size:
                            self.assertEqual(info['size'], size)
                        # the one run is compiled code, but for a turn of the interpreter around an interrupt; the other isn't
                        self.assertGreater(int(info['compiled']), 200)
                        self.assertLess(int(info['interpreted']) * 20, int(other_info['interpreted']))
                        self.assertEqual(other_info['compiled'], '0')
                        if name == 'system':
                            self.assertEqual(text, 'text -5 00042 beef ok z%\n')
                        if name == 'interrupts':
                            self.assertEqual(text, '[   ab|cd   |ef|    i|  kl]\n')


@unittest.skipUnless(CXX, 'no C compiler')
class System(unittest.TestCase):
    def test_damaged_memory(self):
        # (needs no core)
        with tempfile.TemporaryDirectory() as tmp:
            x = os.path.join(tmp, 'x.exe')
            includes = [f'-I{os.path.join(build_core.RUNTIME, d)}' for d in ('ps1', 'mips')]
            subprocess.run([*CXX, '-x', 'c', '-O1', '-Wall', '-Werror', '-D_CRT_SECURE_NO_WARNINGS', *includes, os.path.join(HERE, 'ps1', 'damage.c'),
                            os.path.join(build_core.RUNTIME, 'ps1', 'ps1_system.c'), '-o', x], check=True)
            r = subprocess.run([x], capture_output=True, text=True, timeout=60)
            self.assertEqual((r.returncode, r.stdout), (0, 'ok\n'))


class Sectors(unittest.TestCase):
    def test_codes_catch_a_changed_byte(self):
        s = disc_sectors.mode2(SECTORS[16], 16)
        self.assertEqual((len(s), s[12:16]), (2352, b'\x00\x02\x16\x02'))
        self.assertEqual(disc_sectors.edc(s[16:2072]), s[2072:2076])
        # over data and its own check the remainder is 0
        self.assertEqual(disc_sectors.edc(s[16:2076]), bytes(4))
        self.assertNotEqual(disc_sectors.edc(s[16:100] + b'x' + s[101:2076]), bytes(4))


if __name__ == '__main__':
    if '--make' in sys.argv:
        with zipfile.ZipFile(KEPT, 'w', zipfile.ZIP_DEFLATED) as kept:
            for n, d in compile_all().items():
                kept.writestr(zipfile.ZipInfo(n, (2026, 12, 22, 0, 0, 0)), d, zipfile.ZIP_DEFLATED)
        print(KEPT, os.path.getsize(KEPT), 'bytes')
    else:
        unittest.main()
