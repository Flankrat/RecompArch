#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the GameCube boot ROM's Western (ANSI) font the runtime gives games, from a TrueType
font: runtime/hw/rom_font_ansi.inc (included by runtime/hw/exi.cpp).

  python tools/rom_font.py <font.ttf> [--size 20] [--out runtime/hw/rom_font_ansi.inc]
  python tools/rom_font.py --help

A GameCube's boot ROM (IPL) holds two fonts, which games read with the SDK's OSInitFont /
OSLoadFont for text such as memory card messages: Western at ROM offset 0x1FCF00 (at most
0x3000 bytes) and Japanese (Shift JIS) at 0x1AFF00. Some games stop with OSPanic when they
can't read it ("ROM font is available in boot ROM ver 0.8 or later": 4x4 Evolution 2). The
runtime has no boot ROM, so it serves this font in its place; it is drawn from a free font
(the program's is made from DejaVu Sans Bold, Bitstream Vera and Arev licences: runtime/hw/
rom_font_LICENSE.txt), not taken from a console.

The format, as the SDK reads it (OSInitFont: "Yay" + the size, Yay0-decoded, then the
sheets expanded from 2 to 4 bits per pixel with the header's colour table):
  header (0x30 bytes, big-endian): fontType, firstChar, lastChar, invalChar, ascent,
    descent, width, leading, cellWidth, cellHeight (u16 each), sheetSize (u32: one
    expanded I4 sheet), sheetFormat (0: I4), sheetColumn, sheetRow, sheetWidth,
    sheetHeight, widthTable (u16: offset), sheetImage (u32: offset), sheetFullSize (u32: all
    expanded sheets), c0..c3 (u8: the 4-bit levels the 2-bit pixels become)
  width table: one byte per character (its advance)
  sheets: the glyphs in cells, left to right and top to bottom, in GX I4 tile order (8x8
    pixel tiles of 32 bytes), 2 bits per pixel, 4 pixels to a byte, high bits first
all Yay0-compressed. Characters 0x20-0xFF are Windows-1252, as the boot ROM's.
"""
import argparse
import struct
import sys

ROM_SIZE = 0x3000   # what OSInitFont reads


def yay0(data):
    """Yay0: greedy LZ (back-references up to 4096 bytes back, 3 to 273 bytes long)."""
    bits, links, chunks = [], bytearray(), bytearray()
    table, i, n = {}, 0, len(data)
    while i < n:
        best, dist = 0, 0
        for j in reversed(table.get(bytes(data[i:i + 3]), [])[-64:]) if i + 3 <= n else ():
            if i - j > 4096:
                break
            m, l = min(273, n - i), 0
            while l < m and data[j + l] == data[i + l]:
                l += 1
            if l > best:
                best, dist = l, i - j
                if l == m:
                    break
        if best >= 3:
            bits.append(0)
            if best >= 18:
                links += struct.pack('>H', dist - 1)
                chunks.append(best - 18)
            else:
                links += struct.pack('>H', ((best - 2) << 12) | (dist - 1))
            step = best
        else:
            bits.append(1)
            chunks.append(data[i])
            step = 1
        for k in range(i, min(i + step, n - 2)):
            table.setdefault(bytes(data[k:k + 3]), []).append(k)
        i += step
    bits += [0] * (-len(bits) % 32)
    masks = b''.join(struct.pack('>I', int(''.join(map(str, bits[w:w + 32])), 2)) for w in range(0, len(bits), 32))
    return b'Yay0' + struct.pack('>III', n, 16 + len(masks), 16 + len(masks) + len(links)) + masks + links + chunks


def unyay0(src):
    """Decodes Yay0 (to check the encoder)."""
    n, lo, co = struct.unpack('>III', src[4:16])
    out, mp, bits, cnt = bytearray(), 16, 0, 0
    while len(out) < n:
        if cnt == 0:
            bits, mp, cnt = struct.unpack('>I', src[mp:mp + 4])[0], mp + 4, 32
        if bits & 0x80000000:
            out.append(src[co])
            co += 1
        else:
            link = struct.unpack('>H', src[lo:lo + 2])[0]
            lo += 2
            c = link >> 12
            if c == 0:
                c, co = src[co] + 18, co + 1
            else:
                c += 2
            for _ in range(c):
                out.append(out[-((link & 0xFFF) + 1)])
        bits, cnt = (bits << 1) & 0xFFFFFFFF, cnt - 1
    return bytes(out)


def font_data(path, size, cell=24, sheet=256, first=0x20, last=0xFF):
    """The decompressed font (header, width table, 2-bit sheets)."""
    from PIL import Image, ImageDraw, ImageFont
    font = ImageFont.truetype(path, size, layout_engine=ImageFont.Layout.BASIC)
    ascent, descent = font.getmetrics()
    cols = rows = sheet // cell
    per = cols * rows
    count = last - first + 1
    sheets = [Image.new('L', (sheet, sheet), 0) for _ in range((count + per - 1) // per)]
    widths = bytearray()
    for g in range(count):
        ch = bytes([first + g]).decode('cp1252', 'replace')
        printable = ch.isprintable() and ch != '�'
        s, k = divmod(g, per)
        r, c = divmod(k, cols)
        if printable and ch != ' ':
            ImageDraw.Draw(sheets[s]).text((c * cell, r * cell + (cell - ascent - descent) // 2), ch, font=font, fill=255)
        widths.append(max(1, min(cell, round(font.getlength(ch)))) if printable else cell // 3)
    image = bytearray()
    for im in sheets:
        px = im.load()
        levels = [px[tx + x, ty + y] * 3 // 255 if px[tx + x, ty + y] < 255 else 3
                  for ty in range(0, sheet, 8) for tx in range(0, sheet, 8) for y in range(8) for x in range(8)]
        image += bytes(a << 6 | b << 4 | c << 2 | d for a, b, c, d in zip(*[iter(levels)] * 4))
    sheet_size = sheet * sheet // 2
    widths_at = 0x30
    image_at = (widths_at + len(widths) + 31) & ~31
    header = struct.pack('>10HI6HII4B', 0, first, last, first, ascent, descent, cell, 0, cell, cell, sheet_size,
                         0, cols, rows, sheet, sheet, widths_at, image_at, sheet_size * len(sheets), 0x00, 0x55, 0xAA, 0xFF)
    return header + widths + bytes(image_at - widths_at - len(widths)) + image


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('font', help='a TrueType font file (its licence must allow this)')
    ap.add_argument('--size', type=int, default=20, help='pixel size of the glyphs in their 24x24 cells')
    ap.add_argument('--out', default='runtime/hw/rom_font_ansi.inc')
    a = ap.parse_args()
    data = font_data(a.font, a.size)
    rom = yay0(data)
    assert unyay0(rom) == data
    if len(rom) > ROM_SIZE:
        sys.exit(f'the compressed font is {len(rom)} bytes; the boot ROM has room for {ROM_SIZE}: use a smaller --size')
    with open(a.out, 'w', newline='\n') as f:
        f.write('// The boot ROM\'s Western font, Yay0-compressed (tools/rom_font.py; drawn from DejaVu Sans Bold,\n'
                '// Bitstream Vera and Arev licences: rom_font_LICENSE.txt). Generated: do not edit.\n')
        for i in range(0, len(rom), 16):
            f.write(' '.join(f'0x{b:02X},' for b in rom[i:i + 16]) + '\n')
    print(f'wrote {a.out}: {len(data)} bytes, {len(rom)} compressed')


if __name__ == '__main__':
    main()
