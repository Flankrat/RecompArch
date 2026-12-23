# SPDX-License-Identifier: GPL-3.0-or-later
"""The symbols of the Nintendo 3DS shared font: buttons, D-pad, sticks, arrows, weather, pointers and the like, at the
private code points U+E000 to U+E07E. Programs print them in their prompts ("press \\ue000").

Which code point means what is taken from public documentation (3dbrew, "System Font"). The pictures are our own: every
one is drawn by the code below from circles, boxes, lines and the small letters in LETTERS, on 16 x 16 pixels. No font of
the console and no icon set was looked at, copied or traced. Left out on purpose: U+E067 (a company's logo) and the code
points the list calls empty; they show the font's replacement character.

  python tools/n3ds/console_symbols.py     prints all of them as text, to look at
"""
import math

SIZE = 16
# 5 x 7 letters and signs, one string a row
LETTERS = {
    'A': '.###. #...# #...# ##### #...# #...# #...#', 'B': '####. #...# #...# ####. #...# #...# ####.',
    'C': '.###. #...# #.... #.... #.... #...# .###.', 'D': '####. #...# #...# #...# #...# #...# ####.',
    'H': '#...# #...# #...# ##### #...# #...# #...#', 'I': '.###. ..#.. ..#.. ..#.. ..#.. ..#.. .###.',
    'L': '#.... #.... #.... #.... #.... #.... #####', 'M': '#...# ##.## #.#.# #.#.# #...# #...# #...#',
    'P': '####. #...# #...# ####. #.... #.... #....', 'R': '####. #...# #...# ####. #.#.. #..#. #...#',
    'T': '##### ..#.. ..#.. ..#.. ..#.. ..#.. ..#..', 'X': '#...# #...# .#.#. ..#.. .#.#. #...# #...#',
    'Y': '#...# #...# .#.#. ..#.. ..#.. ..#.. ..#..', 'Z': '##### ....# ...#. ..#.. .#... #.... #####',
    'a': '..... ..... .###. ....# .#### #...# .####', 'b': '#.... #.... ####. #...# #...# #...# ####.',
    'x': '..... ..... #...# .#.#. ..#.. .#.#. #...#', 'y': '..... #...# #...# .#### ....# #...# .###.',
    '1': '..#.. .##.. ..#.. ..#.. ..#.. ..#.. .###.', '2': '.###. #...# ....# ..##. .#... #.... #####',
    '!': '..#.. ..#.. ..#.. ..#.. ..#.. ..... ..#..', '?': '.###. #...# ....# ..##. ..#.. ..... ..#..',
    '+': '..... ..#.. ..#.. ##### ..#.. ..#.. .....', '-': '..... ..... ..... ##### ..... ..... .....'}
# 3 x 5, for numbers beside a pointer, two letters on a button and the raised letters
SMALL = {'1': '.#. ##. .#. .#. ###', '2': '##. ..# .#. #.. ###', '3': '##. ..# .#. ..# ##.', '4': '#.# #.# ### ..# ..#',
         'L': '#.. #.. #.. #.. ###', 'R': '##. #.# ##. #.# #.#', 'Z': '### ..# .#. #.. ###',
         'e': '... .#. #.# ##. .##', 'r': '... #.# ##. #.. #..'}


class Picture:
    """A set of dark pixels; (0, 0) is the upper left one. Shapes are given in pixels' middles"""
    def __init__(self):
        self.on = set()

    def where(self, test, on=True):
        found = {(x, y) for x in range(SIZE) for y in range(SIZE) if test(x, y)}
        self.on = self.on | found if on else self.on - found
        return self

    def disc(self, x0, y0, r, on=True):
        return self.where(lambda x, y: math.hypot(x - x0, y - y0) <= r, on)

    def ring(self, x0=7.5, y0=7.5, r=7.95, thick=1.25):
        return self.disc(x0, y0, r).disc(x0, y0, r - thick, False)

    def box(self, x0, y0, x1, y1, on=True, corners=0):
        """Filled, corners included; corners=1 takes the four corner pixels off"""
        edge = lambda x, y: min(x - x0, x1 - x) + min(y - y0, y1 - y)
        return self.where(lambda x, y: x0 <= x <= x1 and y0 <= y <= y1 and edge(x, y) >= corners, on)

    def frame(self, x0, y0, x1, y1, corners=0):
        return self.box(x0, y0, x1, y1, corners=corners).box(x0 + 1, y0 + 1, x1 - 1, y1 - 1, False, max(corners - 1, 0))

    def line(self, x0, y0, x1, y1, thick=1.0):
        length = math.hypot(x1 - x0, y1 - y0) or 1.0

        def near(x, y):
            along = max(0.0, min(1.0, ((x - x0) * (x1 - x0) + (y - y0) * (y1 - y0)) / length ** 2))
            return math.hypot(x - x0 - along * (x1 - x0), y - y0 - along * (y1 - y0)) <= thick / 2 + 0.01
        return self.where(near)

    def text(self, letters, x0, y0, on=True, table=LETTERS):
        for letter in letters:
            rows = table[letter].split()
            for y, row in enumerate(rows):
                for x, dot in enumerate(row):
                    if dot == '#':
                        (self.on.add if on else self.on.discard)((x0 + x, y0 + y))
            x0 += len(rows[0]) + 1
        return self

    def turned(self, quarters):
        """Turned to the right by quarters of a full turn"""
        out = Picture()
        out.on = self.on
        for _ in range(quarters % 4):
            out.on = {(SIZE - 1 - y, x) for x, y in out.on}
        return out

    def rows(self):
        return [sum(0x8000 >> x for x in range(SIZE) if (x, y) in self.on) for y in range(SIZE)]


def _round_button(letter):
    p = Picture().ring()
    return p.text(letter, 5, 4) if letter not in 'xay' else p.text(letter, 5, 3)


def _shoulder(letters):
    p = Picture().frame(0, 2, 15, 13, corners=2)
    return p.text(letters, 5, 4) if len(letters) == 1 else p.text(letters, 4, 5, table=SMALL)


def _boxed(letter):
    return Picture().frame(1, 1, 14, 14).text(letter, 5, 4)


def _solid_box(letter, small=False):
    x, y = (3, 12) if small else (1, 14)
    return Picture().box(x, x, y, y).text(letter, 5, 4, False)


def _crossed_box():
    return Picture().frame(1, 1, 14, 14).line(1, 1, 14, 14).line(14, 1, 1, 14)


def _face(eyes, mouth):
    p = Picture().frame(0, 0, 15, 15, corners=1)
    p.on |= {(x, y) for x, y in eyes} | {(15 - x, y) for x, y in eyes} | {(x, y) for x, y in mouth} | {(15 - x, y) for x, y in mouth}
    return p


def _dpad(filled=()):
    """The cross as an outline; filled: arms (0 up, 1 right, 2 down, 3 left) that are dark"""
    p = Picture().box(5, 0, 10, 15).box(0, 5, 15, 10).box(6, 1, 9, 14, False).box(1, 6, 14, 9, False)
    for arm in filled:
        p.on |= Picture().box(5, 0, 10, 5).turned(arm).on
    return p


def _arrow(quarters=0):
    """To the right, turned"""
    return Picture().box(1, 6, 8, 9).where(lambda x, y: 8 <= x <= 14 and abs(y - 7.5) <= 14.5 - x).turned(quarters)


def _spinner(k):
    """Eight dots in a circle; number k (0 up, clockwise by eighths) is a big one"""
    p = Picture()
    for n in range(8):
        a = math.pi / 4 * n
        p.disc(7.5 + 6 * math.sin(a), 7.5 - 6 * math.cos(a), 2.2 if n == k else 0.8)
    return p


def _pointer(kind, number=''):
    """A pointer on the screen: 0 an outlined arrow, 1 a dark one (dragging), 2 arrows to four sides (moving the view)"""
    p = Picture()
    if kind < 2:            # the tip at the upper left, and a tail
        p.where(lambda x, y: x <= y <= max(12 - x, 8) and x <= 8).line(4, 8, 6, 13, 2.2)
        if kind == 0:
            inside = {(x, y) for x, y in p.on if {(x - 1, y), (x + 1, y), (x, y - 1), (x, y + 1)} <= p.on}
            p.on = p.on - inside
    else:
        p.line(5, 1, 5, 9).line(1, 5, 9, 5)
        for q in range(4):
            tip = {(5, 0), (4, 1), (5, 1), (6, 1)}
            for _ in range(q):
                tip = {(10 - y, x) for x, y in tip}
            p.on |= tip
    return p.box(11, 9, 15, 15, False).text(number, 12, 10, table=SMALL) if number else p


def _stick(letter=''):
    p = Picture().ring()
    return p.text(letter, 5, 4) if letter else p.disc(7.5, 7.5, 4.2)


def _power():
    p = Picture().ring(7.5, 8.5, 6.4, 1.3)
    return p.box(5, 0, 10, 6, False).box(7, 1, 8, 7)


def _home():
    p = Picture().where(lambda x, y: 1 <= y <= 7 and abs(x - 7.5) <= y - 0.5 and abs(x - 7.5) > y - 2.5)
    return p.frame(3, 7, 12, 14).box(4, 7, 11, 7, False).box(7, 10, 8, 14)


def _weather(kind):
    p = Picture()
    if kind == 'sun':
        for n in range(8):
            a = math.pi / 4 * n
            p.line(7.5 + 5.6 * math.cos(a), 7.5 + 5.6 * math.sin(a), 7.5 + 7.4 * math.cos(a), 7.5 + 7.4 * math.sin(a))
        return p.disc(7.5, 7.5, 3.6)
    if kind == 'cloud':
        return p.disc(4, 9, 3.3).disc(8, 6, 4.1).disc(12, 9, 3.1).box(4, 9, 12, 12)
    if kind == 'umbrella':
        p.where(lambda x, y: y <= 7 and math.hypot(x - 7.5, y - 7.5) <= 7.4).box(7, 8, 7, 13)
        for x in (2, 7, 12):
            p.disc(x + 0.5, 8, 1.2, False)
        return p.box(7, 0, 7, 13).line(4, 13, 4, 13).line(5, 14, 6, 14)
    p.disc(7.5, 11, 4.4).disc(7.5, 11, 3.2, False).disc(7.5, 4.5, 3.3).disc(7.5, 4.5, 2.2, False)      # snowman
    p.on |= {(6, 4), (9, 4), (7, 10), (7, 12)}
    return p


def _clock():
    p = Picture().disc(2.5, 2.5, 2.3).disc(12.5, 2.5, 2.3).disc(7.5, 8.5, 6.9, False).ring(7.5, 8.5, 6.2, 1.2)
    return p.line(7, 8, 7, 5).line(7, 8, 10, 8).line(3, 14, 2, 15).line(12, 14, 13, 15)


def _suit(kind):
    p = Picture()
    if kind == 'diamond':
        return p.where(lambda x, y: abs(x - 7.5) * 1.3 + abs(y - 7.5) <= 7.6)
    if kind == 'heart':
        return p.disc(4.3, 5, 3.6).disc(10.7, 5, 3.6).where(lambda x, y: 6 <= y <= 14 and abs(x - 7.5) <= 14.4 - y)
    if kind == 'spade':
        p.disc(4.3, 9, 3.4).disc(10.7, 9, 3.4).where(lambda x, y: 1 <= y <= 8 and abs(x - 7.5) <= y - 0.4)
    else:
        p.disc(7.5, 4, 3.3).disc(3.7, 9, 3.3).disc(11.3, 9, 3.3).box(6, 5, 9, 10)
    return p.where(lambda x, y: 10 <= y <= 14 and abs(x - 7.5) <= max(0.6, y - 12))


def _things(kind):
    p = Picture()
    if kind == 'letter':
        return p.frame(0, 3, 15, 13).line(0, 3, 7, 9).line(15, 3, 8, 9)
    if kind == 'phone':
        return p.frame(4, 2, 11, 15).box(10, 0, 11, 2).box(6, 4, 9, 7).where(lambda x, y: x in (6, 9) and y in (9, 11, 13))
    if kind == 'camera':
        return p.frame(0, 4, 15, 13, corners=1).box(5, 2, 10, 4).ring(7.5, 8.5, 3.4, 1.2).box(12, 6, 13, 6)
    if kind == 'video':
        return p.frame(0, 4, 10, 12, corners=1).where(lambda x, y: 11 <= x <= 15 and abs(y - 8) <= x - 11)
    if kind == 'coin':
        return p.ring().ring(7.5, 7.5, 5.2, 1.1).box(7, 5, 8, 10)
    if kind == 'steps':
        for x, y in ((4, 5), (11, 9)):
            p.where(lambda a, b, x=x, y=y: ((a - x) / 2.3) ** 2 + ((b - y) / 3.6) ** 2 <= 1).disc(x, y + 5, 1.6)
        return p
    if kind == 'return':
        return p.box(12, 3, 13, 10).box(5, 9, 13, 10).where(lambda x, y: 1 <= x <= 5 and abs(y - 9.5) <= x - 0.5)
    if kind == 'back':
        p.ring(8.5, 9, 5.6, 1.8).box(0, 9, 8, 15, False).box(4, 3, 8, 5)
        return p.where(lambda x, y: 0 <= x <= 5 and abs(y - 4) <= x - 0.5)
    return p.box(1, 9, 2, 13).box(13, 9, 14, 13).box(1, 12, 14, 13)                                     # space bar


def symbols():
    """-> {code point: (width, [16 rows, bit 15 = leftmost pixel])}, as system_font.read_hex gives glyphs"""
    s = {}

    def put(first, *pictures):
        for k, p in enumerate(pictures):
            s[first + k] = (SIZE, p.rows())
    put(0xE000, *map(_round_button, 'ABXY'), _shoulder('L'), _shoulder('R'), _dpad(), _clock())
    put(0xE008, _face([(5, 4), (5, 5)], [(3, 9), (4, 10), (5, 11), (6, 11), (7, 11)]),                  # smiling
        _face([(4, 3), (5, 4), (6, 5)], [(4, 12), (5, 11), (6, 10), (7, 10)]),                          # angry
        _face([(5, 4), (5, 5)], [(6, 9), (7, 8), (6, 10), (6, 11), (7, 12)]),                           # astonished
        _face([(3, 5), (4, 5), (5, 5)], [(5, 10), (6, 10), (7, 10)]))                                   # bored
    put(0xE00C, *map(_weather, ('sun', 'cloud', 'umbrella', 'snowman')), _solid_box('!'), _solid_box('?'))
    put(0xE012, _things('letter'), _things('phone'), Picture().frame(0, 0, 15, 15).box(6, 3, 9, 12).box(3, 6, 12, 9))
    put(0xE015, *map(_suit, ('spade', 'diamond', 'heart', 'club')))
    put(0xE019, _arrow(0), _arrow(2), _arrow(3), _arrow(1), Picture().ring().disc(7.5, 7.5, 2.3), _things('camera'), _crossed_box())
    put(0xE020, *(_spinner(k) for k in (7, 0, 1, 2, 3, 4, 5, 6)))
    put(0xE028, Picture().line(2, 2, 13, 13, 2.2).line(13, 2, 2, 13, 2.2), *map(_boxed, 'ABCD'), _solid_box('A'), _solid_box('M'), _crossed_box())
    put(0xE030, *(Picture().text(c, 5, 4) for c in 'PICTHA'), *(_crossed_box() for _ in range(8)), _solid_box('X', True), _solid_box('X'))
    put(0xE040, _power(), _dpad(), _round_button('A'), _round_button('B'), _home(), _round_button('+'), _round_button('-'),
        _round_button('1'), _round_button('2'), _stick(), _round_button('C'), _boxed('Z'), *map(_round_button, 'abxy'))
    put(0xE050, _stick('L'), _stick('R'), *map(_shoulder, ('L', 'R', 'ZL', 'ZR')), _things('return'), _things('space'))
    put(0xE058, *(_pointer(kind, number) for kind in range(3) for number in ('', '1', '2', '3', '4')))
    for k, raised in enumerate(('er', 're', 'e')):                                                      # 8 pixels wide
        s[0xE068 + k] = (8, Picture().text(raised, 0, 2, table=SMALL).rows())
    put(0xE06B, _solid_box('?'))
    put(0xE070, _boxed('X'), _solid_box('X'), _things('back'), _home(), _things('steps'), _things('coin'), _things('video'), _stick(), _power())
    put(0xE079, _dpad([0]), _dpad([2]), _dpad([3]), _dpad([1]), _dpad([0, 2]), _dpad([1, 3]))
    return s


def main():
    table = sorted(symbols().items())
    for k in range(0, len(table), 8):
        print('  '.join(f'U+{cp:04X}'.ljust(SIZE) for cp, _ in table[k:k + 8]))
        for y in range(SIZE):
            print('  '.join(''.join('#' if rows[y] >> (15 - x) & 1 else '.' for x in range(SIZE)) for _, (_, rows) in table[k:k + 8]))
        print()


if __name__ == '__main__':
    main()
