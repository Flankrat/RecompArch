# SPDX-License-Identifier: GPL-3.0-or-later
"""No stretch of PowerPC machine code in the sources. A game's functions are recognised by a hash
(runtime/cpu/code_shape.h, tools/code_shape.py), never by their instructions, and tests use made-up
code. Fails for MIN_RUN or more 32-bit words in a row that all read as PowerPC instructions, however
they are written: a table, { word, mask } pairs, macros around each word, a text list, one long
hexadecimal string. A new build of a function: write its CodeShape. A test: build its code with small
helpers, or from a random number generator. ALLOWED lists what may stay, with the reason.

  python -m unittest discover -s tools/tests      (from the repo root)
  python tools/tests/test_no_game_code.py --list [N]     every run of N words or more, for a look
"""
import bisect
import os
import re
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from repo_files import repo_files  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
MIN_RUN = 8
MAX_GAP = 40   # characters between two words of a run (comments left out)

# path (or folder, ending in /) -> why it may hold such words
ALLOWED = {
    'recipes/gc/melee/options/': "Slippi's and Melee Unlocked's own patches (GPL-3.0, credited there), not the game's code",
    'tools/tests/arm_vectors.txt': 'random numbers in the registers of recorded ARM instructions; some rows read as PowerPC by chance',
    'runtime/retro_mesen/nes_old_headers.h': 'CRC-32 checksums of NES cartridges with their board and region, facts from MesenCE\'s game database (GPL-3.0-or-later); sorted, so those from 0x80 on look like a run of loads and stores',
    'tools/ps2_test/fpu_pcsx2.inc': 'operands and results of the PlayStation 2\'s arithmetic, worked out with PCSX2\'s exact floats (GPL-3.0-or-later)',
    'tools/ps2_test/vu_hardware.inc': 'operands and results of the vector units\' functions, recorded on a console by ps2autotests (ISC)',
    'tools/tests/data/psp_golden.json': 'checksums of made-up instructions run in PPSSPP (tools/tests/psp_vfpu_cases.py); some read as code by chance',
    'tools/ps3_test/programs/spus_code.h': 'our own test program for the PlayStation 3\'s helper processors, compiled from '
                                           'spus_code.c beside it; some SPU instructions read as PowerPC by chance',
    'tools/tests/test_analysis_stamp.py': 'a small function with a jump table, written for the test',
}
SKIP_TYPES = ('.png', '.jpg', '.ico', '.bin', '.dsy', '.ttf', '.ppm', '.rar', '.svg', '.bmp', '.zip', '.gz')

WORD = re.compile(r'(?<![0-9A-Za-z_])(?:0[xX]|(?<!=))([0-9A-Fa-f]{8})(?:[uU]?[lL]{0,2})(?![0-9A-Za-z_])')
LONG_HEX = re.compile(r'(?<![0-9A-Za-z_])[0-9A-Fa-f]{%d,}(?![0-9A-Za-z_])' % (8 * MIN_RUN))
BLR = 0x4E800020
MASKS = {0xFFFFFFFF, 0xFFFF0000, 0xFC000003, 0xFC000001, 0xFFE00000, 0xFC1F0000, 0xFFFFFFF0}
# extended opcodes in use: primary 31 (integer, load/store indexed, special registers) and 19
XO31 = {0, 4, 8, 10, 11, 19, 20, 23, 24, 26, 28, 32, 40, 54, 55, 60, 75, 83, 86, 87, 104, 119, 124, 136, 138, 144, 146,
        150, 151, 183, 200, 202, 215, 232, 234, 235, 246, 247, 266, 278, 279, 284, 306, 311, 316, 339, 343, 371, 375,
        407, 412, 439, 444, 459, 467, 470, 476, 491, 512, 520, 522, 523, 533, 534, 535, 536, 567, 595, 597, 598, 599,
        616, 631, 648, 650, 659, 661, 662, 663, 695, 712, 714, 715, 725, 727, 744, 746, 747, 759, 778, 790, 792, 824,
        854, 918, 922, 954, 971, 982, 983, 986, 1003, 1014}
# the primary opcodes most compiled code is made of: compares, addi/addis, branches, rlwinm, ori,
# integer arithmetic, loads and stores
COMMON = {10, 11, 14, 15, 16, 18, 19, 21, 24, 31, 32, 34, 36, 37, 38, 40, 44}
XO19 = {0, 16, 33, 50, 129, 150, 193, 225, 257, 289, 417, 449, 528}


def is_ppc(w):
    """Whether a word reads as an instruction compiled code has."""
    op, rd, ra = w >> 26, (w >> 21) & 31, (w >> 16) & 31
    if op in (10, 11):                  # cmplwi, cmpwi: bits 9 and 10 are 0
        return not w & 0x00600000
    if op in (14, 15):                  # addi, addis (li, lis)
        return op == 14 or ra == 0 or w & 0xFFFF != 0
    if 32 <= op <= 55:                  # loads and stores: a base register
        return ra != 0
    if op in (24, 25, 26, 27, 28, 29):  # ori ... andis.
        return w == 0x60000000 or w & 0xFFFF != 0
    if op == 31:
        return (w >> 1) & 0x3FF in XO31
    if op == 19:
        return (w >> 1) & 0x3FF in XO19
    if op == 16:                        # bc: a condition that is used
        return rd in (0, 2, 4, 8, 10, 12, 16, 18, 20)
    if op == 18:                        # b, bl: not a target far outside a program
        return w & 0x03FFFFFC < 0x01800000 or w & 0x03FFFFFC > 0x02800000
    return op in (7, 8, 12, 13, 20, 21, 23, 56, 57, 59, 60, 61, 63)


def reads_as_code(words):
    """Whether a run of such words is code and not a list of addresses (which read as lwz) or of
    random-looking constants: at least four kinds of instruction, most of them the common ones."""
    ops = [w >> 26 for w in words]
    return len(set(ops)) >= 4 and 10 * sum(op in COMMON for op in ops) >= 7 * len(ops)


def without_comments(path, text):
    """The text with comments blanked out (their words don't join or break a run)."""
    blank = lambda m: re.sub(r'[^\n]', ' ', m[0])
    if path.endswith(('.cpp', '.h', '.c', '.inc', '.inl', '.hlsl', '.glsl', '.java', '.kt', '.json')):
        return re.sub(r'//[^\n]*|/\*.*?\*/', blank, text, flags=re.S)
    if path.endswith(('.py', '.txt', '.sh', '.ps1', '.yml', '.cmake')):
        return re.sub(r'(?m)(?<!\S)#[^\n]*', blank, text)
    return text


def runs(path, text, least=MIN_RUN):
    """[(line, words)] of every stretch of `least` or more instructions in a row."""
    newlines = [i for i, c in enumerate(text) if c == '\n']
    line = lambda at: bisect.bisect_left(newlines, at) + 1
    out = []
    for source in (text, without_comments(path, text)):   # (a listing inside a comment counts too)
        run, start, end = [], 0, None
        def close():
            if len(run) >= least and reads_as_code(run):
                out.append((line(start), len(run)))
            run.clear()
        for m in WORD.finditer(source):
            w = int(m[1], 16)
            if end is not None and len(' '.join(source[end:m.start()].split())) > MAX_GAP:
                close()
            if run and w in MASKS:   # (a { word, mask } pair's mask)
                end = m.end()
                continue
            if is_ppc(w):
                start = start if run else m.start()
                run.append(w)
            else:
                close()
            end = m.end()
        close()
    for m in LONG_HEX.finditer(text):
        words = [int(m[0][i:i + 8], 16) for i in range(0, len(m[0]) - 7, 8)]
        if all(map(is_ppc, words)) and reads_as_code(words):
            out.append((line(m.start()), len(words)))
    return sorted(set(out))


def tracked_files():
    return [n for n in repo_files(ROOT) if not n.lower().endswith(SKIP_TYPES)]


def scan(least=MIN_RUN):
    """[(path, line, words)] over the repository, the allowed files left out."""
    out = []
    for name in tracked_files():
        if any(name == a or (a.endswith('/') and name.startswith(a)) for a in ALLOWED):
            continue
        try:
            with open(os.path.join(ROOT, *name.split('/')), encoding='utf-8') as f:
                text = f.read()
        except (OSError, UnicodeDecodeError):
            continue
        out += [(name, at, n) for at, n in runs(name, text, least)]
    return out


class NoGameCodeTest(unittest.TestCase):
    def test_repository(self):
        self.assertEqual(scan(), [], 'PowerPC code in the sources: describe it with a CodeShape instead, or use made-up '
                                     'code (see the top of this file)')

    def test_allowed_files_exist(self):
        for name in ALLOWED:
            self.assertTrue(os.path.exists(os.path.join(ROOT, *name.split('/'))), name)

    def test_finds_every_notation(self):
        # made-up code, written the ways tables of it have been
        code = [0x38600000, 0x3C808012, 0x90640010, 0x80A40014, 0x7CC32A14, 0x2C060007, 0x48000101, BLR]
        hexes = [f'0x{w:08X}' for w in code]
        for text in (', '.join(hexes), ' '.join(f'W({h}),' for h in hexes), ''.join(f'{{ {h}, ~0u }}, ' for h in hexes),
                     ''.join(f'({h}, 0xFFFF0000), ' for h in hexes), '\n'.join(f'{w:08x}' for w in code),
                     ''.join(f'// {h}\n' for h in hexes), ''.join(f'{w:08x}' for w in code),
                     ''.join(f'{h}, // a comment that explains this word at some length\n' for h in hexes)):
            self.assertEqual([n for _, n in runs('a.cpp', text)], [8], text[:60])

    def test_leaves_other_numbers(self):
        for text in ('0x80003100, 0x80003104, 0x80003108, 0x8000310C, 0x80003110, 0x80003114, 0x80003118, 0x8000311C',
                     '0x3F800000 0x3F000000 0x3E800000 0xBF800000 0xBF000000 0x40000000 0x40800000 0x00000000',
                     ' '.join(['0x00000001'] * 20)):
            self.assertEqual(runs('a.cpp', text), [])


if __name__ == '__main__':
    if '--list' in sys.argv:
        rest = sys.argv[sys.argv.index('--list') + 1:]
        for hit in scan(int(rest[0]) if rest else MIN_RUN):
            print(*hit)
        sys.exit(0)
    unittest.main()
