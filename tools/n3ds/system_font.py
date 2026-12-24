# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the Nintendo 3DS system archives that games ask the system for, from free material only, so that no file
of the console is needed (N3DS-DESIGN.md part 7, tier T0). For now: the shared font.

  python tools/n3ds/system_font.py OUT --unifont unifont-18.0.02.hex.gz [--first izmg16-plane00.hex]

GNU Unifont (https://unifoundry.com, glyphs dual-licensed under the SIL Open Font License 1.1 and the GNU GPL 2 or
later with the font embedding exception, COPYING. The made fonts mix them with our own symbols, GPL-3.0-or-later, so
they are under the GPL, by Unifont's GPL choice; izmg16-plane00.hex holds glyphs of the public-domain Izumi font,
font/plane00/README, which Unifont distributes under the same dual licence) gives the letters: a bitmap font, 16 pixels
high, 8 or 16 wide, as text (`CODE:HEX` per line). It must be given with --unifont: GNU Unifont 18.0.02,
unifont-18.0.02.hex.gz from unifoundry.com, sha256
d3ce17bd594725ae99c2b15b964852d3c697f041c24cb977ea263dbef8363b7c; the build does not fetch it yet, and nothing of it
is in this repository. --first: a second .hex file with glyphs of its own for the Japanese font, whose code points come
first after the alphabets and symbols (izmg16-plane00.hex of the same release's tarball: the JIS X 0213 kanji, in
Japanese forms). The console's symbols (buttons and the like, U+E000 on) are drawn by console_symbols.py.

OUT gets one file per archive, named by its title ID in hex (0004009b00014002.romfs, ...): a RomFS image (level 3,
as the console's archives hold it) that runtime/n3ds/system/system_archives.cpp gives to the system when a program
opens that archive. The shared font archive holds cbf_std.bcfnt.lz: a CFNT font, LZ11-compressed, which APT copies
into the shared font memory (0x332000 bytes with a 0x80-byte header) and relocates. That memory holds about 22,000
glyphs, not all of Unifont, so each region's archive has its own choice (REGIONS) and its own file name, by which
programs ask for another region's font (citro2d's C2D_FontLoadSystem): Japanese, American and European consoles the
kanji of --first; the Chinese one all characters of GB 2312, the Taiwanese one those of Big5 as code page 950 has it,
both with Bopomofo; the Korean one those of KS X 1001 and all 11,172 Hangul syllables. What room is left goes to further
ideographs in code point order.

The formats are the public ones (3dbrew's RomFS and CFNT pages, libctru's font.h): no console file was looked at.
  CFNT: header, FINF (font info), TGLP (glyph sheets: A4 pixels, 8x8 tiles in Z order, rows from the top down, cells
        of (width+1) x (height+1) pixels from x=1, y=1), CWDH (widths), CMAP (code point -> glyph: direct ranges).
        Pointers in it count from the file's start and point 8 bytes into their section, behind magic and size.
  LZ11: 0x11 | size << 8, then groups of a flag byte and 8 items; this tool writes literal bytes only (flag 0).
"""
import argparse
import gzip
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import console_symbols  # noqa: E402

FONT_MEMORY = 0x332000 - 0x80          # what the shared memory holds behind APT's header
CELL_W = CELL_H = 16                   # Unifont's glyphs fit in 16 x 16
SHEET_W, SHEET_H = 256, 512
COLUMNS, ROWS = SHEET_W // (CELL_W + 1), SHEET_H // (CELL_H + 1)
PER_SHEET = COLUMNS * ROWS
SHEET_BYTES = SHEET_W * SHEET_H // 2   # A4: 4 bits a pixel
A4 = 0xB                               # the GPU's texture format number
ASCENT = 14                            # Unifont: 14 pixels above the baseline, 2 below
CMAP_SIZE = 0x18                       # a direct CMAP: 0x14 bytes of header, the first glyph's index, 2 bytes of padding
# code points first in the font (alphabets, symbols, kana, full-width forms): what a game is most likely to need
# (left out: Braille and the rarer mathematics and arrows, U+2800-2AFF, 768 glyphs that ideographs need more)
FIRST = ((0x20, 0x7E), (0xA0, 0x52F), (0x1E00, 0x1EFF), (0x2000, 0x27FF), (0x2B00, 0x2BFF), (0x3000, 0x30FF),
         (0x31F0, 0x33FF), (0xE000, 0xE07F), (0xFE30, 0xFE4F), (0xFF00, 0xFFEF), (0xFFFD, 0xFFFD))
IDEOGRAPHS = (0x4E00, 0x9FFF)          # then these, as far as the shared memory goes
PRIVATE = (0xE000, 0xF8FF)             # code points without a meaning of their own; the console's symbols are among them
BOPOMOFO = ((0x3100, 0x312F), (0x31A0, 0x31BF))
HANGUL = ((0x3130, 0x318F), (0xAC00, 0xD7A3))   # letters on their own, syllables
# the archives: title ID, the font's file name in it, code points it has besides FIRST, and the character set that it
# has whole (the name of a Python codec; None: the code points of --first, with its glyphs)
REGIONS = ((0x0004009B00014002, 'cbf_std.bcfnt.lz', (), None),                       # Japan, America, Europe, Australia
           (0x0004009B00014102, 'cbf_zh-Hans-CN.bcfnt.lz', BOPOMOFO, 'gb2312'),      # China
           (0x0004009B00014202, 'cbf_ko-Hang-KR.bcfnt.lz', HANGUL, 'euc_kr'),        # Korea
           (0x0004009B00014302, 'cbf_zh-Hant-TW.bcfnt.lz', BOPOMOFO, 'cp950'))       # Taiwan


def read_hex(path):
    """A Unifont .hex file (or .hex.gz) -> {code point: (width, [16 rows, bit 15 = leftmost pixel])}. Planes above 0
    are left out: the font's code points are 16 bits"""
    opener = gzip.open if path.endswith('.gz') else open
    glyphs = {}
    with opener(path, 'rt', encoding='ascii') as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith('#'):
                continue
            code, bits = line.split(':')
            cp = int(code, 16)
            if cp > 0xFFFF or len(bits) not in (32, 64):
                continue
            wide = len(bits) == 64
            step = 4 if wide else 2
            rows = [int(bits[k:k + step], 16) << (0 if wide else 8) for k in range(0, len(bits), step)]
            glyphs[cp] = (16 if wide else 8, rows)
    return glyphs


def characters_of(codec):
    """All a character set has, sorted, without control characters and private code points. Not only U+4E00 to U+9FFF:
    KS X 1001 has 268 Hanja twice, for their second readings (U+F900 on), Big5 small punctuation (U+FE50 on)"""
    def has(cp):
        try:
            return bool(chr(cp).encode(codec))
        except UnicodeEncodeError:
            return False
    return [cp for cp in range(0x20, 0x10000) if not (0x7F <= cp < 0xA0 or PRIVATE[0] <= cp <= PRIVATE[1]) and has(cp)]


def choose(glyphs, first=None, more=()):
    """-> sorted code points that fit in the shared font memory. Order of priority: FIRST and the ranges in more, then
    the code points in first, then the remaining ideographs in code point order"""
    wanted = [cp for lo, hi in FIRST + tuple(more) for cp in range(lo, hi + 1) if cp in glyphs]
    seen = set(wanted)
    for cp in sorted(first or ()):
        if cp not in seen and cp in glyphs:
            wanted.append(cp)
            seen.add(cp)
    wanted += [cp for cp in range(IDEOGRAPHS[0], IDEOGRAPHS[1] + 1) if cp in glyphs and cp not in seen]
    lo, hi = 0, len(wanted)                 # the largest count whose font fits
    while lo < hi:
        mid = (lo + hi + 1) // 2
        if font_size(sorted(wanted[:mid])) <= FONT_MEMORY:
            lo = mid
        else:
            hi = mid - 1
    return sorted(wanted[:lo])


def _runs(codes):
    """Sorted code points -> [(first, last, index of first)] of consecutive ones (glyph index = place in codes)"""
    runs = []
    for k, cp in enumerate(codes):
        if runs and cp == runs[-1][1] + 1:
            runs[-1][1] = cp
        else:
            runs.append([cp, cp, k])
    return runs


def _align(n, to):
    return (n + to - 1) // to * to


def font_size(codes):
    """Bytes of the CFNT that build_font(codes) makes"""
    sheets = (len(codes) + PER_SHEET - 1) // PER_SHEET
    size = 0x80 + sheets * SHEET_BYTES                      # header, FINF, TGLP, padding to 0x80, sheets
    size += _align(0x10 + 3 * len(codes), 4)                # CWDH
    return size + CMAP_SIZE * len(_runs(codes))             # CMAPs


def _sheet_offset(x, y):
    """Byte and nibble of pixel (x, y) (y from the top of the picture) in an A4 sheet as the GPU reads it. The first row
    in memory is the top one: the GPU finds it at v = 1, and there libctru looks for the first line (fontCalcGlyphPos)"""
    tile = (y // 8) * (SHEET_W // 8) + x // 8
    lx, ly = x % 8, y % 8
    z = (lx & 1) | (ly & 1) << 1 | (lx & 2) << 1 | (ly & 2) << 2 | (lx & 4) << 2 | (ly & 4) << 3
    pixel = tile * 64 + z
    return pixel >> 1, pixel & 1


def build_font(glyphs, codes):
    """The CFNT file for these code points (sorted), glyph index = place in codes"""
    assert codes == sorted(codes) and len(codes) < 0xFFFF
    sheets = (len(codes) + PER_SHEET - 1) // PER_SHEET
    pixels = bytearray(sheets * SHEET_BYTES)
    widths = bytearray()
    for index, cp in enumerate(codes):
        width, rows = glyphs[cp]
        sheet, cell = divmod(index, PER_SHEET)
        x0 = 1 + (cell % COLUMNS) * (CELL_W + 1)
        y0 = 1 + (cell // COLUMNS) * (CELL_H + 1)
        for y, row in enumerate(rows):
            for x in range(width):
                if row >> (15 - x) & 1:
                    at, high = _sheet_offset(x0 + x, y0 + y)
                    pixels[sheet * SHEET_BYTES + at] |= 0xF0 if high else 0x0F
        widths += struct.pack('<bBB', 0, width, width)     # left, glyph width, advance
    alter = codes.index(0xFFFD) if 0xFFFD in codes else (codes.index(0x3F) if 0x3F in codes else 0)
    finf_at, tglp_at, sheets_at = 0x14, 0x34, 0x80
    cwdh_at = sheets_at + len(pixels)
    cwdh = struct.pack('<4sIHHI', b'CWDH', _align(0x10 + len(widths), 4), 0, len(codes) - 1, 0) + bytes(widths)
    cwdh += bytes(_align(len(cwdh), 4) - len(cwdh))
    cmap_at = cwdh_at + len(cwdh)
    runs = _runs(codes)
    cmaps = bytearray()
    for k, (lo, hi, index) in enumerate(runs):
        here = cmap_at + CMAP_SIZE * k
        nxt = here + CMAP_SIZE + 8 if k + 1 < len(runs) else 0
        cmaps += struct.pack('<4sIHHHHIHH', b'CMAP', CMAP_SIZE, lo, hi, 0, 0, nxt, index, 0)   # method 0: direct, then padding
    size = cmap_at + len(cmaps)
    head = struct.pack('<4sHHIII', b'CFNT', 0xFEFF, 0x14, 0x03000000, size, 3 + len(runs))
    finf = struct.pack('<4sIBBHbBBBIIIBBBB', b'FINF', 0x20, 1, CELL_H + 2, alter, 0, 8, 8, 1,
                       tglp_at + 8, cwdh_at + 8, cmap_at + 8, CELL_H, CELL_W, ASCENT, 0)
    tglp = struct.pack('<4sIBBBBIHHHHHHI', b'TGLP', sheets_at + len(pixels) - tglp_at, CELL_W, CELL_H, ASCENT, CELL_W,
                       SHEET_BYTES, sheets, A4, COLUMNS, ROWS, SHEET_W, SHEET_H, sheets_at)
    out = head + finf + tglp
    out += bytes(sheets_at - len(out)) + pixels + cwdh + cmaps
    assert len(out) == size == font_size(codes)
    return bytes(out)


def lz11(data):
    """LZ11 with literal bytes only: valid for every reader, 9/8 of the size"""
    out = bytearray(struct.pack('<I', 0x11 | len(data) << 8))
    assert len(data) < 1 << 24
    for k in range(0, len(data), 8):
        out.append(0)
        out += data[k:k + 8]
    return bytes(out)


def _name_hash(parent, name):
    """3dbrew's RomFS name hash"""
    h = parent ^ 123456789
    for ch in name:
        h = ((h >> 5) | (h << 27)) & 0xFFFFFFFF
        h ^= ord(ch)
    return h


def romfs(files):
    """{name: bytes} in the root folder -> a RomFS level-3 image (header, folder and file hash tables and entries, data)"""
    none = 0xFFFFFFFF
    names = list(files)
    entries, offsets, data, at = bytearray(), [], bytearray(), 0
    buckets = max(3, len(names) | 1)
    file_hash = [none] * buckets
    for k, name in enumerate(names):
        text = name.encode('utf-16-le')
        offsets.append(len(entries))
        data += bytes(_align(len(data), 0x10) - len(data))
        at = len(data)
        data += files[name]
        entry = struct.pack('<IIQQII', 0, 0, at, len(files[name]), none, len(text)) + text
        entries += entry + bytes(_align(len(entry), 4) - len(entry))
    for k, name in enumerate(names):          # links: next file, and the chains of the hash table
        nxt = offsets[k + 1] if k + 1 < len(names) else none
        bucket = _name_hash(0, name) % buckets
        struct.pack_into('<I', entries, offsets[k] + 4, nxt)
        struct.pack_into('<I', entries, offsets[k] + 0x18, file_hash[bucket])
        file_hash[bucket] = offsets[k]
    root = struct.pack('<IIIIII', 0, none, none, 0 if names else none, none, 0)
    dir_hash = [none] * 3
    dir_hash[_name_hash(0, '') % 3] = 0
    parts = [struct.pack('<3I', *dir_hash), root, struct.pack(f'<{buckets}I', *file_hash), bytes(entries)]
    header_size = 0x28
    offset = header_size
    fields = []
    for part in parts:
        fields += [offset, len(part)]
        offset += len(part)
    data_at = _align(offset, 0x10)
    head = struct.pack('<10I', header_size, *fields, data_at)
    image = head + b''.join(parts)
    return image + bytes(data_at - len(image)) + bytes(data)


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split('\n\n')[0], formatter_class=argparse.RawDescriptionHelpFormatter,
                                epilog=__doc__.split('\n\n', 1)[1])
    p.add_argument('out', help='folder for the archives (made if missing)')
    p.add_argument('--unifont', required=True, help="GNU Unifont's plane-0 .hex or .hex.gz")
    p.add_argument('--first', help="a .hex file whose glyphs replace --unifont's in the Japanese font and come before the other ideographs")
    a = p.parse_args(argv)
    unifont = read_hex(a.unifont)
    unifont.update(console_symbols.symbols())
    japanese = read_hex(a.first) if a.first else {}
    os.makedirs(a.out, exist_ok=True)
    for title, name, more, codec in REGIONS:
        glyphs = unifont if codec else {**unifont, **japanese}
        first = characters_of(codec) if codec else japanese
        codes = choose(glyphs, first, more)
        font = build_font(glyphs, codes)
        archive = romfs({name: lz11(font)})
        with open(os.path.join(a.out, f'{title:016x}.romfs'), 'wb') as f:
            f.write(archive)
        ideographs = sum(IDEOGRAPHS[0] <= cp <= IDEOGRAPHS[1] for cp in codes)
        lost = len({cp for cp in first if cp in glyphs} - set(codes))
        print(f'{name}: {len(codes)} glyphs ({ideographs} ideographs; {lost} of the preferred ones left out), '
              f'{len(font)} of {FONT_MEMORY} bytes, archive {len(archive)} bytes')
    return 0


if __name__ == '__main__':
    sys.exit(main())
