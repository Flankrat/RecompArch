#!/usr/bin/env python3
# SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
"""Makes a small capture (.nvcap) with no game data in it, to test nv2a_replay and the GPU renderer:
a checked texture on a tilted quad drawn by a vertex program, a blended triangle over it, a
stencil-masked quad, a render target used as a texture, and a texture drawn small, with its mip levels in
other colours, and a square whose texel is found by two dot products, and a
2D copy of the picture, part of which is drawn beside it, a square with
a texture of another channel order, a square moved by two bones (fixed function, vertex blending), a
square whose vertices, surface, 2D copy and texture all lie in RAM's first mirror, one whose palette does, one drawn
into a surface by its name in the tiled aperture and read by the other name, and a
square drawn into a surface of 5:5:5 bits and from there into the picture. A visibility test counts a quad of 60x40 pixels half behind another (GET_REPORT at 80B00000:
the count is at 80B00008). With --lines also points, lines, a strip and a loop, which the software
rasteriser leaves out. With --odd each frame starts with batches no game should send (addresses outside the
console's memory, sizes and vertex numbers far too large); the rest covers them, so the picture stays the same.
--odd-copies: only the 2D copies among them. --code: a title's image lies at 0x10000, and each frame starts with
surfaces, clears and 2D copies that would overwrite it: through a mirror of RAM, over the end of RAM, and with
a size that is small only in 32 bits. --two-buffers: the first frame goes to another buffer, as in a game.
Two frames, the picture is what the
software rasteriser draws (nv2a_replay prints how a renderer differs from it; the capture itself
holds an empty picture, so compare the two renderers' --out files).

  make_test_capture.py <out.nvcap> [--lines] [--odd | --odd-copies | --code] [--two-buffers]
"""
import struct
import sys

out = bytearray()
u32 = lambda *v: out.extend(struct.pack('<%dI' % len(v), *v))
f2u = lambda f: struct.unpack('<I', struct.pack('<f', f))[0]
FB, ZB, TEX, VB, RT, REPORT, MIP, ONE, COPY, FIVE, SKIN = 0x80100000, 0x80400000, 0x80800000, 0x80900000, 0x80A00000, 0x80B00000, 0x04B10000, 0x80B20000, 0x80C00000, 0x80E00000, 0x80910000
P = 0x7FFFFFFF
# named by RAM's first mirror, as MmGetPhysicalAddress names memory from a game's heap: MIP above and these
VERTS2, RT2, COPY2, PALETTE = 0x04920000, 0x04E40000, 0x04E80000, 0x04EC0000
VERTS3, INDICES = 0x80930000, 0x80940000
RT3, TILED = 0x80E60000, 0x70000000                          # (0xF0E60000 is RT3 in the tiled aperture)
IMAGE, IMAGE_END, FB2 = 0x10000, 0x110000, 0x80240000
WIDE = 0x80F00000                                           # (--reshape: a surface whose width changes)
CODE = '--code' in sys.argv


def page(va, data):
    data = data.ljust(-(-len(data) // 4096) * 4096, b'\0')
    for i in range(0, len(data), 4096):
        u32(ord('M'), va + i)
        out.extend(data[i:i + 4096])


def words(pairs):
    u32(ord('W'), len(pairs))
    for m, p in pairs:
        u32(m, p & 0xFFFFFFFF)


def mov(o, v, last=0):
    return (0, 1 << 21 | v << 9 | 0x1B, 2 << 26, 15 << 12 | 1 << 11 | o << 3 | last)


# (with an image also less contiguous memory, so that addresses above it mean RAM and its mirrors)
u32(0x50414356, 1, *((0x1000000, IMAGE, IMAGE_END) if CODE else (0x4000000, 0, 0)), 0, 0, 0)
if CODE:
    page(IMAGE, bytes(range(1, 256)) * ((IMAGE_END - IMAGE) // 255) + bytes((IMAGE_END - IMAGE) % 255))
tex = b''.join(struct.pack('<I', 0xFF000000 | ((x * 4) << 16) | ((y * 4) << 8) | (255 if (x // 8 + y // 8) & 1 else 0)) for y in range(64) for x in range(64))
page(TEX, tex)
page(REPORT, bytes(4096))
page(ONE, struct.pack('<I', 0xFFFF8080) * 1024)          # (1, 0, 0) when 0..1 is read as -1..1
# 64x64 swizzled X8R8G8B8 (one colour a level, so the order of its texels doesn't matter), 7 levels
page(MIP, b''.join(struct.pack('<I', c) * (64 >> l) ** 2 for l, c in enumerate((0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFF00, 0xFFFF00FF, 0xFF00FFFF, 0xFFFFFFFF))))
# position (x, y, z, w), colour, coordinate
V = lambda x, y, z, w, c, u, v: struct.pack('<4fI2f', x, y, z, w, c, u, v)
Z = 16777215.0
verts = [V(60, 60, .2 * Z, 1, 0xFFFFFFFF, 0, 0), V(580, 100, .8 * Z, 5, 0xFFFFFFFF, 1, 0), V(560, 400, .8 * Z, 5, 0xFF8080FF, 1, 1), V(40, 440, .2 * Z, 1, 0xFFFFFFFF, 0, 1),
         V(100, 40, .5 * Z, 1, 0x80FF0000, 0, 0), V(620, 240, .5 * Z, 1, 0x8000FF00, 0, 0), V(100, 460, .5 * Z, 1, 0x800000FF, 0, 0),
         V(200, 150, .1 * Z, 1, 0xFFFFFFFF, 0, 0), V(440, 150, .1 * Z, 1, 0xFFFFFFFF, 1, 0), V(440, 330, .1 * Z, 1, 0xFFFFFFFF, 1, 1), V(200, 330, .1 * Z, 1, 0xFFFFFFFF, 0, 1),
         V(0, 0, .1 * Z, 1, 0xFFFFFFFF, 0, 0), V(128, 0, .1 * Z, 1, 0xFF00FFFF, 2, 0), V(128, 128, .1 * Z, 1, 0xFFFFFFFF, 2, 2), V(0, 128, .1 * Z, 1, 0xFFFF00FF, 0, 2)]
verts += [V(500, 20, .1 * Z, 1, 0xFFFFFFFF, 0, 0), V(516, 20, .1 * Z, 1, 0xFFFFFFFF, 1, 0), V(516, 36, .1 * Z, 1, 0xFFFFFFFF, 1, 1), V(500, 36, .1 * Z, 1, 0xFFFFFFFF, 0, 1),
          # the visibility test: a near quad over the left half, then the counted one behind it
          V(530, 420, .05 * Z, 1, 0xFF404040, 0, 0), V(560, 420, .05 * Z, 1, 0xFF404040, 0, 0), V(560, 460, .05 * Z, 1, 0xFF404040, 0, 0), V(530, 460, .05 * Z, 1, 0xFF404040, 0, 0),
          V(530, 420, .09 * Z, 1, 0xFF808080, 0, 0), V(590, 420, .09 * Z, 1, 0xFF808080, 0, 0), V(590, 460, .09 * Z, 1, 0xFF808080, 0, 0), V(530, 460, .09 * Z, 1, 0xFF808080, 0, 0),
          V(460, 20, .1 * Z, 1, 0xFFFFFFFF, 0, 0), V(480, 20, .1 * Z, 1, 0xFFFFFFFF, 1, 0), V(480, 40, .1 * Z, 1, 0xFFFFFFFF, 1, 1), V(460, 40, .1 * Z, 1, 0xFFFFFFFF, 0, 1),
          V(420, 20, .1 * Z, 1, 0xFFFFFFFF, 460, 20), V(440, 20, .1 * Z, 1, 0xFFFFFFFF, 480, 20), V(440, 40, .1 * Z, 1, 0xFFFFFFFF, 480, 40), V(420, 40, .1 * Z, 1, 0xFFFFFFFF, 460, 40),
          V(0, 0, .1 * Z, 1, 0xFF20C840, 0, 0), V(64, 0, .1 * Z, 1, 0xFF20C840, 0, 0), V(64, 64, .1 * Z, 1, 0xFF20C840, 0, 0), V(0, 64, .1 * Z, 1, 0xFF20C840, 0, 0),
          V(380, 20, .1 * Z, 1, 0xFFFFFFFF, 0, 0), V(400, 20, .1 * Z, 1, 0xFFFFFFFF, 20, 0), V(400, 40, .1 * Z, 1, 0xFFFFFFFF, 20, 20), V(380, 40, .1 * Z, 1, 0xFFFFFFFF, 0, 20),
          V(340, 20, .1 * Z, 1, 0xFFFFFFFF, 0, 0), V(360, 20, .1 * Z, 1, 0xFFFFFFFF, 1, 0), V(360, 40, .1 * Z, 1, 0xFFFFFFFF, 1, 1), V(340, 40, .1 * Z, 1, 0xFFFFFFFF, 0, 1)]
LINES = len(verts)
verts += [V(20.5 + 30 * k, 20.5, .01 * Z, 1, 0xFFFFFF00, 0, 0) for k in range(4)] + [V(20, 60 + 10 * k + .5, .01 * Z, 1, 0xFF00FF00, 0, 0) if s == 0 else V(120, 60 + 10 * k + .5, .01 * Z, 1, 0xFF00FF00, 0, 0) for k in range(3) for s in range(2)]
verts += [V(20, 100.5, .01 * Z, 1, 0xFF00FFFF, 0, 0), V(60, 130.5, .01 * Z, 1, 0xFF00FFFF, 0, 0), V(100, 100.5, .01 * Z, 1, 0xFF00FFFF, 0, 0), V(140, 130.5, .01 * Z, 1, 0xFF00FFFF, 0, 0)]
page(VB, b''.join(verts))
# position, weight of the first bone, colour
page(SKIN, b''.join(struct.pack('<4fI', x, y, .1 * Z, .5, 0xFFC800C8) for x, y in ((0, 0), (20, 0), (20, 20), (0, 20))))
page(VERTS2, b''.join(V(x, y, .1 * Z, 1, 0xFFE0A020, 0, 0) for x, y in ((0, 0), (64, 0), (64, 64), (0, 64)))
     + b''.join(V(300 + x, 42 + y, .1 * Z, 1, 0xFFFFFFFF, x, y) for x, y in ((0, 0), (12, 0), (12, 12), (0, 12))))
page(RT2, bytes(64 * 256))
page(COPY2, bytes(64 * 256))
page(PALETTE, struct.pack('<I', 0xFF8040C0) * 256)
page(INDICES, bytes(64))
page(VERTS3, b''.join(V(330 + 12 * x, 42 + 12 * y, .1 * Z, 1, 0xFFFFFFFF, x, y) for x, y in ((0, 0), (1, 0), (1, 1), (0, 1)))
     + b''.join(V(360 + x, 42 + y, .1 * Z, 1, 0xFFFFFFFF, x, y) for x, y in ((0, 0), (12, 0), (12, 12), (0, 12))))
page(RT3, bytes(64 * 256))
prog = [mov(0, 0), mov(3, 3), mov(9, 9), mov(10, 10), mov(11, 11, 1)]
u32(ord('V'))
for i in range(192):
    u32(0, 0, 0, 0)
for i in range(136):
    u32(*(prog[i] if i < len(prog) else (0, 0, 0, 1)))


def surface(va, w, h, pitch):
    return [(0x200, w << 16), (0x204, h << 16), (0x20C, pitch), (0x210, va & P), (0x214, ZB & P), (0x208, 0x128)]


def texture(va, w, h, pitch, wrap=1):
    return [(0x1B00, va & P), (0x1B04, 0x12 << 8 | 1 << 16), (0x1B08, wrap | wrap << 8), (0x1B10, pitch << 16), (0x1B1C, w << 16 | h), (0x1B14, 2 << 24 | 2 << 16)]


def quad(first, scale=None):
    return [(0x17FC, 8), (0x1810, 3 << 24 | first), (0x17FC, 0)]


common = [(0x1E94, 2), (0x1EA0, 0), (0x358, 0x01010101), (0x30C, 1), (0x354, 0x203), (0x35C, 1), (0x300, 0), (0x304, 0), (0x32C, 0), (0x308, 0)]
stride = 28
arrays = [(0x1720, VB & P), (0x1760, 2 | 4 << 4 | stride << 8), (0x172C, (VB & P) + 16), (0x176C, 0 | 4 << 4 | stride << 8), (0x1744, (VB & P) + 20), (0x1784, 2 | 2 << 4 | stride << 8)]
common += arrays
# one combiner stage: r0 = t0 * v0 (colour and alpha); final: r0
common += [(0xAC0, 8 << 24 | 4 << 16), (0x260, 0x18 << 24 | 0x14 << 16), (0x1E40, 0xC << 4), (0xAA0, 0xC << 4), (0x1E60, 1), (0x1E70, 1),
           (0x288, 0x0000000C), (0x28C, 0x00001C00)]
odd = []
if '--odd' in sys.argv or '--odd-copies' in sys.argv:
    END = 0x04000000                                  # the console has 64 MB
    index32 = lambda *v: [(0x17FC, 5)] + [(0x1808, i) for i in v] + [(0x17FC, 0)]
    for bad in ([(0x1B00, 0xC5000000)] + quad(0), index32(0, 1, 0x07000000), [(0x210, 0xC5323118), (0x1D94, 0xF3)],
                [(0x1B00, END - 0x1000)] + quad(0), [(0x1B00, 0xFFFFF000)] + quad(0), [(0x1B10, 0xFFFF << 16), (0x1B1C, 4095 << 16 | 4095)] + quad(0),
                [(0x1B04, 0x0B << 8 | 1 << 16 | 6 << 20 | 6 << 24), (0x1B20, END - 64)] + quad(0), [(0x1B04, 0x06 << 8 | 4 | 1 << 16 | 6 << 20 | 5 << 24)] + quad(0),
                [(0x1B04, 0x06 << 8 | 1 << 16 | 12 << 20 | 12 << 24)] + quad(0),
                [(0x1B00, END - 0x9C80), (0x1B04, 0x06 << 8 | 1 << 16 | 6 << 20 | 6 << 24), (0x1B1C, 100 << 16 | 100)] + quad(0), [(0x1720, END - 16)] + quad(0), [(0x172C, 0x7FFFFFF0)] + quad(0), quad(0xFFFFF0),
                index32(0, 1, 0xFFFFFFF0), index32(0xFFFFFFF0, 0xFFFFFFF1, 0xFFFFFFF2), index32(0, 1, 1900000), [(0x1760, 2 | 4 << 4 | 255 << 8)] + index32(0, 1, 250000),
                [(0x210, END - 0x1000)] + quad(0), [(0x210, 0xC532311B)] + quad(0), [(0x210, 0xC532311B), (0x1D94, 0xF3)], [(0x210, END - 0x1000), (0x1D94, 0xF3)], [(0x20C, 0xFFFF)] + quad(0), [(0x204, 4000 << 16 | 4000)] + quad(0), [(0x208, 0x0C0C0228)] + quad(0),
                *([(3 << 16 | 0x300, 0xA), (3 << 16 | 0x304, 2560 << 16 | 2560), (3 << 16 | 0x308, far), (3 << 16 | 0x30C, COPY & P), (2 << 16 | 0x300, 0), (2 << 16 | 0x304, 0), (2 << 16 | 0x308, 480 << 16 | 640)]
                  for far in (END - 0x1000, 0xC5000000)),
                [(3 << 16 | 0x308, FB & P), (2 << 16 | 0x300, 0xFFFF << 16), (2 << 16 | 0x308, 480 << 16 | 640)]):
        if '--odd' in sys.argv or bad[0][0] >> 16:
            odd += common + surface(FB, 640, 480, 2560) + texture(TEX, 64, 64, 256) + bad
if CODE:
    show = [(0x12C, 0), (0x130, 0)]                   # (the graphics card writes a picture to memory when it is finished)
    # just below RAM's end, below the end of the first and third mirror, in the first mirror, and from before the image into it
    for at in (0x03FF0000, 0x07FF0000, 0x0FFF0000, 0x04010000, 0x04000000 + IMAGE_END - 0x1000, 0x04002000):
        for what in ([(0x1D90, 0xFF0000FF), (0x1D94, 0xF3)], quad(0)):
            odd += common + surface(FB, 640, 480, 2560) + texture(TEX, 64, 64, 256) + [(0x210, at)] + what + show
        odd += [(3 << 16 | 0x300, 0xA), (3 << 16 | 0x304, 2560 << 16 | 2560), (3 << 16 | 0x308, FB & P), (3 << 16 | 0x30C, at), (2 << 16 | 0x300, 0), (2 << 16 | 0x304, 0), (2 << 16 | 0x308, 480 << 16 | 640)]
    # 0x10400 rows (two samples a pixel, or half of them above the clip) of 0xFC10 bytes: 0x4000 bytes in 32 bits
    for clip, form in ((0x8200 << 16, 0x2128), (0x8200 << 16 | 0x8200, 0x128)):
        for what in ([(0x1D90, 0xFF0000FF), (0x1D94, 0xF3)], quad(0)):
            odd += common + surface(0x01200000, 640, 480, 0xFC10) + texture(TEX, 64, 64, 256) + [(0x204, clip), (0x208, form)] + what
for frame in range(2):
    m = odd + common + surface(RT, 128, 128, 512) + texture(TEX, 64, 64, 256)
    m += [(0x1D90, 0xFF202020), (0x1D8C, 0xFFFFFF00), (0x1D94, 0xF3)] + [(0x1B04, 0x12 << 8 | 1 << 16)] + quad(11)
    # (--reshape: frame 0's clear is another colour, so a copy of the old image made before frame 1's draws shows)
    m += surface(FB, 640, 480, 2560) + [(0x1D90, 0xFF600000 if '--reshape' in sys.argv and frame == 0 else 0xFF204060), (0x1D94, 0xF3)] + quad(0)
    if '--reshape' in sys.argv and frame == 1:
        # the picture's surface grows (a taller clip) in the middle of the last frame: the graphics card makes it a new image,
        # which must keep the clear and the square drawn so far (Sonic Riders' menus lost them: black and white flicker)
        m += [(0x204, 500 << 16)]
        # and a surface that changes its width: a different shape, whose picture must NOT be kept (only one surface keeps
        # its picture in this frame: check_renderers.py reads the count from the renderer's statistics)
        m += surface(WIDE, 64, 64, 256) + [(0x1D90, 0xFF00FF00), (0x1D94, 0xF3)] + surface(WIDE, 128, 64, 512) + [(0x1D94, 0xF3)]
        m += surface(FB, 640, 480, 2560) + [(0x204, 500 << 16)]
    m += [(0x304, 1), (0x344, 0x302), (0x348, 0x303), (0x1E70, 0), (0x17FC, 5), (0x1810, 2 << 24 | 4), (0x17FC, 0), (0x1E70, 1), (0x304, 0)]
    # mark a square in the stencil, then draw the render target where the mark is not
    m += [(0x32C, 1), (0x364, 0x207), (0x368, 1), (0x36C, 0xFF), (0x360, 0xFF), (0x370, 0x1E00), (0x374, 0x1E00), (0x378, 0x1E01), (0x358, 0), (0x30C, 0), (0x35C, 0),
          (0x200, 100 << 16 | 270), (0x204, 100 << 16 | 190)] + quad(7)
    m += [(0x200, 640 << 16), (0x204, 480 << 16), (0x358, 0x01010101), (0x364, 0x205), (0x378, 0x1E00)] + texture(RT, 128, 128, 512, 3) + quad(7) + [(0x32C, 0)]
    # 64 texels on 16 pixels: level 2, which is blue (the rasteriser shows level 0, red)
    m += texture(MIP, 64, 64, 256) + [(0x1B04, 0x07 << 8 | 7 << 16 | 6 << 20 | 6 << 24), (0x1B14, 2 << 24 | 4 << 16), (0x1B0C, 0x4003FFC0)] + quad(15)
    # by RAM's first mirror: a square drawn into a surface there, copied to another place there, and drawn from the copy
    verts_at = lambda va: [(0x1720, va & P), (0x172C, (va & P) + 16), (0x1744, (va & P) + 20)]
    m += verts_at(VERTS2) + surface(RT2, 64, 64, 256) + [(0x1E70, 0), (0xAC0, 4 << 24 | 0x20 << 16), (0x260, 0x18 << 24 | 0x30 << 16)] + quad(0)
    m += [(3 << 16 | 0x300, 0xA), (3 << 16 | 0x304, 256 << 16 | 256), (3 << 16 | 0x308, RT2 & P), (3 << 16 | 0x30C, COPY2 & P), (2 << 16 | 0x300, 0), (2 << 16 | 0x304, 0), (2 << 16 | 0x308, 64 << 16 | 64)]
    m += surface(FB, 640, 480, 2560) + texture(COPY2, 64, 64, 256, 3) + [(0x1E70, 1), (0xAC0, 8 << 24 | 0x20 << 16)] + quad(4)
    m += verts_at(VERTS3) + texture(INDICES, 8, 8, 8, 3) + [(0x1B20, PALETTE), (0x1B04, 0x0B << 8 | 1 << 16 | 3 << 20 | 3 << 24)] + quad(0)
    # drawn into a surface named by the tiled aperture, read by the contiguous window's name
    m += verts_at(VERTS2) + surface(RT3, 64, 64, 256) + [(0x210, RT3 + TILED), (0x1E70, 0), (0xAC0, 4 << 24 | 0x20 << 16)] + quad(0)
    m += verts_at(VERTS3) + surface(FB, 640, 480, 2560) + texture(RT3, 64, 64, 256, 3) + [(0x1E70, 1), (0xAC0, 8 << 24 | 0x20 << 16)] + quad(4)
    m += verts_at(VB) + [(0xAC0, 8 << 24 | 4 << 16), (0x260, 0x18 << 24 | 0x14 << 16)]
    # stage 1 multiplies (10.5, 0, 0) with stage 0's colour, stage 2 (20.5, 0, 0): texel (10, 20) of the checked texture
    at = lambda s, tex: [(r + 64 * s, v) for r, v in texture(tex, 64, 64, 256, 3)]
    m += at(0, ONE) + at(2, TEX) + [(0x1E70, 1 | 17 << 5 | 9 << 10), (0x1E74, 0x11), (0x1E78, 0), (0xAC0, 0xA << 24 | 0x20 << 16), (0x260, 0x1A << 24 | 0x30 << 16)]
    m += [(0x1AA0 + 4 * k, v) for k, v in enumerate((f2u(10.5), 0, 0, f2u(1)))] + [(0x1AB0 + 4 * k, v) for k, v in enumerate((f2u(20.5), 0, 0, f2u(1)))] + quad(27)
    # the whole picture copied (subchannel 3: the two surfaces, 2: from, to, size), then that square drawn from the copy
    m += [(3 << 16 | 0x300, 0xA), (3 << 16 | 0x304, 2560 << 16 | 2560), (3 << 16 | 0x308, FB & P), (3 << 16 | 0x30C, COPY & P), (2 << 16 | 0x300, 0), (2 << 16 | 0x304, 0), (2 << 16 | 0x308, 480 << 16 | 640)]
    m += texture(COPY, 640, 480, 2560, 3) + [(0x1E70, 1), (0xAC0, 8 << 24 | 0x20 << 16), (0x260, 0x18 << 24 | 0x30 << 16)] + quad(31)
    # a square of (32, 200, 64), all of it whole fives of bits, into X1R5G5B5, then drawn from there
    m += [(0x200, 64 << 16), (0x204, 64 << 16), (0x20C, 128), (0x210, FIVE & P), (0x214, ZB & P), (0x208, 0x121), (0x30C, 0), (0x35C, 0), (0x1E70, 0), (0xAC0, 4 << 24 | 0x20 << 16)] + quad(35)
    m += surface(FB, 640, 480, 2560) + texture(FIVE, 64, 64, 128, 3) + [(0x1B04, 0x1C << 8 | 1 << 16), (0x1E70, 1), (0xAC0, 8 << 24 | 0x20 << 16)] + quad(39)
    # FFFF0000 read as A8B8G8R8 (swizzled) is blue
    m += texture(MIP, 64, 64, 256) + [(0x1B04, 0x3A << 8 | 1 << 16 | 6 << 20 | 6 << 24)] + quad(43)
    # two bones, half each: one moves the square 240 to the right, the other 360; so it lies at 300. The composite matrix
    # holds only the projection then (here: nothing), so without the blending the square stays in the corner
    matrix = lambda at, dx, dy: [(at + 4 * k, f2u(v)) for k, v in enumerate((1, 0, 0, dx, 0, 1, 0, dy, 0, 0, 1, 0, 0, 0, 0, 1))]
    m += matrix(0x480, 240, 20) + matrix(0x4C0, 360, 20) + matrix(0x680, 0, 0) + [(0x1E94, 0), (0x328, 1), (0x1E70, 0), (0xAC0, 0x20 << 24 | 4 << 16), (0x260, 0x30 << 24 | 0x14 << 16)]
    m += [(0x1720, SKIN & P), (0x1760, 2 | 3 << 4 | 20 << 8), (0x1724, (SKIN & P) + 12), (0x1764, 2 | 1 << 4 | 20 << 8), (0x172C, (SKIN & P) + 16), (0x176C, 0 | 4 << 4 | 20 << 8), (0x1784, 2)]
    m += quad(0) + [(0x1E94, 2), (0x328, 0), (0x1764, 2)] + arrays
    m += [(0x1E70, 0), (0xAC0, 0x20 << 24 | 4 << 16), (0x260, 0x30 << 24 | 0x14 << 16), (0x30C, 1), (0x35C, 1)] + quad(19)
    m += [(0x17C8, 1), (0x17CC, 1)] + quad(23) + [(0x17CC, 0), (0x17D0, 1 << 24 | REPORT & 0xFFFFFF)]
    if '--lines' in sys.argv:
        m += [(0x43C, 8 * 8), (0x17FC, 1), (0x1810, 3 << 24 | LINES), (0x17FC, 0), (0x17FC, 2), (0x1810, 5 << 24 | LINES + 4), (0x17FC, 0)]
        m += [(0x17FC, 4), (0x1810, 3 << 24 | LINES + 10), (0x17FC, 0)]
    m += [(0x35C, 0), (0x1E70, 1), (0x12C, 0), (0x130, 0)]
    if '--two-buffers' in sys.argv and frame == 0:
        m = [(r, FB2 & P if v == FB & P and r in (0x210, 0x1B00, 3 << 16 | 0x308) else v) for r, v in m]
    words(m)
u32(ord('F'), FB, 2560, 640, 480, 4)
out.extend(bytes(2560 * 480))
u32(ord('E'))
open(sys.argv[1], 'wb').write(out)
