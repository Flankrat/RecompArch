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

# the disc: the disc readers' test files, and for each level the program files.c starts (its bytes come later, 4 sectors at most)
CHILD_BASE, CHILD_STACK, CHILD_SECTORS = 0x80140000, 0x80178000, 4
SECTORS = volume({**FILES, **{f'CHILD{level[2]}.EXE': f'the program of {level}'.encode().ljust(CHILD_SECTORS * 2048, b'-') for level in LEVELS}})
CHILD_AT = {level: next(n for n, s in enumerate(SECTORS) if s.startswith(f'the program of {level}'.encode())) for level in LEVELS}
FILE_AT = next(n for n, s in enumerate(SECTORS) if s == FILES['GAME/BIG.DAT'][:2048])
# after them on the disc: the parts overlay.c loads (for each level three times three sectors), sound, zeros; then a sound track
PART_BASE, PART_SECTORS = 0x80180000, 3
PARTS_AT = {level: len(SECTORS) + 8 + 9 * n for n, level in enumerate(LEVELS)}
XA_AT, XA_SECTORS = len(SECTORS) + 40, 240


def xa_square(level):
    """2304 bytes: 18 groups of 28 samples, half of them up and half down, as loud as `level` (1 to 7) says, on both sides."""
    group = bytes(16) + bytes([level * 0x11] * 56 + [(16 - level) * 0x11] * 56)
    return group * 18


def disc_image(parts, children):
    """The data track (parts: {level: [three parts' bytes]}, children: {level: a program}) and the sound track."""
    out = {n: disc_sectors.mode2(s, n) for n, s in enumerate(SECTORS)}
    for level, three in parts.items():
        for k, data in enumerate(three):
            for n in range(PART_SECTORS):
                at = PARTS_AT[level] + PART_SECTORS * k + n
                out[at] = disc_sectors.mode2(data[2048 * n:2048 * (n + 1)], at)
    for level, data in children.items():
        for n in range(CHILD_SECTORS):
            out[CHILD_AT[level] + n] = disc_sectors.mode2(data[2048 * n:2048 * (n + 1)], CHILD_AT[level] + n)
    # one sector in four is ours (channel 1); three louder ones of channel 2 lie between
    for n in range(XA_SECTORS):
        out[XA_AT + n] = disc_sectors.xa(xa_square(7 if n % 4 else 4), XA_AT + n, 2 if n % 4 else 1)
    data = b''.join(out.get(n) or disc_sectors.mode2(b'', n) for n in range(XA_AT + XA_SECTORS + 150))
    # 42 samples a wave, 8000 on the left, 4000 on the right
    wave = struct.pack('<2h', 8000, 4000) * 21 + struct.pack('<2h', -8000, -4000) * 21
    return data, wave * (588 * 200 // 42)


def file_sum():
    total = 0
    for w in struct.unpack('<1536I', b''.join(SECTORS[FILE_AT:FILE_AT + 3])):
        total = (total * 31 + w) & 0xFFFFFFFF
    return total


# no file at first; four times saved and read back, no failure; caught, missed, moved; then the numbers themselves
GAME = [0, 4, 0, 1, 1, 1, None, None, None, None, None]
WORD = struct.Struct('<I')
PRODUCT = 0x12345678 * 0x9ABCDEF0
HI_LO = (PRODUCT >> 32 ^ PRODUCT) & 0xFFFFFFFF
# program: (frames to run, what it leaves, picture size). None: only "the same both ways"
PROGRAMS = {
    # two pixels each: the background, a rectangle, the triangle's middle, the see-through rectangle on it, the texture's
    # first two texels (a hole and 0x8061), background again, the copied rectangle, texture below; the DMA is done, its last shape; 24 shapes in blocks of 1, 4, 5, 8, 16 words;
    # a block larger than the FIFO while a picture is read back: done, what was read, what was drawn then; one piece behind a large shape:
    # done, at once, the shape long after; the stopped list's channel, its place
    'picture': (200, [0x20802080, 0x7FFF7FFF, None, None, None, 0x20802080, None, None, 0, 0x7C1F7C1F, 24, 24, 24, 24, 24, 0, 0x1F001F, 0x03E003E0, 0, 1, 1, 4, 1], '350x240'),
    # RTPS by hand: 110, 220, 2000; depth; 160 + 110 * 256 / 2000 and 120 + 220 * 256 / 2000; no flags; NCLIP; two words; zeros
    'geometry': (5, [110, 220, 2000, 2000, 148 << 16 | 174, 0, 5000, 200 << 16 | 100, 1000, 15], None),
    # the pad's answers (nothing, nothing, then frame * 111h pressed), five blanks, timer ticks, undisturbed; the second pad (frame * 1003h)
    'irqpad': (30, [0x415AFFFF, 0x415AFFFF, 0x415AEEFE, 0x415ADDFD, 0x415ACCFC, 5, None, 1, 1, 0x415AFFFF, 0x415AFFFF, 0x415AFCEF, 0x415AF9DF, 0x415AF6CF], '350x240'),
    'disc': (60, [3, 2, 3, 2, 3, 2, 0, int.from_bytes(b'SCEA', 'big'), 3, 1, WORD.unpack(b'\1CD0')[0], WORD.unpack(b'TEST')[0], 1, 1, 1, file_sum()], None),
    # the program's way out sees the drive's, a timer's and the blank's interrupt, a function runs on after that; ticks; chains
    # (no answer, taken out, not there; order, answer, both; not called any more); jumps; depth; events that only remember; memmove; new code
    'sound': (90, [0x567, 0x1234, 0x12340567, 0, 0, 0, 1, 1, 3, 1, 0, 1], None),
    'discsound': (300, [3, 2, 3, 3, 3, 3, 3, 2, 3, 3, 3, 2, 1, 3, 2], None),
    'overlay': (240, 'overlay_numbers', None),
    'files': (900, 'file_numbers', None),
    'timing': (30, None, None),
    'game': (700, GAME, '350x240'),
    # wires: good, new, 128 bytes, ..., wrong check byte ('N'), not written; events of a new card, no card, a cleared one; files
    'cards': (60, [0x47, 8, 128, 0x47, 0x47, 0, 1, 0x4E, 0, 1, 0x2000, 0x2000, 1, 0x100, 1, 0x2000, 1, 4, 0x4D43, 4, 4, 4, 1, 1, 0x47, 1,
                   -1, 2, 1, -1, 0x11, 256, 0x1E00, 1024, 0x2000, -1, 0x16, 1, 1024, 1, 0, 0, 4, 1, 1, -1, 0x1C, 1, ord('O'), 0x4000, 64,
                   1, ord('T'), 0, 1, 1, 1, ord('N'), 1, 1, 1, 0, -1, 0x13], None),
    # opened, written, a sector, its time, right; the end; a cut chain; a size that can't be; a worn out sector; blocks apart; code; the scratchpad
    'badcards': (200, [2, 1024, 1, 1, 1, 128, -1, 0x16, -1, 0x10, 0, -1, 0x10, -1, 128, -1, 0x10, -1, 0x16, 256, 1, 1, 1, 1, 1, 1, 256, 1, 1, 1, 1, 2,
                       1, 0x434D, 0x1000FFFF, 0x1000FFFF, 1, 0x1000FFFF, 1, 1, 1, 0x1000FFFF, 0], None),
    'interrupts': (60, [4, 0x20, 1, 1, 1, 0, 1, 0, 1, 0x155, 1, 0, 20, 20, 10, 0x447A3, 1, 21, 0, 1, 1, 0, 0x1F24, 0x1F1C, 8, 1, 1, 0, 2, 1, 0, 3], None),
    # the same discs through our own reader (ps1_reader.c), from images that keep all of a sector, all but sync and header, its data only
    # (a sound sector's data alone is no sound: discsound only with the first two)
    **{f'{name}_own{kept}': name for name in ('disc', 'files', 'discsound') for kept in (2352, 2336, 2048) if (name, kept) != ('discsound', 2048)},
    # the same program with a disc that has no region letters
    'unmarked': (60, [3, 2, 3, 2, 3, 5, 0x80], None),
    'corners': (60, [5 * 1500 + 50, 11, 12, 13, 14, 6, 110, 210, 15, 0xFFFFFF, 510, 0, 0, 0xFFFFFF, 0, 7, 0, 16, 17, 5 << 16 | 77, 0x56781234, 77, 1, 1, 1, 1, 0x345678, 0x345678, 0x5678, 0x78, 0x5678, 0x78,
                    *[0xAABBCC12, 0x12345678, 0xAABB1234, 0x345678DD, 0xAA123456, 0x5678CCDD, 0x12345678, 0x78BBCCDD] * 2], '350x240'),
    'services': (60, [0x4321, 1, 12, 0, 1, HI_LO, 0, 1, 1, 1, 0x41, 1, 1, 0x10002, 0x400080, 0x400080, 0x1F001F, 0x03E003E0], '350x240'),
    'system': (30, [6, 0, 1, -1234 & 0xFFFFFFFF, 1, 1, 0, 1, 12, 1, 0, 0, 0, 1, 0, 2, 123, 1, 1, 1, None, 0x41, None, 1, 1, 1], None),
}

OWN = {name: like for name, like in PROGRAMS.items() if isinstance(like, str)}
PROGRAMS.update({name: PROGRAMS[like] for name, like in OWN.items()})
SOURCE = {'unmarked': 'disc', **OWN}
DISC_LETTERS = {**{name: 'SCEA' for name in OWN}, 'disc': 'SCEA', 'files': 'SCEA', 'discsound': 'SCEA', 'overlay': 'SCEA', 'unmarked': '-'}
# (loudest left, waves in ten frames left, the same right) while the program had LISTEN at 1, 2, 3; None: anything
# Ten frames are 0.1672 s; the core gives out three quarters of full level.
#   sound: 7 * 4096, a quarter of it on the left, an eighth on the right; 44100 / 28 and 22050 / 28 waves a second
#   discsound: 4 * 4096 / 2 (and what the filter from 37800 to 44100 adds at the edges), 37800 / 28 waves; nothing; 8000 / 2 and 4000 / 2, 1050 waves
HEARD = {'sound': {1: ((5300, 5400), (261, 265), (2650, 2700), (130, 133))},
         'discsound': {1: ((6100, 7400), (224, 228), (6100, 7400), (224, 228)), 2: ((0, 0),) * 4,
                       3: ((2990, 3010), (174, 177), (1490, 1510), (174, 177))}}


def overlay_numbers():
    """What overlay.c must find, worked out the same way here."""
    def work(part):
        total = part
        for k in range(10):
            total = total * 2 + 1 + k * (part + 3)
        return total

    def table(part, n):
        return {1: 22 + part, 2: 33 * (n + 1), 3: n << 8 | part, 4: 0x44}[n + part]
    out = [v for turn in (1, 2) for part in range(3) for v in (100 + part, work(part), table(part, turn))]
    return out + [0 + 1 + 4 + 9 + 16, 101, 30, 0x63, 7]


def file_numbers(level):
    """What files.c and files_child.c must find."""
    def child(a, b):
        x = 1
        for _ in range(200):
            x = x * 3 + (x >> 7) + a & 0xFFFFFFFF
        return [a << 4 | b, x, CHILD_STACK - 1 >> 16, 0]
    data = FILES['GAME/BIG.DAT']
    text = int.from_bytes
    return [2, 0x1800, 1, file_sum(), -1, 0x16, 0x1000, 0x800, 0x800, WORD.unpack_from(data, 0x800)[0], 0, -1, 0x16, 0, 2, -1, 9, -1, 2, -1, -1, 0x13,
            2, 2, -1, 1, 2, 2, 1, 14, 0x18, 1, text(b'BIG.', 'little'), len(data), FILE_AT, 0, 4, 0, FILE_AT, -1, 1, WORD.unpack(b'\1CD0')[0], -1, 1, WORD.unpack(b'\1CD0')[0], 1,
            1, 1, 2, 7, 0, 0, 1, CHILD_BASE, 5, 1, 1, *child(3, 4), 1, 0x600D, *child(1, 0)]


def flags_for(level):
    return [f'-DFILE_AT={FILE_AT}', f'-DXA_AT={XA_AT}', f'-DPARTS_AT={PARTS_AT[level]}', f'-DCHILD="cdrom:\\\\CHILD{level[2]}.EXE;1"']


def compile_all(only=None):
    """{program and level: PlayStation program file}, and {'overlay_part' number and level: its bytes}."""
    out = {}
    names = [(n, n, 0x80010000, []) for n in sorted(set(PROGRAMS) - set(SOURCE))]
    names += [(f'overlay_part{k}', 'overlay_part', PART_BASE, [f'-DPART={k}']) for k in range(3)]
    names += [('files_child', 'files_child', CHILD_BASE, [])]
    with tempfile.TemporaryDirectory() as tmp:
        x = os.path.join(tmp, 'x')
        for name, source, base, more in names:
            if only and not name.startswith(tuple(only)):
                continue
            with open(x + '.ld', 'w') as f:
                f.write(f'SECTIONS {{ . = {base:#x}; .all : {{ *(.start) *(.text*) *(.rodata*) *(.data*) *(.bss*) *(COMMON)'
                        + (f' . = {base + 0x1000:#x}; *(.far)' if name == 'overlay_part0' else '')
                        + ' } /DISCARD/ : { *(.reginfo) *(.MIPS*) *(.pdr) *(.comment) *(.note*) } }')
            for level in LEVELS:
                subprocess.run([*CXX, '-x', 'c', *FOR_MIPS, level, *flags_for(level), *more, os.path.join(HERE, 'ps1', source + '.c'), '-o', x + '.o'], check=True)
                subprocess.run([linker(), '-T', x + '.ld', *(['-e', '_start'] if source == name else []), x + '.o', '-o', x], check=True)
                start, data = loaded_bytes(x)
                if source == name:
                    with open(x, 'rb') as f:
                        data = exe.build(start, struct.unpack_from('<I', f.read(28), 24)[0], data, **({'stack': CHILD_STACK} if name == 'files_child' else {}))
                    assert name != 'files_child' or len(data) <= CHILD_SECTORS * 2048, (level, len(data))
                else:
                    assert len(data) <= (6144 if name.endswith('0') else 2048), (name, level, len(data))
                out[name + level] = data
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
        pieces = [('main', prog)]
        for k in range(2) if name == 'overlay' else ():   # (nobody has seen the third)
            data = self.programs[f'overlay_part{k}{level}']
            entries = [w for w in struct.unpack_from('<3I', data, 4) if w]
            pieces.append((f'part{k}', flow.Program(isa.R3000A, [flow.Piece(PART_BASE, data)], entries).find()))
        if SOURCE.get(name, name) == 'files':
            child = exe.PsxExe.read(self.programs['files_child' + level])
            pieces.append(('child', flow.Program(isa.R3000A, [flow.Piece(child.base, child.data)], [child.entry]).find()))
        for piece, prog in pieces:
            for file, text in emit.write(prog, piece, bus='ps1_bus.h').items():
                with open(os.path.join(tmp, file), 'w') as f:
                    f.write(text)
        with open(os.path.join(tmp, 'program'), 'wb') as f:
            f.write(program)
        host = os.path.join(tmp, 'host.exe')
        includes = [f'-I{d}' for d in (tmp, os.path.join(build_core.RUNTIME, 'ps1'), os.path.join(build_core.RUNTIME, 'mips'))]
        subprocess.run([*CXX, '-x', 'c', '-O1', '-Wall', '-Werror', '-Wno-unused', '-D_CRT_SECURE_NO_WARNINGS', *includes,
                        '-DPIECES=' + ' '.join(f'PIECE({p})' for p, _ in pieces[1:]), os.path.join(HERE, 'ps1', 'host.c'), *[os.path.join(tmp, n) for n in os.listdir(tmp) if n.endswith('.c')],
                        '-x', 'none', *self.objects, *([] if os.name == 'nt' else ['-lm', '-lpthread', '-ldl']), '-o', host], check=True)
        if name in OWN:
            disc = f'{name.rsplit("_", 1)[1]}:{os.path.dirname(disc)}'
        out = []
        for how in ('compiled', 'interpreted'):
            r = subprocess.run([host, os.path.join(tmp, 'program'), str(PROGRAMS[name][0]), how, *([disc, DISC_LETTERS[name]] if name in DISC_LETTERS else [])],
                               capture_output=True, text=True, timeout=300)
            self.assertEqual(r.returncode, 0, r.stdout[-500:] + r.stderr[-500:])
            numbers, _, rest = r.stdout.partition('\n')
            if name == 'cards':
                self.check_cards(os.path.join(tmp, 'program'))
            out.append(([int(x, 16) for x in numbers.split()], dict(re.findall(r'(\w+)=(\S+)', rest)), r.stderr))
        return out

    def write_disc(self, folder):
        data, sound = disc_image({level: [self.programs[f'overlay_part{k}{level}'] for k in range(3)] for level in LEVELS}, {level: self.programs['files_child' + level] for level in LEVELS})
        for name, content in (('d.bin', data), ('a.bin', sound)):
            with open(os.path.join(folder, name), 'wb') as f:
                f.write(content)
        with open(os.path.join(folder, 'd.cue'), 'w') as f:
            f.write('FILE "d.bin" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n'
                    'FILE "a.bin" BINARY\n  TRACK 02 AUDIO\n    PREGAP 00:02:00\n    INDEX 01 00:00:00\n')
        return os.path.join(folder, 'd.cue')

    def test_notice_of_the_helpers(self):
        """libretro-common's files: MIT, and the text that goes beside the program names every copyright line in them"""
        with open(os.path.join(TOOLS, '..', 'runtime', 'ps1', 'core', 'libretro-common-LICENSE.txt'), encoding='utf-8') as f:
            kept = ' '.join(f.read().split())
        with open(os.path.join(TOOLS, '..', 'runtime', 'ps1', 'core', 'files.txt'), encoding='utf-8') as f:
            names = [n for n in f.read().split('\n') if n.startswith('libretro-common/')]
        self.assertGreater(len(names), 50)
        for name in names:
            with open(os.path.join(fetch_core.folder_of(CACHE), name), encoding='utf-8', errors='replace') as f:
                text = ' '.join(re.sub(r'^[ /*]+', '', line) for line in f).split()
            text = ' '.join(text)
            if name.endswith('.inc'):   # (a table that rstrtod.c takes in: its notice is there)
                continue
            self.assertIn('Permission is hereby granted, free of charge', text, name)
            lines = re.findall(r'Copyright \(C\) [-0-9]+ [A-Z]\w+ \w+ \w+', text)
            self.assertTrue(lines, name)
            for line in lines:
                self.assertIn(line, kept, name)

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

    def check_cards(self, program):
        """What cards.c left on its two cards, read as the format's description says."""
        cards = []
        for n in range(2):
            with open(f'{program}.card{n}', 'rb') as f:
                cards.append(f.read())
            os.remove(f'{program}.card{n}')
        first, second = cards
        written = bytes((n * 7 + (n >> 8) + 3) & 0xFF for n in range(1024))
        frames = [first[128 * n:128 * (n + 1)] for n in range(16)]
        for f in frames + [second[128 * n:128 * (n + 1)] for n in range(36)]:
            check = 0
            for b in f:
                check ^= b
            self.assertEqual(check, 0, f)
        self.assertEqual(frames[0][:2] + frames[0][-1:], b'MC\x0e')
        entries = [(f[0], int.from_bytes(f[4:8], 'little'), int.from_bytes(f[8:10], 'little'), f[10:31].rstrip(b'\0')) for f in frames[1:4]]
        self.assertEqual(entries, [(0x51, 0x4000, 1, b'BATEST-00000ONE'), (0x53, 0, 0xFFFF, b''), (0x51, 0x2000, 0xFFFF, b'BATEST-00000NEW')])
        self.assertEqual({f[0] for f in frames[4:]}, {0xA0})
        self.assertEqual(first[0x2000:0x2100], written[:256])
        self.assertEqual(first[0x2000 + 0x1E00:0x2000 + 0x2200], written)       # (over the border of its two blocks)
        # the second was written by its wires, then formatted by the console: what lay beyond the directory stays
        self.assertEqual(second[100 * 128:101 * 128], b'\x5a' * 128)
        self.assertEqual(second[101 * 128:102 * 128] + second[103 * 128:104 * 128], written[:128] * 2)
        self.assertEqual(second[102 * 128:103 * 128], bytes(128))
        self.assertEqual([second[128 * n] for n in range(1, 16)], [0xA0] * 15)

    def check_numbers(self, name, level, numbers, other, want, info, other_info):
        if want == 'overlay_numbers':
            want = overlay_numbers()
        elif want == 'file_numbers':
            want = file_numbers(level)
        if want is not None:
            want = [w if w is None else w & 0xFFFFFFFF for w in want]
            self.assertEqual([w if w is None else n for n, w in zip(numbers, want)] + numbers[len(want):], want)
        if name == 'timing':
            # compiled code takes the interpreter's time, but for a few cycles
            self.assertEqual((len(numbers), numbers[-1], info['interpreted']), (41, 1, '0'))
            self.assertEqual([n for n, (a, b) in enumerate(zip(numbers, other)) if abs(a - b) > 6], [], (numbers, other))
        else:
            self.assertEqual(numbers, other)
        for k, expected in HEARD.get(SOURCE.get(name, name), {}).items():
            for got in (info, other_info):
                values = [int(v) for v in got[f'sound{k}'].split('/')]
                for v, (low, high) in zip(values, expected):
                    self.assertTrue(low <= v <= high, (k, values, expected))

    def test_programs(self):
        with tempfile.TemporaryDirectory() as disc_folder:
            disc = self.write_disc(disc_folder)
            for name, (_, want, size) in PROGRAMS.items():
                for level in LEVELS:
                    # (ignore_cleanup_errors: on Windows host.exe can stay locked for a moment after it has ended)
                    with self.subTest(program=name, level=level), tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
                        (numbers, info, text), (other, other_info, other_text) = self.run_one(tmp, name, level, disc)
                        self.assertEqual(info['ended'], '1')
                        self.check_numbers(name, level, numbers, other, want, info, other_info)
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
                        if SOURCE.get(name, name) == 'files':
                            self.assertEqual(text, 'text by its handle\n')
                        if name == 'interrupts':
                            self.assertEqual(text, '[   ab|cd   |ef|    i|  kl|7  ]\n')


@unittest.skipUnless(CXX, 'no C compiler')
class System(unittest.TestCase):
    def test_damaged_memory(self):
        # (needs no core)
        with tempfile.TemporaryDirectory() as tmp:
            x = os.path.join(tmp, 'x.exe')
            includes = [f'-I{os.path.join(build_core.RUNTIME, d)}' for d in ('ps1', 'mips')]
            subprocess.run([*CXX, '-x', 'c', '-O1', '-Wall', '-Werror', '-D_CRT_SECURE_NO_WARNINGS', *includes, os.path.join(HERE, 'ps1', 'damage.c'),
                            *[os.path.join(build_core.RUNTIME, 'ps1', n) for n in ('ps1_system.c', 'ps1_cards.c', 'ps1_disc.c')], '-o', x], check=True)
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
