#!/usr/bin/env python3
# SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
"""Plays make_test_capture.py's scene (no game data in it) on the software renderer and on the graphics
card and checks that both draw what they should: CI runs it on Linux with Mesa's software Vulkan.

  check_renderers.py <recomparch_xbox_replay> [--device <part of a Vulkan device's name>] [--need-gpu]
    --device    which Vulkan (NV2A_VK_DEVICE; llvmpipe: Mesa's, which runs on the processor)
    --need-gpu  no usable Vulkan is a failure (without it: only the software renderer is checked then)
"""
import argparse
import os
import re
import struct
import subprocess
import sys
import tempfile

FIVE = [(r, g, b) for r in range(28, 37) for g in range(195, 210) for b in range(60, 70)]   # (32, 200, 64) in five bits a colour
OFF = {470: (0, 0, 0), 430: (0, 0, 0), 390: (74, 148, 65), 350: (255, 255, 255)}   # x of squares only the fixes draw right: their colours without them
BONES = (200, 0, 200)
HERE = os.path.dirname(os.path.abspath(__file__))
failed = []


def check(ok, what):
    print(('ok    ' if ok else 'FAIL  ') + what)
    if not ok:
        failed.append(what)


def picture(path):
    d = open(path, 'rb').read()
    at, w, h = struct.unpack_from('<I', d, 10)[0], *struct.unpack_from('<ii', d, 18)
    return w, h, d[at:at + w * h * 4]


def pixel(p, x, y):
    """(red, green, blue) at x, y from the top left (a BMP starts at the bottom)"""
    i = ((p[1] - 1 - y) * p[0] + x) * 4
    return p[2][i + 2], p[2][i + 1], p[2][i]


def overwritten(r):
    m = re.search("the title's image: (.*)", r.stdout)
    return 'exit %d, %s' % (r.returncode, m.group(1) if m else 'no answer')


def within(a, b, limit):
    n = a[0] * a[1]
    x, y = a[2], b[2]
    return 100 * sum(max(abs(x[i] - y[i]), abs(x[i + 1] - y[i + 1]), abs(x[i + 2] - y[i + 2])) <= limit for i in range(0, n * 4, 4)) / n


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('replay')
    ap.add_argument('--device')
    ap.add_argument('--need-gpu', action='store_true')
    a = ap.parse_args()
    tool = os.path.abspath(a.replay)
    with tempfile.TemporaryDirectory() as t:
        plain, lines = os.path.join(t, 'plain.nvcap'), os.path.join(t, 'lines.nvcap')
        make = [sys.executable, os.path.join(HERE, 'make_test_capture.py')]
        subprocess.run(make + [plain], check=True)
        subprocess.run(make + [lines, '--lines'], check=True)
        odd = os.path.join(t, 'odd.nvcap')
        subprocess.run(make + [odd, '--odd'], check=True)
        copies = os.path.join(t, 'copies.nvcap')
        subprocess.run(make + [copies, '--odd-copies'], check=True)

        code = os.path.join(t, 'code.nvcap')
        subprocess.run(make + [code, '--code'], check=True)
        two = os.path.join(t, 'two.nvcap')
        subprocess.run(make + [two, '--two-buffers'], check=True)
        reshape = os.path.join(t, 'reshape.nvcap')
        subprocess.run(make + [reshape, '--reshape'], check=True)

        def kept(r):
            m = re.search(r'(\d+) kept their picture as they grew', r.stdout)
            return (m.group(1) if m else 'no count') + ' kept'

        def play(name, scene, *more, **env):
            out = os.path.join(t, name + '.bmp')
            e = {**os.environ, **env}
            if a.device:
                e['NV2A_VK_DEVICE'] = a.device
            r = subprocess.run([tool, scene, '--loops', '6', '--out', out, '--word', '80B00008', *more], env=e, capture_output=True, text=True,
                               errors='replace', timeout=300)
            return r, picture(out) if r.returncode == 0 else None

        r, soft = play('soft', plain, '--fixes')
        check(r.returncode == 0, 'the software renderer plays the scene')
        if not soft:
            print(r.stdout + r.stderr)
            return 1
        check('word at 80B00008: 1200\n' in r.stdout, 'software: the visibility test counts the 1200 pixels that show')
        check(pixel(soft, 508, 28) == (255, 0, 0), 'software: the small square is red (no mip levels)')
        check(pixel(soft, 470, 30) == (40, 80, 255), 'software: two dot products find texel (10, 20)')
        check(pixel(soft, 430, 30) == (40, 80, 255), 'software: a 2D copy of the picture is drawn from')
        check(pixel(soft, 390, 30) in FIVE, 'software: a 5:5:5 surface keeps its colours')
        check(pixel(soft, 306, 48) == (224, 160, 32), "software: vertices, a surface, a 2D copy and a texture in RAM's first mirror")
        check(pixel(soft, 336, 48) == (128, 64, 192), "software: a palette in RAM's first mirror")
        r, far = play('far', copies, '--fixes')
        check(far is not None and far[2] == soft[2], 'software: 2D copies from and to impossible addresses are left out (exit %d)' % r.returncode)
        check(pixel(soft, 350, 30) == (0, 0, 255), 'software: a swizzled A8B8G8R8 texture is blue')
        check(pixel(soft, 310, 30) == BONES, 'software: a square moved by two bones lies between them')
        check(pixel(soft, 366, 48) == (224, 160, 32), 'software: a surface drawn by its tiled name and read by the other')
        r, safe = play('safe', code, '--fixes')
        check(r.returncode == 0 and "the title's image: 0 bytes overwritten\n" in r.stdout,
              "software: surfaces, clears and copies over the title's code are left out (%s)" % overwritten(r))
        check(safe is not None and safe[2] == soft[2], 'and leave the picture as it is')
        # without the switch (nv2a_console_fixes; a game's host always sets it): none of what patches 0021 to 0029 put right
        r, off = play('off', plain, '--word', '80CBBCB0')
        check('word at 80CBBCB0: 0\n' in r.stdout, 'software without the switch: no 2D copy is made')   # (a pixel of the copy)
        check(off is not None and [pixel(off, x, 30) for x in OFF] == list(OFF.values()), 'software without the switch: draws as it did before')
        check(off is not None and pixel(off, 310, 30) == BONES, 'software without the switch: a square moved by two bones lies between them all the same (0025)')
        check(off is not None and pixel(off, 306, 48) == (32, 64, 96), "software without the switch: RAM's mirrors hold no vertices, as before")
        r, gpu = play('gpu', plain, '--gpu', NV2A_VK_NO_MIPS='1')
        if r.returncode == 3:
            print(r.stdout.strip())
            print('the graphics card is not checked here')
            if a.need_gpu:
                check(False, 'a usable Vulkan was asked for')
            return 1 if failed else 0
        check(r.returncode == 0, 'the graphics card plays the scene')
        if not gpu:
            print(r.stdout + r.stderr)
            return 1
        check('word at 80B00008: 1200\n' in r.stdout, 'graphics card: the visibility test counts 1200 pixels')
        check('SOMETHING FAILED' not in r.stdout, 'graphics card: nothing failed')
        # (colours aren't equal: the rasteriser interpolates them linearly on the screen, the console doesn't)
        near = within(gpu, soft, 32)
        check(near >= 99.8, 'graphics card, level 0 only: %.3f %% of pixels within 32 of the software picture (at least 99.8)' % near)
        # the picture's surface grows in the middle of a frame (one pass, so no earlier pass hides a loss): its new image keeps
        # what was drawn before, instead of being filled from memory that holds an older picture or none
        r, grown = play('grown', reshape, '--gpu', '--loops', '1', NV2A_VK_NO_MIPS='1')
        check(grown is not None and pixel(grown, 4, 4) == (32, 64, 96), 'graphics card: a surface that grows mid-frame keeps its clear (exit %d)' % r.returncode)
        near = within(grown, soft, 32) if grown else 0
        check(near >= 99.8, 'and its picture: %.3f %% of pixels within 32 of the software picture (at least 99.8)' % near)
        check(' 1 kept their picture as they grew' in r.stdout,
              'and only that surface keeps its picture, not the one whose width changed (%s)' % kept(r))
        r, wild = play('wild', odd, '--gpu', NV2A_VK_NO_MIPS='1')
        check(r.returncode == 0 and 'SOMETHING FAILED' not in r.stdout, 'graphics card: batches with impossible addresses and sizes do no harm (exit %d)' % r.returncode)
        check(wild is not None and wild[2] == gpu[2], 'and leave the picture as it is')
        r, safe = play('safe', code, '--gpu', '--window', NV2A_VK_NO_MIPS='1')
        check(r.returncode == 0 and "the title's image: 0 bytes overwritten\n" in r.stdout and 'SOMETHING FAILED' not in r.stdout,
              "graphics card: surfaces, clears and copies over the title's code are left out (%s)" % overwritten(r))
        # the recorder while a graphics card draws: the second frame, whose buffer in memory still holds an older picture
        name = os.path.join(t, 'recorded')
        open(name + '.go', 'w').close()
        r, _ = play('recording', two, '--gpu', '--loops', '1', NV2A_VK_NO_MIPS='1', RECOMP_NV2A_CAPTURE=name)
        check(os.path.exists(name + '_0.nvcap'), 'a frame drawn by the graphics card is recorded (exit %d)' % r.returncode)
        if os.path.exists(name + '_0.nvcap'):
            r, again = play('again', name + '_0.nvcap', '--fixes', '--loops', '1')
            check(again is not None and pixel(again, 4, 4) == pixel(soft, 4, 4) == (32, 64, 96), 'and the recording starts with the clear, not with the older picture')
            near = within(again, soft, 0) if again else 0
            check(near >= 99.99, 'and gives the same picture, the 2D copies in it too: %.3f %% of pixels equal (at least 99.99)' % near)
        r, full = play('full', lines, '--gpu', '--window')
        check(r.returncode == 0 and '12 pictures shown' in r.stdout, 'graphics card: all 12 pictures reach the window path')
        if full:
            check(pixel(full, 508, 28) == (0, 0, 255), 'graphics card: the small square is blue (mip level 2)')
            check(pixel(full, 470, 30) == (40, 80, 255), 'graphics card: two dot products find texel (10, 20)')
            check(pixel(full, 430, 30) == (40, 80, 255), 'graphics card: a 2D copy of the picture is drawn from')
            check(pixel(full, 390, 30) in FIVE, 'graphics card: a 5:5:5 surface keeps its colours')
            check(pixel(full, 350, 30) == (0, 0, 255), 'graphics card: a swizzled A8B8G8R8 texture is blue')
            check(pixel(full, 310, 30) == BONES, 'graphics card: a square moved by two bones lies between them')
            check(pixel(full, 306, 48) == (224, 160, 32), "graphics card: vertices, a surface, a 2D copy and a texture in RAM's first mirror")
            check(pixel(full, 336, 48) == (128, 64, 192), "graphics card: a palette in RAM's first mirror")
            check(pixel(full, 366, 48) == (224, 160, 32), 'graphics card: a surface drawn by its tiled name and read by the other')
            check(pixel(full, 70, 60) == (0, 255, 0), 'graphics card: lines are drawn')
            check(pixel(full, 20, 20) == (255, 255, 0), 'graphics card: points are drawn')
        r, over = play('over', plain, '--gpu', '--window', NV2A_VK_FAIL_AT='5')
        check('the processor draws from here on' in r.stderr, 'a failure in the middle hands over to the software renderer')
        check(over is not None and over[2] == soft[2], 'and its picture is then the software one, pixel for pixel')
    print('%d failed' % len(failed) if failed else 'all well')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
