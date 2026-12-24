# SPDX-License-Identifier: GPL-3.0-or-later
"""Which folders tools/build_cafe_game.py builds from: a .rpx, a code folder, a decrypted game's folder, and a game
that is still encrypted, which goes through recomparch_wiiu_install first (stood in for here). Made-up files only.

  python -m unittest discover -s tools/tests -p test_cafe_unpack.py -v
"""
import os
import subprocess
import sys
import tempfile
import types
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.dirname(HERE)]
import build_cafe_game                                  # noqa: E402


class UnpackTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.calls = []

    def path(self, *parts, folder=False):
        """A made-up file (or folder) under the test's own folder."""
        path = os.path.join(self.temp.name, *parts)
        os.makedirs(path if folder else os.path.dirname(path), exist_ok=True)
        if not folder:
            open(path, 'wb').close()
        return path

    def unpack(self, game, installer=None, key_file=None, fails=False, title=None):
        def run(command, **_):
            self.calls.append(command)
            if not fails:
                os.makedirs(os.path.join(command[2], 'code'))
                os.makedirs(os.path.join(command[2], 'content'))
            return subprocess.CompletedProcess(command, int(fails), 'AskKeyFile: a made-up answer\n', '')
        options = types.SimpleNamespace(game=game, out=os.path.join(self.temp.name, 'out'), installer=installer, key_file=key_file,
                                        title=title)
        with mock.patch.object(build_cafe_game.subprocess, 'run', run):
            return build_cafe_game.unpack(options)

    def test_plain_games_need_no_installer(self):
        rpx = self.path('game', 'Code', 'a.rpx')
        content = self.path('game', 'content', folder=True)
        game = os.path.join(self.temp.name, 'game')
        for installer in (None, 'installer'):
            self.assertEqual(self.unpack(rpx, installer), (rpx, None))
            self.assertEqual(self.unpack(os.path.dirname(rpx), installer), (os.path.dirname(rpx), None))
            self.assertEqual(self.unpack(game, installer), (os.path.dirname(rpx), content))
        self.assertEqual(self.calls, [])

    def test_encrypted_games_are_installed_once(self):
        target = os.path.join(self.temp.name, 'out', 'game')
        expected = os.path.join(target, 'code'), os.path.join(target, 'content')
        title = os.path.dirname(self.path('title', 'TITLE.TMD'))
        self.assertEqual(self.unpack(title, 'installer', 'my.key', title='0005000010ABCDEF'), expected)
        self.assertEqual(self.calls, [['installer', title, target, '--key-file', 'my.key', '--title', '0005000010ABCDEF']])
        self.assertEqual(self.unpack(self.path('game.wux'), 'installer'), expected)   # (already installed there)
        self.assertEqual(len(self.calls), 1)

    def test_a_refusal_ends_the_build_with_the_installers_words(self):
        with self.assertRaises(SystemExit) as stop:
            self.unpack(self.path('game.wud'), 'installer', fails=True)
        self.assertEqual(str(stop.exception), 'build_cafe_game: AskKeyFile: a made-up answer')


if __name__ == '__main__':
    unittest.main()
