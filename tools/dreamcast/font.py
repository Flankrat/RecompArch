#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the font a Dreamcast program gets from the console's font call, out of two free fonts:
runtime/dreamcast/dc_font_dejavu.inc and dc_font_noto.inc (read by runtime/dreamcast/dc_font.cpp).

  python tools/dreamcast/font.py [--dejavu FOLDER] [--noto NotoSansCJK-Regular.ttc] [--out FOLDER] [--picture font.png]
  python tools/dreamcast/font.py --check          are the two files whole? (needs no fonts)

A console has its font in its own memory, and programs draw their text with it. We have no such
memory and take nothing out of one: every letter here is drawn from
  DejaVu Sans Mono / DejaVu Sans      Western letters, most signs    (Bitstream Vera licence)
  Noto Sans CJK JP                    Japanese                       (SIL Open Font License 1.1)
(runtime/dreamcast/dc_font_LICENSE.txt), and the few signs with a shape of their own by the code
below. The two fonts stay in a file each, because each keeps its own licence.

Only the ORDER of the letters is the console's, or programs would find the wrong one. It is taken
from what KallistiOS documents for programmers (kernel/arch/dreamcast/include/dc/biosfont.h):
  288 narrow letters, 12 x 24 dots, 36 bytes each: overbar; ASCII 33 to 126; yen; ISO 8859-1 160 to
      255; JIS X 0201 160 to 255 (small Japanese letters)
  7056 wide letters, 24 x 24, 72 bytes: JIS X 0208 rows 1 to 7 and 16 to 84 (row 84 has six)
  22 signs, 24 x 24: (c), (R), TM, eight arrows, the buttons, a memory unit
  129 pictures, 32 x 32, 128 bytes, upside down and mirrored: what a memory unit can be marked with.
      Which picture is meant is documented as a word ("cow"); ours are other pictures: a sign from
      the free fonts, or the Japanese word for it.
One bit a dot, from the left, the highest bit first.

How the files are packed: letter by letter, a bit "is there anything", then every dot with a guess
from the dots around it (an adaptive binary range coder, as in LZMA), written as text, five
characters for four bytes.
"""
import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(os.path.dirname(os.path.dirname(HERE)), 'runtime', 'dreamcast')
SHAPES = [(12, 24)] * 288 + [(24, 24)] * 7078 + [(32, 32)] * 129
SIZE = sum(w * h // 8 for w, h in SHAPES)      # 536496
DIGITS = ''.join(chr(c) for c in range(35, 122) if c not in (63, 92))    # 85 characters, without " and \ and ? (trigraphs)
FILES = ('dc_font_dejavu.inc', 'dc_font_noto.inc')

# ---- which letter stands where ------------------------------------------------------------------
SIGNS = '© ® ™ ↑ ↓ ← → ↗ ↘ ↙ ↖ Ⓐ Ⓑ Ⓒ Ⓓ Ⓧ Ⓨ Ⓩ Ⓛ Ⓡ Ⓢ [unit]'.split()
PICTURES = ('✖ ◔ ◑ ◕ ● [unit] ♁ ♄ ☽ \U0001F606 ☺ \U0001F610 \U0001F620 牛 馬 兎 猫 雛 獅 猿 パ 熊 豚 犬 魚 蛸 い 鯨 蟹 蝶 虫 鮟 '
            'ペ 実 花 葉 桜 林 氷 棘 琴 弦 ♪ ♫ 船 車 兜 輪 箱 荷 時 ☎ ✎ 杯 食 ⌂ 鐘 冠 靴 菓 鍵 本 球 蹴 灯 玩 ⋈ 弓 ☃ ⚡ ☀ ☁ ☂ '
            '★ ★★ ★★★ ★★★★ ♥ ♦ ♠ ♣ ♞ ♛ ♚ ♟ 島 0 1 2 3 4 5 6 7 8 9 A B C D E F G H I J K L M N O P Q R S T U V W X Y Z '
            '[checks] [grid] [light] [slanted] [dots] [dark] [cross]').split()
OWN = {
    'unit': lambda x, y, n: (abs(2 * x - n + 1) <= n * 5 // 8 and 1 <= y < n - 1) and not
            (abs(2 * x - n + 1) <= n * 5 // 8 - 4 and 3 <= y < n // 2) and not (y == n * 3 // 4 and abs(2 * x - n + 1) in (5, 7)),
    'checks': lambda x, y, n: (x // 4 + y // 4) & 1, 'grid': lambda x, y, n: x % 4 == 0 or y % 4 == 0,
    'light': lambda x, y, n: x % 2 == 0 and y % 2 == 0, 'slanted': lambda x, y, n: (x + y) % 8 == 0 or (x - y) % 8 == 0,
    'dots': lambda x, y, n: (x % 8 - 3.5) ** 2 + (y % 8 - 3.5) ** 2 < 9, 'dark': lambda x, y, n: x % 2 or y % 2,
    'cross': lambda x, y, n: (x % 8 == y % 8 or x % 8 + y % 8 == 7) and (x // 8 + y // 8) & 1,
}


def jis(row, cell):
    try:
        return bytes([0xA0 + row, 0xA0 + cell]).decode('euc_jp')
    except UnicodeDecodeError:
        return ''


def letters():
    """What each of SHAPES shows: a character or more, '[name]' of OWN, or '' for nothing."""
    small = ['‾'] + [chr(c) for c in range(33, 127)] + ['¥'] + [chr(c) for c in range(160, 256)]
    small += [chr(0xFF61 + c - 161) if 161 <= c <= 223 else '' for c in range(160, 256)]
    wide = [jis(r, c) for r in (*range(1, 8), *range(16, 85)) for c in range(1, 95)][:7056]
    out = small + wide + SIGNS + PICTURES
    assert len(out) == len(SHAPES)
    return ['' if s in (' ', '\xa0', '\u3000') else s for s in out]


# ---- drawing --------------------------------------------------------------------------------------
def draw(dejavu, noto):
    """-> for each font the letters' dots: rows of 0 and 1, or None where the font has no part in it"""
    from PIL import Image, ImageDraw, ImageFont

    def face(path, size, index=0):
        return ImageFont.truetype(path, size, index=index, layout_engine=ImageFont.Layout.BASIC)
    japanese = {s: face(noto, s) for s in (22, 28)}
    if japanese[22].getname()[0] != 'Noto Sans CJK JP':
        sys.exit(f'{noto} begins with {japanese[22].getname()[0]}, not with Noto Sans CJK JP')
    mono, sans = face(dejavu + '/DejaVuSansMono.ttf', 20), {s: face(dejavu + '/DejaVuSans.ttf', s) for s in (13, 22, 28)}

    def has(font, text):                         # (a font without the letter draws its "missing" box)
        box = bytes(font.getmask('\U000FFFFD', '1'))
        return all(bytes(font.getmask(c, '1')) != box for c in text)

    def dots(font, text, w, h, at=None):
        im = Image.new('1', (w, h))
        d = ImageDraw.Draw(im)
        d.fontmode = '1'
        if at is None:                           # in the middle
            x0, y0, x1, y1 = d.textbbox((0, 0), text, font=font)
            d.text(((w - x1 - x0 + 1) // 2, (h - y1 - y0 + 1) // 2), text, font=font, fill=1)
        else:
            d.text(at, text, font=font, fill=1, anchor='ls')
        px = im.load()
        return [[int(px[x, y] != 0) for x in range(w)] for y in range(h)]

    first, second = [], []
    for k, (text, (w, h)) in enumerate(zip(letters(), SHAPES)):
        a = b = None
        if text[:1] == '[' and len(text) > 1:
            a = [[int(bool(OWN[text[1:-1]](x, y, w))) for x in range(w)] for y in range(h)]
        elif k < 192:
            a = dots(mono, text, w, h, (0, 19)) if text else None
        elif k < 288:
            b = dots(japanese[22], text, w, h, (0, 20)) if text else None
        elif k < 288 + 7056:
            if text:
                b = dots(japanese[22], text, w, h, (1, 20))
        else:
            size = 22 if w == 24 else 28
            if len(text) > 1:                    # stars: one, or two rows
                a = dots(sans[13], text if len(text) < 3 else text[:len(text) // 2] + '\n' + text[len(text) // 2:], w, h)
            elif has(sans[size], text):
                a = dots(sans[size], text, w, h)
            elif has(japanese[size], text):
                b = dots(japanese[size], text, w, h)
            else:
                sys.exit(f'neither font has U+{ord(text):04X}')
        first.append(a if a and any(map(any, a)) else None)
        second.append(b if b and any(map(any, b)) else None)
    return first, second


# ---- packing --------------------------------------------------------------------------------------
def guess_from(g, x, y, w):
    """Which of the 32768 guesses a dot uses: 4 dots before it, 6 above, 5 above those."""
    def dot(i, j):
        return g[j][i] if 0 <= i < w and j >= 0 else 0
    c = 0
    for i, j in ((-4, 0), (-3, 0), (-2, 0), (-1, 0), (-2, -1), (-1, -1), (0, -1), (1, -1), (2, -1), (3, -1),
                 (-2, -2), (-1, -2), (0, -2), (1, -2), (2, -2)):
        c = c << 1 | dot(x + i, y + j)
    return c


class Packer:
    def __init__(self):
        self.low, self.range, self.out, self.guess = 0, 0xFFFFFFFF, bytearray(), [1024] * (3 * 32768 + 1)

    def bit(self, k, b):
        p = self.guess[k]
        part = (self.range >> 11) * p
        if b:
            self.low, self.range, self.guess[k] = self.low + part, self.range - part, p - (p >> 4)
        else:
            self.range, self.guess[k] = part, p + ((2048 - p) >> 4)
        while self.range < 1 << 24:
            self.byte()
            self.range = self.range << 8 & 0xFFFFFFFF

    def byte(self):
        if self.low >> 32:                       # carry into what is already written
            i = len(self.out) - 1
            while self.out[i] == 0xFF:
                self.out[i] = 0
                i -= 1
            self.out[i] += 1
        self.low &= 0xFFFFFFFF
        self.out.append(self.low >> 24)
        self.low = self.low << 8 & 0xFFFFFFFF

    def end(self):
        for _ in range(4):
            self.byte()
        return bytes(self.out) + bytes(-len(self.out) % 4)


def pack(glyphs):
    p = Packer()
    for g, (w, h) in zip(glyphs, SHAPES):
        p.bit(3 * 32768, int(g is not None))
        if g is not None:
            for y in range(h):
                for x in range(w):
                    p.bit((w // 12 - 1) * 32768 + guess_from(g, x, y, w), g[y][x])
    return p.end()


def unpack(data):
    """The other way, as dc_font.cpp does it."""
    code, rng, at, guess = int.from_bytes(data[:4], 'big'), 0xFFFFFFFF, 4, [1024] * (3 * 32768 + 1)

    def bit(k):
        nonlocal code, rng, at
        p = guess[k]
        part = (rng >> 11) * p
        b = code >= part
        if b:
            code, rng, guess[k] = code - part, rng - part, p - (p >> 4)
        else:
            rng, guess[k] = part, p + ((2048 - p) >> 4)
        while rng < 1 << 24:
            code = (code << 8 | (data[at] if at < len(data) else 0)) & 0xFFFFFFFF
            rng = rng << 8 & 0xFFFFFFFF
            at += 1
        return int(b)
    out = []
    for w, h in SHAPES:
        g = None
        if bit(3 * 32768):
            g = [[0] * w for _ in range(h)]
            for y in range(h):
                for x in range(w):
                    g[y][x] = bit((w // 12 - 1) * 32768 + guess_from(g, x, y, w))
        out.append(g)
    if not len(data) - 4 <= at <= len(data) + 4:
        raise ValueError(f'{at} of {len(data)} bytes used')
    return out


def as_text(data):
    out = []
    for i in range(0, len(data), 4):
        v = int.from_bytes(data[i:i + 4], 'big')
        out.append(''.join(DIGITS[v // 85 ** k % 85] for k in range(4, -1, -1)))
    return ''.join(out)


def from_text(text):
    out = bytearray()
    for i in range(0, len(text), 5):
        v = 0
        for c in text[i:i + 5]:
            v = v * 85 + DIGITS.index(c)
        out += v.to_bytes(4, 'big')
    return bytes(out)


def read(path):
    with open(path, encoding='ascii') as f:
        return from_text(''.join(line.strip()[1:-1] for line in f if line.startswith('"')))


def font_bytes(*layers):
    """The font as programs see it."""
    out = bytearray()
    for k, (w, h) in enumerate(SHAPES):
        v = 0
        for g in (layer[k] for layer in layers):
            if g is not None:
                rows = g if k < 288 + 7078 else [r[::-1] for r in reversed(g)]
                v |= int(''.join(str(d) for r in rows for d in r), 2)
        out += v.to_bytes(w * h // 8, 'big')
    assert len(out) == SIZE
    return bytes(out)


ABOUT = ('DejaVu Sans Mono and DejaVu Sans (Bitstream Vera licence), and the signs font.py draws itself',
         'Noto Sans CJK JP (SIL Open Font License 1.1; this file stays under that licence)')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--dejavu', default='/usr/share/fonts/truetype/dejavu', help='folder with DejaVuSans.ttf and DejaVuSansMono.ttf')
    ap.add_argument('--noto', default='/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc')
    ap.add_argument('--out', default=OUT)
    ap.add_argument('--picture', help='also draw the whole font into this file')
    ap.add_argument('--check', action='store_true')
    a = ap.parse_args()
    if a.check:
        layers = [unpack(read(os.path.join(a.out, f))) for f in FILES]
        print(f'whole: {sum(any(x) for x in zip(*layers))} letters, {len(font_bytes(*layers))} bytes')
        return
    layers = draw(a.dejavu, a.noto)
    for name, glyphs, about in zip(FILES, layers, ABOUT):
        data = pack(glyphs)
        assert unpack(data) == glyphs
        text = as_text(data)
        assert from_text(text) == data
        with open(os.path.join(a.out, name), 'w', newline='\n', encoding='ascii') as f:
            f.write(f'// Drawn from {about}:\n// dc_font_LICENSE.txt. Generated by tools/dreamcast/font.py: do not edit.\n')
            for i in range(0, len(text), 150):
                f.write(f'"{text[i:i + 150]}"\n')
        print(f'{name}: {sum(g is not None for g in glyphs)} letters, {len(data)} bytes, {len(text)} as text')
    if a.picture:
        from PIL import Image
        im = Image.new('1', (24 * 94, 24 * 2 + 24 * 76 + 24 + 32 * 2))
        for k, (w, h) in enumerate(SHAPES):
            x, y = ((k % 188 * 12, k // 188 * 24) if k < 288 else ((k - 288) % 94 * 24, 48 + (k - 288) // 94 * 24) if k < 7344
                    else ((k - 7344) * 24, 48 + 76 * 24) if k < 7366 else ((k - 7366) % 70 * 32, 72 + 76 * 24 + (k - 7366) // 70 * 32))
            for g in (layer[k] for layer in layers):
                if g is not None:
                    im.paste(Image.frombytes('L', (w, h), bytes(255 * d for r in g for d in r)).convert('1'), (x, y))
        im.save(a.picture)


if __name__ == '__main__':
    main()
