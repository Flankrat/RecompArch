# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of tools/n3ds/system_font.py: the shared font archive made from Unifont-style .hex glyphs. The glyphs here are
made up for the test. The file is read back the way its users do: a RomFS reader as the system's (root folder, file
entries by name), an LZ11 decoder, and a CFNT reader that finds glyphs as libctru's font functions do (CMAP chain,
CWDH, cells of (width+1) x (height+1)). Glyphs are read as the graphics chip draws them: through the texture coordinates
libctru works out, from an A4 texture of 8x8 Z-order tiles whose first row in memory lies at v = 1. The relocation
rule the system applies (pointers 8 bytes into sections that follow each other) is checked too.
"""
import contextlib
import io
import os
import struct
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..'))
from n3ds import console_symbols, system_font  # noqa: E402

# made-up glyphs: 'A' a frame (8 wide), U+3042 a cross (16 wide), U+4E00 a bar (16 wide), '?' a dot, U+FFFD all set
FRAME = 'FF' + '81' * 14 + 'FF'
CROSS = '0180' * 7 + 'FFFF' * 2 + '0180' * 7
BAR = '0000' * 7 + 'FFFE' + '0000' * 8
HEX = f'0041:{FRAME}\n0042:{"00" * 16}\n003F:{"00" * 7 + "18" + "00" * 8}\n3042:{CROSS}\n4E00:{BAR}\nFFFD:{"FF" * 16}\n'


def lz11_decode(data):
    """The system's decoder (APT's DecompressLZ11), written again from the format"""
    head = struct.unpack_from('<I', data)[0]
    assert head & 0xFF == 0x11
    size, k, out = head >> 8, 4, bytearray()
    while len(out) < size:
        flags = data[k]
        k += 1
        for bit in range(8):
            if len(out) >= size:
                break
            if flags & 0x80 >> bit:
                b1 = data[k]
                if b1 >> 4 == 0:
                    length, offset, k = ((b1 & 15) << 4 | data[k + 1] >> 4) + 0x11, ((data[k + 1] & 15) << 8 | data[k + 2]) + 1, k + 3
                elif b1 >> 4 == 1:
                    length = ((b1 & 15) << 12 | data[k + 1] << 4 | data[k + 2] >> 4) + 0x111
                    offset, k = ((data[k + 2] & 15) << 8 | data[k + 3]) + 1, k + 4
                else:
                    length, offset, k = (b1 >> 4) + 1, ((b1 & 15) << 8 | data[k + 1]) + 1, k + 2
                for _ in range(length):
                    out.append(out[-offset])
            else:
                out.append(data[k])
                k += 1
    return bytes(out)


def romfs_file(image, name):
    """The system's RomFS lookup in the root folder (as RomFS::GetFile does) -> bytes or None"""
    h = struct.unpack_from('<10I', image)
    dir_table, file_table, data_at = h[3], h[7], h[9]
    first_file = struct.unpack_from('<6I', image, dir_table)[3]
    at = first_file
    while at != 0xFFFFFFFF:
        parent, nxt, offset, length, same_hash, name_len = struct.unpack_from('<IIQQII', image, file_table + at)
        text = image[file_table + at + 0x20:file_table + at + 0x20 + name_len].decode('utf-16-le')
        if text == name:
            return image[data_at + offset:data_at + offset + length]
        at = nxt
    return None


def romfs_hash(parent, name):
    """3dbrew's RomFS name hash, written again from the page (UTF-16 code units)"""
    h = parent ^ 123456789
    for unit in struct.unpack(f'<{len(name)}H', name.encode('utf-16-le')):
        h = ((h >> 5) | (h << 27)) & 0xFFFFFFFF
        h ^= unit
    return h


def romfs_file_by_hash(image, name):
    """The other way readers find a file: through the file hash table (bucket = hash % buckets, chain through each
    entry's same-hash link) -> bytes or None"""
    h = struct.unpack_from('<10I', image)
    hash_at, hash_len, file_table, data_at = h[5], h[6], h[7], h[9]
    buckets = hash_len // 4
    at = struct.unpack_from('<I', image, hash_at + 4 * (romfs_hash(0, name) % buckets))[0]
    while at != 0xFFFFFFFF:
        parent, nxt, offset, length, same_hash, name_len = struct.unpack_from('<IIQQII', image, file_table + at)
        if parent == 0 and image[file_table + at + 0x20:file_table + at + 0x20 + name_len].decode('utf-16-le') == name:
            return image[data_at + offset:data_at + offset + length]
        at = same_hash
    return None


def made_up_glyph(k):
    """Glyph number k of a large made-up set: 16 wide, every glyph its own pattern (rows 0-1 spell k, the rest a
    diagonal that moves with k), so a glyph read from the wrong cell, line or sheet shows"""
    rows = [0x8000 | k & 0x7FFF, 0x8000 | (k >> 15) & 0x7FFF] + [1 << ((y + k) % 16) for y in range(14)]
    return 16, rows


class Font:
    """Reads a CFNT as libctru's font functions do (base: where the pointers count from)"""
    def __init__(self, data, base=0):
        self.d, self.base = data, base
        magic, bom, self.header_size, version, self.size, self.blocks = struct.unpack_from('<4sHHIII', data)
        assert magic == b'CFNT' and bom == 0xFEFF
        f = struct.unpack_from('<4sIBBHbBBBIIIBBBB', data, self.header_size)
        assert f[0] == b'FINF'
        self.line_feed, self.alter, self.tglp, self.cwdh, self.cmap = f[3], f[4], f[9] - base, f[10] - base, f[11] - base
        self.height, self.width, self.ascent = f[12], f[13], f[14]
        t = struct.unpack_from('<BBBBIHHHHHHI', data, self.tglp)
        (self.cell_w, self.cell_h, self.baseline, self.max_w, self.sheet_size, self.sheets, self.format,
         self.columns, self.rows, self.sheet_w, self.sheet_h, sheet_data) = t
        self.sheet_data = sheet_data - base

    def index(self, cp):
        at = self.cmap
        while at:
            lo, hi, method, _, nxt = struct.unpack_from('<HHHHI', self.d, at)
            if lo <= cp <= hi:
                assert method == 0
                return struct.unpack_from('<H', self.d, at + 12)[0] + cp - lo
            at = nxt - self.base if nxt else 0
        return self.alter

    def widths(self, index):
        at = self.cwdh
        while at:
            start, end, nxt = struct.unpack_from('<HHI', self.d, at)
            if start <= index <= end:
                return struct.unpack_from('<bBB', self.d, at + 8 + 3 * (index - start))
            at = nxt - self.base if nxt else 0
        return None

    def texcoords(self, index):
        """libctru's fontCalcGlyphPos: -> sheet, left, top, right, bottom (v = 1 is the top of the sheet)"""
        sheet, cell = divmod(index, self.columns * self.rows)
        line, row = divmod(cell, self.columns)
        left = (row * (self.cell_w + 1) + 1) / self.sheet_w
        top = 1 - (line * (self.cell_h + 1) + 1) / self.sheet_h
        return sheet, left, top, left + self.cell_w / self.sheet_w, top - self.cell_h / self.sheet_h

    def sample(self, sheet, u, v):
        """The graphics chip's nearest texel at (u, v): it counts v from the last row in memory to the first"""
        x, y = int(u * self.sheet_w), self.sheet_h - 1 - int(v * self.sheet_h)
        tile = (y // 8) * (self.sheet_w // 8) + x // 8
        lx, ly = x % 8, y % 8
        z = 0
        for b in range(3):
            z |= (lx >> b & 1) << (2 * b) | (ly >> b & 1) << (2 * b + 1)
        p = tile * 64 + z
        byte = self.d[self.sheet_data + sheet * self.sheet_size + p // 2]
        return byte >> 4 if p & 1 else byte & 15

    def glyph(self, cp):
        """-> 16 rows as text from the top, '#' for alpha 15: the picture of the glyph drawn at its own size"""
        sheet, left, top, right, bottom = self.texcoords(self.index(cp))
        du, dv = (right - left) / self.cell_w, (bottom - top) / self.cell_h
        return [''.join('#' if self.sample(sheet, left + (x + 0.5) * du, top + (y + 0.5) * dv) == 15 else '.'
                        for x in range(self.cell_w)) for y in range(self.cell_h)]


def rows_of(hexbits, width):
    step = 4 if width == 16 else 2
    return [''.join('#' if int(hexbits[k:k + step], 16) >> (width - 1 - x) & 1 else '.' for x in range(width)).ljust(16, '.')
            for k in range(0, len(hexbits), step)]


class SystemFont(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.hex = os.path.join(self.dir.name, 'glyphs.hex')
        with open(self.hex, 'w') as f:
            f.write(HEX)

    def tearDown(self):
        self.dir.cleanup()

    def test_read_hex(self):
        glyphs = system_font.read_hex(self.hex)
        self.assertEqual(sorted(glyphs), [0x3F, 0x41, 0x42, 0x3042, 0x4E00, 0xFFFD])
        self.assertEqual(glyphs[0x41][0], 8)
        self.assertEqual(glyphs[0x41][1][0], 0xFF00)
        self.assertEqual(glyphs[0x3042][0], 16)

    def test_font_reads_back(self):
        glyphs = system_font.read_hex(self.hex)
        codes = system_font.choose(glyphs)
        font = Font(system_font.build_font(glyphs, codes))
        self.assertEqual(font.size, system_font.font_size(codes))
        self.assertEqual((font.cell_w, font.cell_h, font.format, font.ascent, font.line_feed), (16, 16, 0xB, 14, 18))
        self.assertEqual(font.glyph(0x41), rows_of(FRAME, 8))
        self.assertEqual(font.glyph(0x3042), rows_of(CROSS, 16))
        self.assertEqual(font.glyph(0x4E00), rows_of(BAR, 16))
        self.assertEqual(font.widths(font.index(0x41)), (0, 8, 8))
        self.assertEqual(font.widths(font.index(0x3042)), (0, 16, 16))
        self.assertEqual(font.index(0x43), codes.index(0xFFFD))          # (missing: the replacement character)
        self.assertEqual(font.glyph(0x42), ['.' * 16] * 16)

    def test_sections_as_the_system_relocates_them(self):
        """APT's relocation walks blocks one after another from the header and moves every pointer by the same amount"""
        glyphs = system_font.read_hex(self.hex)
        data = system_font.build_font(glyphs, system_font.choose(glyphs))
        header_size, blocks = struct.unpack_from('<H', data, 6)[0], struct.unpack_from('<I', data, 16)[0]
        at, first = header_size, {}
        for _ in range(blocks):
            magic, size = struct.unpack_from('<4sI', data, at)
            first.setdefault(magic, at)
            at += size
        self.assertEqual(at, len(data))
        finf = struct.unpack_from('<4sIBBHbBBBIIIBBBB', data, header_size)
        self.assertEqual((finf[9] - 8, finf[10] - 8, finf[11] - 8), (first[b'TGLP'], first[b'CWDH'], first[b'CMAP']))
        sheet_data = struct.unpack_from('<I', data, first[b'TGLP'] + 0x1C)[0]
        self.assertEqual(sheet_data % 0x80, 0)                            # (the GPU reads textures at 128-byte steps)

    def test_lz11_and_romfs(self):
        payload = bytes(range(256)) * 3 + b'xyz'
        self.assertEqual(lz11_decode(system_font.lz11(payload)), payload)
        image = system_font.romfs({'cbf_std.bcfnt.lz': payload, 'other.bin': b'12345'})
        self.assertEqual(romfs_file(image, 'cbf_std.bcfnt.lz'), payload)
        self.assertEqual(romfs_file(image, 'other.bin'), b'12345')
        self.assertIsNone(romfs_file(image, 'cbf_zh-Hans-CN.bcfnt.lz'))
        self.assertEqual(struct.unpack_from('<I', image, 0x24)[0] % 0x10, 0)

    def test_glyphs_on_later_lines_and_sheets(self):
        """1,000 made-up glyphs: three sheets of 15 x 30 cells. Glyphs at the ends of a line, on line 2, at the end of
        sheet 1 and on sheets 2 and 3 read back from where libctru looks (nRows = cells in a line, nLines = lines)"""
        glyphs = {0x4E00 + k: made_up_glyph(k) for k in range(1000)}
        codes = sorted(glyphs)
        font = Font(system_font.build_font(glyphs, codes))
        self.assertEqual((font.columns, font.rows, font.sheets), (15, 30, 3))   # (literal: the header must say what the cells are)
        self.assertEqual((font.sheet_w, font.sheet_h, font.sheet_size), (256, 512, 0x10000))
        for k in (0, 14, 15, 16, 29, 30, 449, 450, 451, 899, 900, 999):
            width, rows = made_up_glyph(k)
            expected = [''.join('#' if row >> (15 - x) & 1 else '.' for x in range(16)) for row in rows]
            self.assertEqual(font.glyph(0x4E00 + k), expected, f'glyph {k}')
            self.assertEqual(font.widths(font.index(0x4E00 + k)), (0, 16, 16))
        self.assertEqual(font.index(0x4E00 + 999), 999)

    def test_romfs_hash_table(self):
        """Every file is found through the file hash table too, with more files than buckets' worth of one"""
        files = {f'file{k}.bin': bytes([k]) * (k + 1) for k in range(7)}
        files['cbf_std.bcfnt.lz'] = b'font'
        image = system_font.romfs(files)
        for name, data in files.items():
            self.assertEqual(romfs_file_by_hash(image, name), data, name)
            self.assertEqual(romfs_file(image, name), data, name)
        self.assertIsNone(romfs_file_by_hash(image, 'cbf_ko-Hang-KR.bcfnt.lz'))
        one = system_font.romfs({'cbf_std.bcfnt.lz': b'font'})       # (as the tool writes it: one file)
        self.assertEqual(romfs_file_by_hash(one, 'cbf_std.bcfnt.lz'), b'font')

    def test_choose_fits_the_shared_memory(self):
        """A full set (every code point of FIRST and of the ideographs): what is kept fits, FIRST and --first come first"""
        glyphs = {cp: (16, [0x8001] * 16) for lo, hi in system_font.FIRST for cp in range(lo, hi + 1)}
        glyphs.update({cp: (16, [0xFFFF] * 16) for cp in range(0x4E00, 0xA000)})
        first = {cp: glyphs[cp] for cp in range(0x9F00, 0x9F10)}
        codes = system_font.choose(glyphs, first)
        memory = 0x332000 - 0x80            # the shared font memory behind APT's 0x80-byte header (literal, not the tool's constant)
        self.assertEqual(system_font.FONT_MEMORY, memory)
        self.assertLessEqual(system_font.font_size(codes), memory)
        self.assertGreater(system_font.font_size(codes + [0x9FFF]), memory - 3 * 150)
        self.assertTrue(set(glyphs) - set(range(0x4E00, 0xA000)) <= set(codes))
        self.assertTrue(set(first) <= set(codes))
        self.assertNotIn(0x9FFF, codes)

    def test_main_writes_every_region(self):
        """Each region's archive has the font under the name programs ask for, with its own letters and the symbols; the
        glyphs of --first are the Japanese font's alone"""
        out, first = os.path.join(self.dir.name, 'out'), os.path.join(self.dir.name, 'first.hex')
        with open(self.hex, 'a') as f:
            f.write(f'AC00:{CROSS}\n3131:{BAR}\n3105:{BAR}\n')      # Hangul: a syllable, a letter; Bopomofo
        with open(first, 'w') as f:
            f.write(f'4E00:{CROSS}\n')
        with contextlib.redirect_stdout(io.StringIO()):         # (main's report lines stay out of the test output)
            self.assertEqual(system_font.main([out, '--unifont', self.hex, '--first', first]), 0)
        archives = (('0004009b00014002.romfs', 'cbf_std.bcfnt.lz', '', CROSS),
                    ('0004009b00014102.romfs', 'cbf_zh-Hans-CN.bcfnt.lz', '\u3105', BAR),
                    ('0004009b00014202.romfs', 'cbf_ko-Hang-KR.bcfnt.lz', '\uac00\u3131', BAR),
                    ('0004009b00014302.romfs', 'cbf_zh-Hant-TW.bcfnt.lz', '\u3105', BAR))
        self.assertEqual(sorted(os.listdir(out)), [a[0] for a in archives])
        for archive, name, own, one in archives:
            with self.subTest(name):
                with open(os.path.join(out, archive), 'rb') as f:
                    font = Font(lz11_decode(romfs_file(f.read(), name)))
                self.assertEqual(font.glyph(0x41), rows_of(FRAME, 8))
                self.assertEqual(font.glyph(0x4E00), rows_of(one, 16))
                self.assertEqual({c for c in '\u3105\uac00\u3131' if font.index(ord(c)) != font.alter}, set(own))
                for cp, (width, rows) in console_symbols.symbols().items():
                    self.assertEqual(font.glyph(cp), [''.join('#' if row >> (15 - x) & 1 else '.' for x in range(16)) for row in rows])
                    self.assertEqual(font.widths(font.index(cp)), (0, width, width))

    def test_regions_fit_with_their_own_letters(self):
        """With every glyph there is, each region's font fits and has all it is meant to have"""
        glyphs = dict.fromkeys(range(0x20, 0xFFFE), (16, [1] * 16))
        for _, name, more, codec in system_font.REGIONS:
            first = system_font.characters_of(codec) if codec else range(0x4E00, 0x4E00 + 9000)
            with self.subTest(name):
                codes = set(system_font.choose(glyphs, first, more))
                self.assertLessEqual(system_font.font_size(sorted(codes)), 0x332000 - 0x80)
                self.assertTrue(set(first) <= codes)
                for lo, hi in system_font.FIRST + tuple(more):
                    self.assertTrue(set(range(lo, hi + 1)) <= codes, hex(lo))

    def test_regions_have_their_character_sets(self):
        """The fonts against the character sets themselves, by names, numbers and code points written down here, not the
        tool's: every two-byte code of the set that means a character. KS X 1001: 8,224 characters as first published;
        GB 2312: 7,445; Big5 as code page 950 has it: 13,503 with the seven ideographs and the lines of its
        own"""
        glyphs = dict.fromkeys((cp for cp in range(0x20, 0xFFFE) if not 0xD800 <= cp < 0xE000), (16, [1] * 16))
        fonts = {name: set(system_font.choose(glyphs, system_font.characters_of(codec) if codec else (), more))
                 for _, name, more, codec in system_font.REGIONS}
        for name, codec, count in (('cbf_zh-Hans-CN.bcfnt.lz', 'gb2312', 7445), ('cbf_ko-Hang-KR.bcfnt.lz', 'euc_kr', 8224),
                                   ('cbf_zh-Hant-TW.bcfnt.lz', 'cp950', 13503), ('cbf_zh-Hant-TW.bcfnt.lz', 'big5', 13051)):
            meant = set()
            for high in range(0x81, 0xFF):
                for low in range(0x40, 0xFF):
                    try:
                        text = bytes((high, low)).decode(codec)
                    except UnicodeDecodeError:
                        continue
                    if len(text) == 1 and not 0xE000 <= ord(text) < 0xF900:
                        meant.add(ord(text))
            with self.subTest(name + ' ' + codec):
                self.assertGreaterEqual(len(meant), count)
                self.assertEqual([hex(cp) for cp in sorted(meant - fonts[name])], [])
        korea, taiwan = fonts['cbf_ko-Hang-KR.bcfnt.lz'], fonts['cbf_zh-Hant-TW.bcfnt.lz']
        self.assertTrue(set(range(0xAC00, 0xD7A4)) <= korea)                    # every Hangul syllable, to the last one
        self.assertTrue(set(range(0xF900, 0xFA0C)) <= korea)                    # the Hanja with a second reading
        self.assertTrue({0x7CA7, 0x88CF, 0x92B9, 0xFA0C, 0xFA0D, 0xFE50, 0xFE6B} <= taiwan)

    def test_console_symbols(self):
        """Every code point of the public list but the logo and the empty ones; pictures inside their width, none empty,
        and different things look different"""
        symbols = console_symbols.symbols()
        self.assertEqual(set(symbols), set(range(0xE000, 0xE07F)) - {0xE067, 0xE06C, 0xE06D, 0xE06E, 0xE06F})
        for cp, (width, rows) in symbols.items():
            self.assertEqual(len(rows), 16)
            self.assertTrue(any(rows) and not any(row & (0xFFFF >> width) or row >> 16 for row in rows), hex(cp))
        meant = [set(range(0xE036, 0xE03E)) | {0xE01F, 0xE02F}, {0xE000, 0xE042}, {0xE001, 0xE043}, {0xE004, 0xE052}, {0xE005, 0xE053},
                 {0xE006, 0xE041}, {0xE011, 0xE06B}, {0xE03F, 0xE071}, {0xE040, 0xE078}, {0xE044, 0xE073}, {0xE049, 0xE077}]    # the same thing
        looks = {}
        for cp, (_, rows) in symbols.items():
            looks.setdefault(tuple(rows), set()).add(cp)
        self.assertEqual(sorted(map(sorted, (s for s in looks.values() if len(s) > 1))), sorted(map(sorted, meant)))
        for cp, (across, down) in zip(range(0xE019, 0xE01D), ((14, None), (1, None), (None, 1), (None, 14))):   # right, left, up, down
            rows = symbols[cp][1]
            columns = [sum((row >> (15 - x) & 1) << (15 - y) for y, row in enumerate(rows)) for x in range(16)]
            tip, end = (columns[across], columns[15 - across]) if across else (rows[down], rows[15 - down])
            self.assertEqual((tip, end), (0x0180, 0x03C0), hex(cp))     # two pixels at the tip, four at the shaft's end
        for cp in range(0xE058, 0xE062):                                # a pointer: its tip at the upper left, and a tail
            rows = symbols[cp][1]
            self.assertEqual((rows[0], rows[1]), (0x8000, 0xC000), hex(cp))
            self.assertTrue(rows[13] >> 8 & 7 and not rows[13] >> 13, hex(cp))
        lit = lambda cp, x, y: symbols[cp][1][y] >> (15 - x) & 1        # the filled arms of the D-pad: up, down, left, right
        self.assertEqual([[lit(cp, 7, 2), lit(cp, 7, 13), lit(cp, 2, 7), lit(cp, 13, 7)] for cp in range(0xE079, 0xE07F)],
                         [[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 1, 0], [0, 0, 0, 1], [1, 1, 0, 0], [0, 0, 1, 1]])


if __name__ == '__main__':
    unittest.main()
