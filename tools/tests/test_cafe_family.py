# SPDX-License-Identifier: GPL-3.0-or-later
"""The Wii U as the program sees it: runtime/cafe built as the family library, a made-up game built by
tools/build_cafe_game.py into a folder, both played by a made-up hub (tools/cafe_test/family_main.cpp). The game
writes on both screens until it is told to leave, and says which buttons it was given.

  python -m unittest discover -s tools/tests -p test_cafe_family.py -v
"""
import glob
import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.dirname(HERE), HERE]
import build_cafe_game                                  # noqa: E402
import make_rpx as m                                    # noqa: E402
import test_cafe_game as game                           # noqa: E402

RUNTIME = os.path.join(game.ROOT, 'runtime')
RELEASING, EXIT = 2, 3                                  # what ProcUIProcessMessages answers
TELEVISION, GAMEPAD = 0, 1
WIDTH, HEIGHT = 1280, 720
RED = 0xC0000000


def game_file():
    a = game.Assembler()
    a.data('status', b'\0' * 0xAC, 4)
    a.data('error', b'\0' * 4)
    a.data('text', 'A')
    a.data('pressed', 'pressed %x\n')
    a.data('saved', 'asked to save\n')
    a.data('left', 'left the loop\n')

    def screens(name, *more):
        for screen in (TELEVISION, GAMEPAD):
            a.code(m.li(3, screen), *more)
            a.call(name)

    a.enter('save')
    a.address(3, 'saved')
    a.call('OSReport')
    a.code(m.li(3, 0))
    a.leave()

    a.enter('main', 31, 30)
    a.address(3, 'save')
    a.call('ProcUIInit', 'proc_ui')
    a.call('VPADInit', 'vpad')
    a.call('OSScreenInit')
    a.code(m.li(3, TELEVISION), m.lis(4, 0xF400))
    a.call('OSScreenSetBufferEx')
    a.code(m.li(3, GAMEPAD), m.lis(4, 0xF480))
    a.call('OSScreenSetBufferEx')
    screens('OSScreenEnableEx', m.li(4, 1))
    a.label('again')
    a.code(m.li(3, 1))
    a.call('ProcUIProcessMessages', 'proc_ui')
    a.code(m.cmpwi(3, EXIT))
    a.jump(m.beq, 'leave')
    a.code(m.cmpwi(3, RELEASING))
    a.jump(m.bne, 'draw')
    a.call('ProcUIDrawDoneRelease', 'proc_ui')
    a.jump(m.b, 'again')
    a.label('draw')
    a.address(4, 'status')
    a.address(6, 'error')
    a.code(m.li(3, 0), m.li(5, 1))
    a.call('VPADRead', 'vpad')
    a.address(4, 'status', 4)
    a.code(m.lwz(4, 0, 4), m.cmpwi(4, 0))
    a.jump(m.beq, 'nothing pressed')
    a.address(3, 'pressed')
    a.call('OSReport')
    a.label('nothing pressed')
    screens('OSScreenClearBufferEx', m.lis(4, RED >> 16))
    a.address(6, 'text')
    a.code(m.li(3, TELEVISION), m.li(4, 0), m.li(5, 0))
    a.call('OSScreenPutFontEx')
    screens('OSScreenFlipBuffersEx')
    a.code(m.li(3, 0), m.lis(4, 15), m.ori(4, 4, 0xCE61))        # a sixtieth of a second
    a.call('OSSleepTicks')
    a.jump(m.b, 'again')
    a.label('leave')
    a.address(3, 'left')
    a.call('OSReport')
    a.call('ProcUIShutdown', 'proc_ui')
    a.code(m.li(3, 5))
    a.call('exit')
    a.leave()
    a.file.entry = m.TEXT + a.labels['main']
    return a.build()


@unittest.skipUnless(game.CXX, 'no C++ compiler on PATH')
class FamilyTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.here = folder.name
        with open(os.path.join(cls.here, 'game.rpx'), 'wb') as out:
            out.write(game_file())
        cls.image = os.path.join(cls.here, 'game', 'cafe_image.bin')
        build_cafe_game.main([os.path.join(cls.here, 'game.rpx'), '--out', os.path.dirname(cls.image)])
        shared = [] if game.WINDOWS else ['-fPIC', '-fvisibility=hidden']
        sources = [*glob.glob(os.path.join(RUNTIME, 'cafe', '**', '*.cpp'), recursive=True),
                   *glob.glob(os.path.join(RUNTIME, 'cpu', 'interp', '*.cpp')),
                   *(os.path.join(RUNTIME, 'platform', *name.split('/')) for name in
                     (('win32/fiber.cpp', 'win32/stack_reserve.cpp') if game.WINDOWS else ('linux/fiber.cpp',)))]
        objects = game.compile_all(sources, cls.here, extra=shared)
        cls.library = os.path.join(cls.here, 'recomparch_wiiu.dll')
        subprocess.run([*game.CXX, '-shared', *(['-luser32'] if game.WINDOWS else ['-pthread']), '-o', cls.library, *objects,
                        *([] if game.WINDOWS else ['-ldl'])], check=True)
        cls.hub = os.path.join(cls.here, 'hub.exe')
        subprocess.run([*game.CXX, '-std=c++20', *([] if game.WINDOWS else ['-pthread']), '-o', cls.hub,
                        os.path.join(game.ROOT, 'tools', 'cafe_test', 'family_main.cpp'), *([] if game.WINDOWS else ['-ldl'])], check=True)

    def play(self, *options, image=None):
        done = subprocess.run([self.hub, self.library, image or self.image, os.path.join(self.here, 'saves'), *options],
                              capture_output=True, text=True, timeout=120)
        lines = [line for line in done.stdout.splitlines() if not line.startswith('[debug]')]
        return done.returncode, lines

    def test_plays_pauses_and_leaves(self):
        picture = os.path.join(self.here, 'last.ppm')
        # (the pad's lower button, which the GamePad calls B, and its left shoulder)
        status, lines = self.play('--press=1:0x1100', '--pause=2', '--seconds=5', f'--picture={picture}')
        text = '\n'.join(lines)
        self.assertEqual(status, 0, text)
        said = [line.split('] ', 2)[-1] for line in lines if '[OSConsole]' in line]
        self.assertEqual(said, ['pressed 4020', 'asked to save', 'left the loop'], text)
        for line in ('paused: stood still', 'resumed: goes on', '[info] the game ended itself (5)', 'stop: 0'):
            self.assertIn(line, lines)
        with open(picture, 'rb') as f:
            data = f.read()
        head = b'P6 %d %d 255\n' % (WIDTH, HEIGHT)
        self.assertTrue(data.startswith(head))
        pixels = data[len(head):]

        def pixel(x, y):
            at = (y * WIDTH + x) * 3
            return tuple(pixels[at:at + 3])
        self.assertEqual(pixel(700, 400), (0xC0, 0, 0))
        # the letter: five by seven points, each two wide and three high, three in and two down
        letter = [''.join('#' if pixel(3 + 2 * x, 2 + 3 * y) == (255, 255, 255) else '.' for x in range(5)) for y in range(7)]
        self.assertEqual(letter, ['.###.', '#...#', '#...#', '#####', '#...#', '#...#', '#...#'])

    def test_the_gamepads_picture(self):
        status, lines = self.play('--seconds=1', '--set=screen=gamepad')
        self.assertEqual(status, 0, lines)
        self.assertTrue(lines[-1].endswith('854 x 480'), lines[-1])

    def test_side_by_side(self):
        status, lines = self.play('--seconds=1', '--set=cores=side')
        self.assertEqual(status, 0, lines)

    def test_what_is_missing_is_said(self):
        status, lines = self.play(image=os.path.join(self.here, 'cafe_image.bin'))
        self.assertEqual((status, lines[-1]), (1, 'not opened: cafe_image.bin is missing: build the game again'))
        lone = os.path.join(self.here, 'lone')
        os.makedirs(lone)
        with open(self.image, 'rb') as f, open(os.path.join(lone, 'cafe_image.bin'), 'wb') as out:
            out.write(f.read())
        status, lines = self.play(image=os.path.join(lone, 'cafe_image.bin'))
        self.assertEqual(status, 1)
        self.assertRegex(lines[-1], r"not opened: The game's code \(.*\) can't be loaded\. Build the game again\.")


if __name__ == '__main__':
    unittest.main()
