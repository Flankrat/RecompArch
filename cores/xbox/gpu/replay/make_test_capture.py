#!/usr/bin/env python3
# SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
"""Makes a small capture (.nvcap) with no game data in it, to test nv2a_replay and the GPU renderer:
a checked texture on a tilted quad drawn by a vertex program, a blended triangle over it, a
stencil-masked quad, and a render target used as a texture. Two frames, the picture is what the
software rasteriser draws (nv2a_replay prints how a renderer differs from it; the capture itself
holds an empty picture, so compare the two renderers' --out files).

  make_test_capture.py <out.nvcap>
"""
import struct
import sys

out = bytearray()
u32 = lambda *v: out.extend(struct.pack('<%dI' % len(v), *v))
f2u = lambda f: struct.unpack('<I', struct.pack('<f', f))[0]
FB, ZB, TEX, VB, RT = 0x80100000, 0x80400000, 0x80800000, 0x80900000, 0x80A00000
P = 0x7FFFFFFF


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


u32(0x50414356, 1, 0x4000000, 0, 0, 0, 0, 0)
tex = b''.join(struct.pack('<I', 0xFF000000 | ((x * 4) << 16) | ((y * 4) << 8) | (255 if (x // 8 + y // 8) & 1 else 0)) for y in range(64) for x in range(64))
page(TEX, tex)
# position (x, y, z, w), colour, coordinate
V = lambda x, y, z, w, c, u, v: struct.pack('<4fI2f', x, y, z, w, c, u, v)
Z = 16777215.0
verts = [V(60, 60, .2 * Z, 1, 0xFFFFFFFF, 0, 0), V(580, 100, .8 * Z, 5, 0xFFFFFFFF, 1, 0), V(560, 400, .8 * Z, 5, 0xFF8080FF, 1, 1), V(40, 440, .2 * Z, 1, 0xFFFFFFFF, 0, 1),
         V(100, 40, .5 * Z, 1, 0x80FF0000, 0, 0), V(620, 240, .5 * Z, 1, 0x8000FF00, 0, 0), V(100, 460, .5 * Z, 1, 0x800000FF, 0, 0),
         V(200, 150, .1 * Z, 1, 0xFFFFFFFF, 0, 0), V(440, 150, .1 * Z, 1, 0xFFFFFFFF, 1, 0), V(440, 330, .1 * Z, 1, 0xFFFFFFFF, 1, 1), V(200, 330, .1 * Z, 1, 0xFFFFFFFF, 0, 1),
         V(0, 0, .1 * Z, 1, 0xFFFFFFFF, 0, 0), V(128, 0, .1 * Z, 1, 0xFF00FFFF, 2, 0), V(128, 128, .1 * Z, 1, 0xFFFFFFFF, 2, 2), V(0, 128, .1 * Z, 1, 0xFFFF00FF, 0, 2)]
page(VB, b''.join(verts))
prog = [mov(0, 0), mov(3, 3), mov(9, 9, 1)]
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
common += [(0x1720, VB & P), (0x1760, 2 | 4 << 4 | stride << 8), (0x172C, (VB & P) + 16), (0x176C, 0 | 4 << 4 | stride << 8), (0x1744, (VB & P) + 20), (0x1784, 2 | 2 << 4 | stride << 8)]
# one combiner stage: r0 = t0 * v0 (colour and alpha); final: r0
common += [(0xAC0, 8 << 24 | 4 << 16), (0x260, 0x18 << 24 | 0x14 << 16), (0x1E40, 0xC << 4), (0xAA0, 0xC << 4), (0x1E60, 1), (0x1E70, 1),
           (0x288, 0x0000000C), (0x28C, 0x00001C00)]
for frame in range(2):
    m = common + surface(RT, 128, 128, 512) + texture(TEX, 64, 64, 256)
    m += [(0x1D90, 0xFF202020), (0x1D8C, 0xFFFFFF00), (0x1D94, 0xF3)] + [(0x1B04, 0x12 << 8 | 1 << 16)] + quad(11)
    m += surface(FB, 640, 480, 2560) + [(0x1D90, 0xFF204060), (0x1D94, 0xF3)] + quad(0)
    m += [(0x304, 1), (0x344, 0x302), (0x348, 0x303), (0x1E70, 0), (0x17FC, 5), (0x1810, 2 << 24 | 4), (0x17FC, 0), (0x1E70, 1), (0x304, 0)]
    # mark a square in the stencil, then draw the render target where the mark is not
    m += [(0x32C, 1), (0x364, 0x207), (0x368, 1), (0x36C, 0xFF), (0x360, 0xFF), (0x370, 0x1E00), (0x374, 0x1E00), (0x378, 0x1E01), (0x358, 0), (0x30C, 0), (0x35C, 0),
          (0x200, 100 << 16 | 270), (0x204, 100 << 16 | 190)] + quad(7)
    m += [(0x200, 640 << 16), (0x204, 480 << 16), (0x358, 0x01010101), (0x364, 0x205), (0x378, 0x1E00)] + texture(RT, 128, 128, 512, 3) + quad(7) + [(0x32C, 0)]
    m += [(0x12C, 0), (0x130, 0)]
    words(m)
u32(ord('F'), FB, 2560, 640, 480, 4)
out.extend(bytes(2560 * 480))
u32(ord('E'))
open(sys.argv[1], 'wb').write(out)
