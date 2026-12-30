# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of runtime/vita/gpu: triangles that our own program for the console (vita_triangles.c) draws with the PC's graphics card, compared pixel by pixel
with the picture this file works out with fractions. Skipped without clang, Vulkan's headers (RECOMP_VULKAN_HEADERS: their include folder; or a build
folder of this repository that has fetched them) or a card. Mesa's driver for the processor (lavapipe) is a card too.

What isn't compared: pixels whose center lies exactly on an edge or whose depth is a hair from the one that is there. Blended colors may be one step off."""
import glob
import os
import random
import struct
import subprocess
import sys
import unittest
from fractions import Fraction as F

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_vita_kernel as kernel  # noqa: E402

REPOSITORY = os.path.join(kernel.HERE, '..', '..')
GPU = os.path.join(kernel.RUNTIME, 'vita', 'gpu')
WIDTH = 64          # of the memory the pictures lie in
TRIANGLES, STRIP, FAN = 0, 0x0C000000, 0x10000000
NEVER, LESS, EQUAL, LESS_EQUAL, GREATER, NOT_EQUAL, GREATER_EQUAL, ALWAYS = (n << 22 for n in range(8))
F32, F16, S16N, S16, U8N, S8N, U16N, U8, S8, U16 = 9, 8, 7, 3, 4, 5, 6, 0, 1, 2
GRID, HAIR = 512, F(1, 10000)       # corners lie on this part of a pixel; closer depths than that aren't told apart
OVER = 0x5454110F       # color and alpha: times the new one's alpha, and what is there times the rest
SWIZZLED, LINEAR, STRIDED = 0, 3, 6             # kinds of texture (which sceGxmTextureInit*)
REPEAT, MIRROR, CLAMP, MIRROR_CLAMP = 0, 1, 2, 3
ABGR, ARGB, RGBA, BGRA, XBGR, XRGB, RGBX, BGRX = (0x0C000000 | n << 12 for n in range(8))     # SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_* and their X8 ones (gxm.h)


def find_headers():
    folders = [os.environ.get('RECOMP_VULKAN_HEADERS', ''), *sorted(glob.glob(os.path.join(REPOSITORY, 'build', '*', '_deps', 'vulkan_headers-src', 'include')))]
    return next((d for d in folders if d and os.path.isfile(os.path.join(d, 'vulkan', 'vulkan.h'))), None)


def bits(x):
    return struct.unpack('<I', struct.pack('<f', x))[0]


class Model:
    """Writes the list for vita_triangles.c, and works out what must come of it. Pixels nobody can be sure of are None"""

    def __init__(self, high):
        self.high, self.list = high, [high]
        self.memory, v = [], 1
        for _ in range(WIDTH * high):
            self.memory.append(v ^ v >> 15)
            v = (v * 1664525 + 1013904223) & 0xFFFFFFFF
        self.near = [0] * len(self.memory)              # how many steps off it may be: one for each time it was blended
        self.order, self.write, self.cull = LESS_EQUAL, True, 0
        self.textures, self.slack = {}, 0               # slack: how many steps a painted pixel may be off (filtered texels)

    def scene(self, y, width=64, height=48, form=0, first=None, poke=(), samples=0):
        """poke: (word, value) pairs the program writes into its surface's description after sceGxmColorSurfaceInit"""
        self.at, self.width, self.height, self.form = WIDTH * y, width, height, form
        self.depth = [F(1 if first is None else first)] * (width * height)
        self.view = [F(width, 2), F(width, 2), F(height, 2), F(-height, 2), F(1, 2), F(1, 2)]
        self.clip = (0, 0, width - 1, height - 1)
        self.points = {}
        self.list += [1, 4 * self.at, form, width, height, WIDTH, first is not None, bits(float(first or 0)), samples, len(poke), *(w for pair in poke for w in pair)]

    def end(self):
        self.list.append(3)
        places = (0, 8, 16, 24) if not self.form else (16, 8, 0, 24)
        for at, points in self.points.items():          # (of a scene with four samples a pixel: the average of each pixel that something was drawn into)
            self.memory[at] = sum(int(F(sum(color[k] for color, _ in points), 4) + F(1, 2)) << p for k, p in enumerate(places))
            self.near[at] = 1

    def box(self, left, top, right, bottom, z, color):
        """A rectangle in a scene with four samples a pixel (depth order LESS_EQUAL), each sample by itself, where Vulkan's standard has them"""
        self.draw([(left, top, z), (right, top, z), (left, bottom, z), (right, bottom, z)], color, shape=STRIP, there=False)
        places = (0, 8, 16, 24) if not self.form else (16, 8, 0, 24)
        for y in range(int(top), min(int(bottom) + 1, self.height)):
            for x in range(int(left), min(int(right) + 1, self.width)):
                at = self.at + WIDTH * y + x
                inside = [left < x + F(i, 8) < right and top < y + F(j, 8) < bottom for i, j in ((3, 1), (7, 3), (1, 5), (5, 7))]
                if any(inside):
                    points = self.points.setdefault(at, [([self.memory[at] >> p & 255 for p in places], F(1))] * 4)
                    self.points[at] = [(color, F(z)) if within and z <= old[1] else old for within, old in zip(inside, points)]

    def depth_order(self, order, write=True):
        self.order, self.write = order, write
        self.list += [4, order, 5, 0 if write else 0x100000]

    def culled(self, how):
        self.cull = how
        self.list += [6, how]

    def viewport(self, *v):
        self.view = [F(x) for x in v]
        self.list += [7, *(bits(float(x)) for x in v)]

    def clipped(self, *c):
        self.clip = c
        self.list += [8, 0x80000000, *c]

    def texture(self, n, texels, width, height, kind=LINEAR, form=ABGR, line=None, u=REPEAT, v=REPEAT, linear=False, mipmaps=1, at=0, minify=None):
        """Texture n: texels as 32-bit words, `line` texels from one line to the next. kind LINEAR, STRIDED or SWIZZLED; form: SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_*.
        linear: the magnifying filter (the one level 0 is sampled with); minify: the minifying one if it differs (unused by the card for now, but part of the sampler)"""
        line = line or width
        last = 4 * line if kind == STRIDED else mipmaps
        self.list += [9, n, kind, form, width, height, last, u, v, int(linear), int(linear if minify is None else minify), at, len(texels), *texels]
        self.textures[n] = (texels, width, height, line, form, u, v, linear)

    def texel(self, n, s, t):
        """What texture n gives at s, t (0 to 1 across it), as the card samples level 0: red, green, blue, alpha in 0..255, perhaps a fraction"""
        texels, width, height, line, form, u, v, linear = self.textures[n]
        order = ('ABGR', 'ARGB', 'RGBA', 'BGRA', '1BGR', '1RGB', 'RGB1', 'BGR1')[form >> 12 & 7]

        def place(i, size, mode):
            if mode == REPEAT:
                return i % size
            if mode == MIRROR:
                m = i % (2 * size)
                return m if m < size else 2 * size - 1 - m
            return min(max(i, 0), size - 1)

        def one(x, y):
            word = texels[line * place(y, height, v) + place(x, width, u)]
            return [word >> 8 * (3 - order.index(c)) & 255 if c in order else 255 for c in 'RGBA']
        x, y = F(s) * width, F(t) * height
        if not linear:
            return one(int(x // 1), int(y // 1))
        x, y = x - F(1, 2), y - F(1, 2)
        i, j = int(x // 1), int(y // 1)
        a, b = x - i, y - j
        corners = [(one(i, j), (1 - a) * (1 - b)), (one(i + 1, j), a * (1 - b)), (one(i, j + 1), (1 - a) * b), (one(i + 1, j + 1), a * b)]
        return [sum(c[k] * w for c, w in corners) for k in range(4)]

    def draw(self, corners, color, indices=None, shape=TRIANGLES, wide=False, instances=1, shader=0, form=F32, blend=None, offset=0, stride=None, first=0, there=True, at=None):
        """corners: x, y in pixels, depth, and w if it isn't 1. at: where texture 3 is sampled (shaders 5 and 6), which then gives the color"""
        indices = list(range(len(corners))) if indices is None else indices
        self.slack = 0
        if at is not None:
            color = self.texel(3, *at) if there else (0, 0, 0, 0)
            if any(F(c).denominator != 1 for c in color):          # (between texels: the card rounds its way, and weighs in steps of 1/256)
                self.slack = 2
            color = [int(F(c) + F(1, 2)) for c in color]
            uniforms = [bits(float(at[0])), bits(float(at[1])), 0, 0]
        else:
            uniforms = [bits(c / 255) for c in color]
        v, places = self.view, []
        for x, y, z, *w in corners:
            w = F(w[0]) if w else F(1)
            places.append([(F(x) - v[0]) / v[1] * w, (F(y) - v[2]) / v[3] * w, (F(z) - v[4]) / v[5] * w, w])
        pack, size, times = {F32: ('f', 4, 1), F16: ('e', 2, 1), S16N: ('h', 2, 32767), S8N: ('b', 1, 127), U8N: ('B', 1, 255), U16N: ('H', 2, 65535), S16: ('h', 2, 1), U16: ('H', 2, 1), S8: ('b', 1, 1), U8: ('B', 1, 1)}[form]
        stride = stride or 4 * size
        data = bytearray(b'\xEE' * (offset + stride * (len(places) + first) + 4 * size))
        for n, p in enumerate(places):
            struct.pack_into('<4' + pack, data, offset + stride * (n + first), *(float(c) if pack in 'fe' else self.whole(c * times) for c in p))
        data += bytes(-len(data) % 4)
        self.list += [2, shape, wide, instances, shader, form | 4 << 8, offset, stride, first, blend is not None, blend or 0, *uniforms]
        self.list += [len(data) // 4, *struct.unpack(f'<{len(data) // 4}I', data), len(indices), *indices]
        if not there:
            return
        if shader == 1:
            color = [color[1], color[1], color[2], color[3]]
        elif shader == 4:
            color = [color[0], color[3], color[2], color[3]]
        if shape == TRIANGLES:
            threes = [indices[k:k + 3] for k in range(0, len(indices) // 3 * 3, 3)]
        elif shape == STRIP:
            threes = [(indices[k - 2 + k % 2], indices[k - 1 - k % 2], indices[k]) for k in range(2, len(indices))]
        else:
            threes = [(indices[0], indices[k - 1], indices[k]) for k in range(2, len(indices))]
        for _ in range(instances):
            for three in threes:
                self.triangle([corners[k] for k in three], color, blend)

    @staticmethod
    def whole(x):
        if x.denominator != 1:
            raise ValueError('this type can not say it exactly')
        return int(x)

    def triangle(self, corners, color, blend):
        (ax, ay, az), (bx, by, bz), (cx, cy, cz) = ([self.whole(F(v) * GRID) for v in c[:2]] + [F(c[2])] for c in corners)
        area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax)            # above 0: clockwise as one sees it, y runs down
        if not area or (self.cull == 1 and area > 0) or (self.cull == 2 and area < 0):
            return
        flat, order = az == bz == cz, self.order >> 22
        for y in range(max(self.clip[1], min(ay, by, cy) // GRID), min(self.clip[3], self.height - 1, max(ay, by, cy) // GRID) + 1):
            for x in range(max(self.clip[0], min(ax, bx, cx) // GRID), min(self.clip[2], self.width - 1, max(ax, bx, cx) // GRID) + 1):
                px, py = GRID * x + GRID // 2, GRID * y + GRID // 2
                a, b = (bx - px) * (cy - py) - (by - py) * (cx - px), (cx - px) * (ay - py) - (cy - py) * (ax - px)
                if area < 0:
                    a, b = -a, -b
                c = abs(area) - a - b
                if min(a, b, c) < 0:
                    continue
                z, n, at = az if flat else (a * az + b * bz + c * cz) / abs(area), self.width * y + x, self.at + WIDTH * y + x
                old = self.depth[n]
                edge = min(a, b, c) == 0 or (not flat and min(abs(z), abs(z - 1)) < HAIR)
                unsure = order not in (0, 7) and (old is None or (abs(z - old) < HAIR and not (flat and z == old)))
                passes = 0 <= z <= 1 and (order == 7 or (order and old is not None and order >> (0 if z < old else 1 if z == old else 2) & 1))
                if edge or unsure:
                    self.memory[at] = None
                    self.depth[n] = None if self.write else old
                elif passes:
                    self.paint(at, color, blend)
                    self.depth[n] = z if self.write else old

    def paint(self, at, color, blend):
        old = self.memory[at]
        if old is None:
            return
        places = (0, 8, 16, 24) if not self.form else (16, 8, 0, 24)
        there = [old >> p & 255 for p in places]
        new, mask = list(color), 15
        if blend is not None:
            mask = blend & 15
            s, d = [F(c, 255) for c in color], [F(c, 255) for c in there]
            for k in range(4):
                how, source, dest = (blend >> 12 & 15, blend >> 24 & 15, blend >> 28) if k == 3 else (blend >> 8 & 15, blend >> 16 & 15, blend >> 20 & 15)
                if not how:
                    continue
                i = [0, 1, s[k], 1 - s[k], s[3], 1 - s[3], d[k], 1 - d[k], d[3], 1 - d[3], 1 if k == 3 else min(s[3], 1 - d[3])]
                x, y = s[k] * i[source], d[k] * i[dest]
                value = (None, x + y, x - y, y - x, min(s[k], d[k]), max(s[k], d[k]))[how]
                new[k] = int(min(max(value, 0), 1) * 255 + F(1, 2))
            self.near[at] += 1
        self.near[at] += self.slack
        for k, p in enumerate(places):
            if mask >> ((k + 1) % 4) & 1:           # (alpha, red, green, blue)
                old = old & ~(255 << p) | new[k] << p
        self.memory[at] = old


class PictureTest(kernel.Programs):
    more_sources = [os.path.join(GPU, n) for n in ('vita_card.cpp', 'vita_known.cpp', 'vita_shader.cpp')]

    @classmethod
    def setUpClass(cls):
        headers = find_headers()
        if not headers:
            raise unittest.SkipTest("no Vulkan headers")
        cls.more_flags = ['-DVITA_CARD', '-isystem', headers]
        cls.more_libraries = [] if os.name == 'nt' else ['-ldl']
        super().setUpClass()

    def check(self, model, says=()):
        if not hasattr(type(self), 'folder'):
            type(self).folder = self.build('vita_triangles', '-mthumb -O2')
        d = self.folder
        os.makedirs(os.path.join(d, 'game'), exist_ok=True)
        with open(os.path.join(d, 'game', 'g.txt'), 'w', encoding='utf-8') as f:
            f.write(' '.join(f'{int(w):x}' for w in [*model.list, 0]) + '\n')
        out = os.path.join(d, 'picture.bin')
        r = subprocess.run([os.path.join(d, 'threads.exe'), '--card', 'yes', '--picture', out, os.path.join(d, 'memory'), os.path.join(d, 'game')], capture_output=True, text=True, timeout=120)
        if r.returncode == 4:
            self.skipTest(r.stderr)
        self.assertEqual(r.stdout.splitlines()[:-1], [*(f'[card: {s}]' for s in says), 'shown 0', ''], r.stderr)
        with open(out, 'rb') as f:
            words = struct.unpack(f'<{WIDTH * model.high}I', f.read())
        wrong = []
        for n, (is_, want) in enumerate(zip(words, model.memory)):
            if want is None:
                continue
            off = max(abs((is_ >> p & 255) - (want >> p & 255)) for p in (0, 8, 16, 24))
            if off > model.near[n]:
                wrong.append((n % WIDTH, n // WIDTH, f'{is_:08x}', f'{want:08x}'))
        self.assertEqual(wrong[:8], [], f'{len(wrong)} pixels, {r.stderr}')
        self.assertLess(sum(w is None for w in model.memory), len(words) / 10, 'too little is compared')

    def test_known_shaders(self):
        """The files of vita2d and SDL we know (their lengths and sums written down here once more, from the two libraries' public repositories: vita_known.cpp
        says where), and a picture with our own version of each"""
        exe = os.path.join(self.dir, 'known.exe')
        source = os.path.join(kernel.HERE, '..', 'vita_test', 'vita_known.cpp')
        kernel.run([*self.cxx, *kernel.FLAGS, *self.more_flags, source, *(o for o in self.shared if not o.endswith('vita_run.cpp.o')), '-o', exe, *self.more_libraries], 'vita_known')
        r = subprocess.run([exe], capture_output=True, text=True, timeout=120)
        self.assertEqual(r.stdout.splitlines()[:15], [
            '266 0b6da9c61c3b3dbf', '266 bcbc77a5879d425b', '208 18a5ec36f3cadd30', '244 936901d352922544', '341 7ae2855d23e551a5', '216 d81b81f160ce1dca',
            '344 6094b45c555e588f', '228 6bbb983fffcc99fe', '295 be9c5c3a18358864', '250 0a1276757eb50054', '232 a98ac36fad28bddf', '365 7d01255bb74d77b8',
            '212 a2c2455f555d1e15', '399 c517dce9dc10ee91', '288 d86c531a91f8b8d2'], r.stderr)
        if r.returncode == 4:
            self.skipTest(r.stderr)
        self.assertEqual((r.stdout.splitlines()[15:], r.returncode), (['all right'], 0), r.stderr)

    def test_first_triangle(self):
        """One triangle in one color, over a picture that stays where nothing is drawn"""
        m = Model(48)
        m.scene(0)
        m.draw([(32, 4, 0.5), (60.25, 42, 0.5), (3.5, 40.0625, 0.5)], (200, 100, 50, 255))
        m.end()
        self.check(m)

    def test_shapes(self):
        """Strips, fans, every type of vertex, a place in the middle of others, w, wide indices, a picture inside another, the other order of colors"""
        m = Model(48 * 5)
        m.scene(0)
        m.draw([(2, 2, 0), (3.25, 20, 0), (20, 1.5, 0), (24, 22, 0), (50.0625, 3, 0), (61, 25, 0)], (255, 0, 1, 254), shape=STRIP)
        m.draw([(30, 36, 0), (4.5, 30, 0), (20.5, 26.25, 0), (44.5, 28, 0), (58, 45, 0)], (1, 2, 3, 4), [0, 1, 2, 3, 4], FAN, wide=True)
        m.end()
        m.scene(48, 40, 30, 0x00100000)
        m.draw([(9, 9, 0), (1.5, 1, 0), (30, 2, 0), (20.5, 28, 0)], (10, 200, 30, 40), [1, 2, 3, 3], shader=1, offset=8, stride=28, first=3)
        m.draw([(30, 5, 0.25, 2), (38, 25, 0.5, 4), (25, 28.5, 0.125, 0.5)], (77, 88, 99, 111), instances=2)
        m.end()
        m.scene(96)
        for n, (form, scale) in enumerate(((S16, 1), (U16, 1), (S8, 1), (U8, 1), (F16, 1), (S16N, F(32767, 512)), (U16N, F(65535, 1024)), (S8N, 127), (U8N, 255), (F32, 3))):
            x, y = 12 * (n % 5), 20 * (n // 5)
            m.viewport(0, scale, 0, scale, 0, 1)
            m.draw([(x + 1, y + 1, 0), (x + 11, y + 4, 0), (x + 3, y + 18, 0)], (20 * n, 255 - 20 * n, n, 128), form=form)
        m.end()
        m.scene(144)
        m.viewport(40, -20, 24, 12, 0.25, 0.75)             # turned round, moved, deeper
        m.draw([(20, 14, 0.25), (60, 12, 0.5), (41, 36, 1)], (5, 6, 7, 8))
        m.clipped(8, 3, 33, 40)
        m.draw([(1, 1, 0.125), (63, 24, 0.125), (1, 47, 0.125)], (99, 98, 97, 96))     # (not at depth 0: the viewport's float math may land a hair in front of it, and cards clip that)
        m.end()
        m.scene(192)                                        # what sticks out, on every side and in depth
        m.draw([(-300, 10, 0.5), (400, -100, 0.5), (90, 200, 0.5)], (31, 41, 59, 26))
        m.draw([(2, 2, -1), (62, 3, 0.5), (31, 46, 2)], (53, 58, 97, 93))
        m.end()
        self.check(m)

    def test_sides(self):
        m = Model(48)
        m.scene(0)
        for how, x in ((0, 0), (1, 20), (2, 40)):
            m.culled(how)
            m.draw([(x + 2, 2, 0), (x + 18, 3, 0), (x + 9, 20, 0)], (255, 255, 0, 255))      # clockwise
            m.draw([(x + 2, 26, 0), (x + 9, 44, 0), (x + 18, 27, 0)], (0, 255, 255, 255))
        m.end()
        self.check(m)

    def test_depth(self):
        """Each of the eight orders, with and without writing, against a slope and against the same depth; and what depth begins with"""
        m = Model(8 * 32)
        for n, order in enumerate((NEVER, LESS, EQUAL, LESS_EQUAL, GREATER, NOT_EQUAL, GREATER_EQUAL, ALWAYS)):
            m.scene(32 * n, height=32, first=F(5, 8))
            m.depth_order(ALWAYS)
            m.draw([(1, 1, 0.5), (30.5, 2, 0.5), (3, 30, 0.5)], (255, 0, 0, 255))
            m.depth_order(order, n % 2 == 0)
            m.draw([(0, 12, 0.5), (62, 3.5, 0.5), (28, 31, 0.5)], (0, 255, 0, 255))
            m.draw([(20, 0, 0), (63, 16.5, 1), (2, 28, 0.75)], (0, 0, 255, 255))
            m.depth_order(LESS)
            m.draw([(0, 10, 0.5625), (63, 1, 0.5625), (62, 20, 0.5625)], (255, 255, 255, 255))
            m.end()
        self.check(m)

    def test_blending(self):
        m = Model(4 * 48)
        funcs, factors = range(6), range(11)
        dice = random.Random(5)
        for n in range(4):
            m.scene(48 * n)
            for k in range(24):
                x, y = 10 * (k % 6), 12 * (k // 6)
                blend = 15 if k % 4 else dice.randrange(16)
                blend |= dice.choice(funcs) << 8 | dice.choice(funcs) << 12
                for place in (16, 20, 24, 28):
                    blend |= dice.choice(factors) << place
                if not n:                                   # each factor by itself, then all of them mixed
                    blend = (15 | 0x1100 | k % 11 * 0x01010000) if k < 11 else (15 | 0x1100 | k % 11 * 0x10100000 | 0x01010000) if k < 22 else OVER if k == 22 else 1 << k % 4
                m.draw([(x + 1, y + 1, 0), (x + 9, y + 1, 0), (x + 5, y + 11, 0)], [dice.randrange(256) for _ in range(4)], blend=blend)
            m.end()
        self.check(m)

    def test_random(self):
        for seed in range(4):
            with self.subTest(seed):
                dice, m = random.Random(seed), Model(6 * 40)
                m.culled(0)
                for n in range(6):
                    width, height = dice.randrange(1, 65), dice.randrange(1, 41)
                    m.scene(40 * n, width, height, dice.choice((0, 0x00100000)), dice.choice((None, F(dice.randrange(9), 8))))
                    for _ in range(6):
                        m.depth_order(dice.randrange(8) << 22, dice.random() < 0.7)
                        if dice.random() < 0.3:
                            m.culled(dice.randrange(3))
                        if dice.random() < 0.3:
                            x, y = dice.randrange(width), dice.randrange(height)
                            m.clipped(x, y, dice.randrange(x, 70), dice.randrange(y, 70))
                        flat = F(dice.randrange(9), 8)
                        corners = [(F(dice.randrange(-200, 1200), 16), F(dice.randrange(-200, 900), 16), flat if dice.random() < 0.7 else F(dice.randrange(-1, 10), 8)) for _ in range(dice.randrange(3, 7))]
                        m.draw(corners, [dice.randrange(256) for _ in range(4)], shape=dice.choice((TRIANGLES, STRIP, FAN)), wide=dice.random() < 0.5, shader=dice.randrange(2),
                               blend=OVER if dice.random() < 0.3 else None)
                    m.end()
                self.check(m)

    def test_refused(self):
        """What the translator and the renderer don't know is said, and the rest is drawn"""
        m = Model(48)
        corners = [(2, 2, 0), (60, 3, 0), (31, 44, 0)]
        m.scene(0)
        m.draw(corners, (1, 1, 1, 1), shader=2, there=False)
        m.draw(corners, (1, 1, 1, 1), shader=3, there=False)
        m.draw(corners, (1, 1, 1, 1), shape=0x04000000, there=False)
        m.draw(corners, (1, 1, 1, 1), shader=3, there=False)
        m.draw(corners, (9, 8, 7, 6))
        m.end()
        self.check(m, ['a shader with a color nobody has written', "a shader with an instruction that isn't there yet (0123456789abcdef)", "lines and points with a shader of the program's own"])

    def test_half_moves(self):
        """Moves that write only one register of their pair (the mask): the other one keeps what was there (#190's hands-on review)"""
        m = Model(48)
        m.scene(0)
        m.draw([(2, 2, 0), (60, 3, 0), (31, 44, 0)], (11, 22, 33, 44), shader=4)
        m.end()
        self.check(m)

    @staticmethod
    def cells(m, places, shader=5):
        """One small triangle for each place a texel is fetched at, 16 to a scene"""
        for k, at in enumerate(places):
            x, y = 16 * (k % 4), 12 * (k // 4)
            m.draw([(x + 1, y + 1, 0), (x + 15, y + 2, 0), (x + 4, y + 11, 0)], None, shader=shader, at=at)

    def test_samples(self):
        """Four samples a pixel: edges that go through pixels, one shape behind another that covers only a part of the pixel (each sample has its own depth),
        and what was there before stays, bit by bit, where nothing is drawn. Two samples a pixel: a pixel half covered is half of each color"""
        m = Model(48 * 3)
        for y, form in ((0, 0), (48, 0x00100000)):
            m.scene(y, 64 if not y else 40, 48 if not y else 30, form, first=1, samples=2)
            m.box(F(21, 2), F(17, 4), F(131, 4), F(41, 2), F(1, 4), (200, 100, 40, 255))
            m.box(F(33, 4), F(31, 2), F(75, 2), F(111, 4), F(1, 2), (10, 60, 240, 128))
            m.box(F(61, 2), 2, F(143, 4), F(77, 4), F(1, 8), (255, 255, 255, 0))
            m.end()
        m.scene(96, samples=1)
        m.box(F(9, 2), 4, F(81, 2), 40, F(1, 2), (0, 80, 160, 240))
        m.end()
        self.check(m)

    def test_samples_each_kept(self):
        """A target with four samples a pixel, but a surface that would keep each of them (no averaging): drawn with one, and said"""
        m = Model(48)
        m.scene(0, samples=2, poke=((2, 0x80000000),))
        m.draw([(2, 2, 0), (60, 3, 0), (31, 44, 0)], (9, 8, 7, 6))
        m.end()
        self.check(m, ['several samples a pixel, each kept by itself (drawn with one)'])

    def test_textures(self):
        """Texels fetched by our own sampling instruction (the stand-in sampler layout, vita_shader.h): a linear texture and a strided one, every way of
        addressing, the eight orders of an eight-bit texel, and filtering between texels"""
        dice = random.Random(7)
        m = Model(48 * 4)
        m.scene(0)
        m.texture(3, [dice.getrandbits(32) for _ in range(8 * 4)], 8, 4)                                  # repeated both ways
        self.cells(m, [(F(2 * i + 1, 16) + dice.randrange(-2, 3), F(2 * j + 1, 8) + dice.randrange(-2, 3)) for i, j in ((0, 0), (7, 3), (3, 1), (5, 2), (1, 3), (6, 0), (2, 2), (4, 1))])
        m.texture(3, [dice.getrandbits(32) for _ in range(5 * 5)], 3, 5, STRIDED, line=5, u=MIRROR, v=CLAMP)  # lines longer than the texture
        self.cells(m, [(F(2 * i + 1, 6), F(2 * j + 1, 10)) for i, j in ((-1, 0), (-2, 4), (3, 2), (4, 1), (5, -3), (0, 7), (1, 9), (2, 2))])
        m.end()
        m.scene(48)
        for form in (ABGR, ARGB, RGBA, BGRA, XBGR, XRGB, RGBX, BGRX):
            m.texture(3, [dice.getrandbits(32) for _ in range(8)], 8, 1, form=form, u=CLAMP)
            self.cells(m, [(F(5, 16), F(1, 2)), (F(-1, 3), F(1, 2))])
        m.end()
        m.scene(96)
        m.texture(3, [dice.getrandbits(32) for _ in range(8 * 4)], 8, 4, linear=True)                     # between texels, also across the edge
        self.cells(m, [(F(4 * i + 3, 32), F(4 * j + 3, 16)) for i in range(8) for j in (0, 3)])
        m.end()
        m.scene(144)
        m.texture(3, [dice.getrandbits(32) for _ in range(8 * 2)], 8, 2, line=8, u=CLAMP, v=MIRROR, linear=True)
        self.cells(m, [(F(4 * i + 1, 32), F(2 * j + 1, 8)) for i in range(-1, 9, 2) for j in (-2, 1, 5)])
        m.end()
        self.check(m)

    def test_textures_small_texels(self):
        """Texels of one, two and three bytes, and a width that isn't a multiple of 8: its lines go on to the next one"""
        dice = random.Random(17)

        def wide(v, most):
            return int(F(v * 255, most) + F(1, 2))
        # the form's number, bits of a texel, and red, green, blue, alpha of one
        forms = (
            (0x02000000, 16, lambda w: [wide(w >> s & 15, 15) for s in (0, 4, 8, 12)]),                                     # U4U4U4U4_ABGR
            (0x02002000, 16, lambda w: [wide(w >> s & 15, 15) for s in (12, 8, 4, 0)]),                                     # ..._RGBA
            (0x04000000, 16, lambda w: [wide(w & 31, 31), wide(w >> 5 & 31, 31), wide(w >> 10 & 31, 31), 255 * (w >> 15)]),   # U1U5U5U5_ABGR
            (0x04002000, 16, lambda w: [wide(w >> 11, 31), wide(w >> 6 & 31, 31), wide(w >> 1 & 31, 31), 255 * (w & 1)]),     # U5U5U5U1_RGBA
            (0x05000000, 16, lambda w: [wide(w & 31, 31), wide(w >> 5 & 63, 63), wide(w >> 11, 31), 255]),                    # U5U6U5_BGR
            (0x05001000, 16, lambda w: [wide(w >> 11, 31), wide(w >> 5 & 63, 63), wide(w & 31, 31), 255]),                    # U5U6U5_RGB
            (0x00005000, 8, lambda w: [w, w, w, 255]),                                                                        # U8_1RRR
            (0x00007000, 8, lambda w: [255, 255, 255, w]),                                                                    # U8_R111
            (0x98000000, 24, lambda w: [w & 255, w >> 8 & 255, w >> 16, 255]),                                                # U8U8U8_BGR
        )
        m = Model(48 * 3)
        for n, (form, size, parts) in enumerate(forms):
            if n % 3 == 0:
                m.scene(16 * n)
            width, line, height = 5, 8, 3
            values = [dice.getrandbits(size) for _ in range(line * height)]
            data = b''.join(v.to_bytes(size // 8, 'little') for v in values)
            m.texture(3, list(struct.unpack(f'<{len(data) // 4}I', data)), width, height, form=form, u=CLAMP, v=CLAMP)
            m.textures[3] = ([r | g << 8 | b << 16 | a << 24 for r, g, b, a in map(parts, values)], width, height, line, ABGR, CLAMP, CLAMP, False)
            for k, (i, j) in enumerate(((0, 0), (4, 0), (1, 1), (3, 2))):
                x, y = 16 * k, 14 * (n % 3)
                m.draw([(x + 1, y + 1, 0), (x + 15, y + 2, 0), (x + 4, y + 13, 0)], None, shader=5, at=(F(2 * i + 1, 10), F(2 * j + 1, 6)))
            if n % 3 == 2:
                m.end()
        self.check(m)

    def test_textures_far_lines(self):
        """A strided texture with the longest lines there are (32768 texels: every part of the stride's field counts, its top bits too) and a width that
        isn't a multiple of 8"""
        dice = random.Random(11)
        m = Model(96)
        m.scene(0)
        m.texture(3, [dice.getrandbits(32) for _ in range(32768 + 3)], 3, 2, STRIDED, line=32768, u=CLAMP, v=CLAMP)
        self.cells(m, [(F(1, 6), F(1, 4)), (F(5, 6), F(3, 4)), (F(1, 2), F(3, 4)), (F(1, 6), F(3, 4))])
        m.end()
        m.scene(48)
        m.texture(3, [dice.getrandbits(32) for _ in range(4100 * 2)], 3, 2, STRIDED, line=4100, u=CLAMP, v=CLAMP)   # (4100 - 1 = 512 << 3 | 3: only the middle field's top bit)
        self.cells(m, [(F(1, 6), F(1, 4)), (F(5, 6), F(3, 4)), (F(1, 2), F(3, 4)), (F(1, 6), F(3, 4))])
        m.end()
        self.check(m)

    def test_textures_many(self):
        """More textures in one scene than vita_card.cpp makes (1024; each is its own piece of the card's memory, and a card allows only so many):
        said once, those draws left out, the rest drawn, and the next scene can have its own textures again"""
        dice = random.Random(13)
        m = Model(96)
        m.scene(0)
        for k in range(1024 + 3):
            m.texture(3, [dice.getrandbits(32) for _ in range(8)], 8, 1)
            x, y = 16 * (k % 4), 12 * (k // 4 % 4)
            m.draw([(x + 1, y + 1, 0), (x + 15, y + 2, 0), (x + 4, y + 11, 0)], None, shader=5, at=(F(1, 16), F(1, 2)), there=k < 1024)
        m.draw([(1, 40, 0), (60, 41, 0), (30, 47, 0)], (200, 100, 50, 255))
        m.end()
        m.scene(48)
        m.texture(3, [dice.getrandbits(32) for _ in range(8)], 8, 1)
        m.draw([(1, 1, 0), (15, 2, 0), (4, 11, 0)], None, shader=5, at=(F(1, 16), F(1, 2)))
        m.end()
        self.check(m, ['this many textures in one scene'])

    def test_textures_shared_samplers(self):
        """Samplers are shared by their settings: two textures in one scene alike but for v's way of addressing (repeat, then mirror) must each get
        their own (the recheck reviewer's case; outside 0..1 on v the two differ). The same for two alike but for the magnifying filter
        (linear with a nearest minifying filter, then nearest), sampled between texels"""
        dice = random.Random(17)
        m = Model(96)
        m.scene(0)
        m.texture(3, [dice.getrandbits(32) for _ in range(8 * 4)], 8, 4, u=CLAMP, v=REPEAT)
        self.cells(m, [(F(5, 16), F(-3, 8)), (F(3, 16), F(11, 8))])
        m.texture(3, [dice.getrandbits(32) for _ in range(8 * 4)], 8, 4, u=CLAMP, v=MIRROR)
        self.cells(m, [(F(5, 16), F(-3, 8)), (F(3, 16), F(11, 8)), (F(7, 16), F(-5, 8))])
        m.end()
        m.scene(48)
        m.texture(3, [dice.getrandbits(32) for _ in range(8 * 4)], 8, 4, linear=True, minify=False)
        self.cells(m, [(F(7, 32), F(3, 16)), (F(13, 32), F(9, 16))])
        m.texture(3, [dice.getrandbits(32) for _ in range(8 * 4)], 8, 4)
        self.cells(m, [(F(7, 32), F(3, 16)), (F(13, 32), F(9, 16)), (F(21, 32), F(7, 16))])
        m.end()
        self.check(m)

    def test_textures_refused(self):
        """What isn't known yet about textures is said, the draw is left out, and the rest is drawn"""
        m = Model(48)
        m.scene(0)
        corners = [(2, 2, 0), (60, 3, 0), (31, 44, 0)]
        say = []
        for how, what in (({'kind': SWIZZLED, 'width': 4, 'height': 4}, "a texture that isn't in lines (swizzled, tiled or a cube)"),
                          ({'u': MIRROR_CLAMP}, 'a texture with this way of addressing'),
                          ({'mipmaps': 2}, 'a texture with mipmaps'),
                          ({'at': 0xFFFFF000}, "a texture outside the program's memory"),
                          ({'kind': STRIDED, 'line': 2}, 'a texture whose lines are shorter than it is wide')):   # (the kernel lets 8-byte lines through)
            k = {'width': 8, 'height': 2, **how}
            m.texture(3, [1] * (k['width'] * k['height']), k.pop('width'), k.pop('height'), **k)
            m.draw(corners, None, shader=5, at=(F(1, 2), F(1, 2)), there=False)
            say.append(what)
        m.texture(3, [0x11223344] * 8, 8, 1)
        m.draw(corners, None, shader=6, at=(F(1, 2), F(1, 2)), there=False)
        word = 0x1C << 59 | 1 << 50 | 1 << 42 | 1 << 34 | 3 << 30 | 4 << 21 | 0 << 14 | 64 << 7
        say.append(f"a shader with a sampling of a texture the file doesn't name ({word:016x})")
        # Shader 7: its uniforms reach into the textures' registers, though register 16 + their count (0xFFFFFFF2) wraps round to 2 in 32 bits
        m.draw(corners, None, shader=7, at=(F(1, 2), F(1, 2)), there=False)
        word = 0x1C << 59 | 1 << 50 | 1 << 42 | 1 << 34 | 3 << 30 | 4 << 21 | 16 << 14 | 76 << 7
        say.append(f"a shader with uniforms that reach into the textures' registers ({word:016x})")
        m.draw(corners, None, shader=5, at=(F(1, 2), F(1, 2)))
        m.end()
        self.check(m, say)

    def test_surface_written_over(self):
        """A program writes over its surface's description after it was set up: a stride that would wrap round in 32 bits, no height, short lines.
        Each scene is left out with a word, nothing outside the program's memory is touched, and a right scene after them is still drawn"""
        m = Model(48)
        corners = [(2, 2, 0), (60, 3, 0), (31, 44, 0)]
        for poke in (((3, 5 << 16 | 1), (4, 0x40000001)), ((3, 64),), ((4, 32),), ((3, 0xFFFF << 16 | 64), (4, 0x10000))):
            m.scene(0, poke=poke)
            m.draw(corners, (1, 1, 1, 1), there=False)
            m.end()
        m.scene(0)
        m.draw(corners, (9, 8, 7, 6))
        m.end()
        self.check(m, ['a picture outside the program\'s memory', 'a picture without a size, or with lines shorter than it is wide', 'a picture of this size'])


if __name__ == '__main__':
    unittest.main()
