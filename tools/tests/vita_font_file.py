# SPDX-License-Identifier: GPL-3.0-or-later
"""A TrueType font of our own for test_vita_kernel.py and test_vita_family.py: a few letters made of boxes. 1800 units, so that at the Vita's
default size (18 pixels) a hundred of them are a pixel."""
import struct


def box(x0, y0, x1, y1, hole=False):
    points = [(x0, y0, 1), (x0, y1, 1), (x1, y1, 1), (x1, y0, 1)]
    return points[::-1] if hole else points


def shape(*contours):
    """contours of (x, y, on the line)"""
    points = [p for c in contours for p in c]
    out = struct.pack('>hhhhh', len(contours), min(p[0] for p in points), min(p[1] for p in points), max(p[0] for p in points), max(p[1] for p in points))
    n = 0
    for c in contours:
        n += len(c)
        out += struct.pack('>H', n - 1)
    out += struct.pack('>H', 0) + bytes(p[2] for p in points)
    for axis in 0, 1:
        last = 0
        for p in points:
            out += struct.pack('>h', p[axis] - last)
            last = p[axis]
    return out + bytes(len(out) % 2)


def together(*parts):
    """a letter made of others: (glyph, x, y)"""
    out = struct.pack('>hhhhh', -1, 0, 0, 0, 0)
    for n, (glyph, x, y) in enumerate(parts):
        out += struct.pack('>HHhh', 0x3 | (0x20 if n < len(parts) - 1 else 0), glyph, x, y)
    return out


def font():
    # letter -> its shape and how far the next one is
    letters = {
        ' ': (b'', 500),
        'A': (shape(box(100, 0, 600, 700), box(200, 200, 500, 500, hole=True)), 730),           # a box with a hole
        'B': (together((2, 0, 0), (4, 0, -300)), 700),                                          # A with _ below it (by their numbers, below)
        '_': (shape(box(0, -200, 400, 0)), 400),
        'o': (shape([(0, 0, 0), (0, 800, 0), (800, 800, 0), (800, 0, 0)]), 900),                 # only points that lie beside the line: round
        'x': (shape(box(150, 50, 350, 150)), 500),                                              # half pixels
    }
    order = sorted(letters)
    assert order.index('A') + 1 == 2 and order.index('_') + 1 == 4
    glyphs = [(shape(box(0, 0, 1000, 1000)), 1000)] + [letters[ch] for ch in order]
    glyf, loca = b'', [0]
    for data, _ in glyphs:
        glyf += data
        loca.append(len(glyf))
    segments = [(ord(ch), ord(ch), n + 1 - ord(ch)) for n, ch in enumerate(order)] + [(0xFFFF, 0xFFFF, 1)]
    count = len(segments)
    cmap = struct.pack('>HHHHHHH', 4, 16 + 8 * count, 0, 2 * count, 0, 0, 0) + b''.join(struct.pack('>H', s[1]) for s in segments) + b'\0\0' \
        + b''.join(struct.pack('>H', s[0]) for s in segments) + b''.join(struct.pack('>H', s[2] & 0xFFFF) for s in segments) + bytes(2 * count)
    tables = {
        b'cmap': struct.pack('>HHHHI', 0, 1, 3, 1, 12) + cmap,
        b'glyf': glyf,
        b'head': struct.pack('>IIIIHH', 0x10000, 0, 0, 0x5F0F3CF5, 0, 1800) + bytes(16) + struct.pack('>hhhhHHhhh', 0, -500, 1000, 1500, 0, 8, 2, 1, 0),
        b'hhea': struct.pack('>IhhhH', 0x10000, 1500, -500, 0, 1000) + bytes(22) + struct.pack('>H', len(glyphs)),
        b'hmtx': b''.join(struct.pack('>Hh', advance, 0) for _, advance in glyphs),
        b'kern': struct.pack('>HHHHHHHHH', 0, 1, 0, 20, 1, 1, 0, 0, 0) + struct.pack('>HHh', 2, 2, -150),
        b'loca': b''.join(struct.pack('>I', at) for at in loca),
        b'maxp': struct.pack('>IH', 0x10000, len(glyphs)) + bytes(26),
    }
    head = struct.pack('>IHHHH', 0x10000, len(tables), 0, 0, 0)
    at, body = 12 + 16 * len(tables), b''
    for tag, data in tables.items():
        head += tag + struct.pack('>III', 0, at + len(body), len(data))
        body += data + bytes(-len(data) % 4)
    return head + body


if __name__ == '__main__':
    import sys
    with open(sys.argv[1], 'wb') as f:
        f.write(font())
