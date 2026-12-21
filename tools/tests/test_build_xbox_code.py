# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/build_xbox_code.py (an Xbox / Xbox 360 game's library built on the player's PC
with the build kit; batch 10 of the Xbox cores plan): which recipes it takes, the build kit's
stamp, and --check / --if-changed against a library's stamp. No compiler or game is needed.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import shutil
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import build_xbox_code   # noqa: E402


class RecipeTest(unittest.TestCase):
    def test_external_recipes(self):
        self.assertTrue(build_xbox_code.is_external('freeriders'))    # recipes/x360
        self.assertTrue(build_xbox_code.is_external('sonicriders'))   # recipes/xbox
        self.assertFalse(build_xbox_code.is_external('blackknight'))  # GameCube / Wii
        self.assertFalse(build_xbox_code.is_external('xsawe'))        # an experimental game: no recipe here

    def test_not_an_xbox_recipe(self):
        d = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, d)
        status = os.path.join(d, 'status')
        self.assertEqual(build_xbox_code.main(['--game', 'blackknight', '--out', os.path.join(d, 'x.dll'),
                                               '--status', status]), 1)
        with open(status, encoding='utf-8') as f:
            self.assertTrue(f.read().startswith('failed '))


class KitStampTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)

    def part(self, name, text):
        p = os.path.join(self.dir, name)
        with open(p, 'w', encoding='utf-8') as f:
            f.write(text)
        return (name, p)

    def stamp(self, parts):
        dest = os.path.join(self.dir, 'kit')
        s = build_xbox_code.write_kit_stamp(dest, parts)
        with open(os.path.join(dest, 'cores', 'kit_stamp.txt'), encoding='utf-8') as f:
            self.assertEqual(f.read().strip(), s)
        return s

    def test_same_files_same_stamp_in_any_order(self):
        a, b = self.part('a', 'one'), self.part('b', 'two')
        self.assertEqual(self.stamp([a, b]), self.stamp([b, a]))
        self.assertEqual(len(self.stamp([a, b])), 32)

    def test_any_change_changes_it(self):
        a, b = self.part('a', 'one'), self.part('b', 'two')
        first = self.stamp([a, b])
        self.part('b', 'two!')
        self.assertNotEqual(self.stamp([a, b]), first)
        # a file's name counts too (the same bytes under another name)
        self.assertNotEqual(self.stamp([a, ('c', b[1])]), self.stamp([a, b]))


class CheckTest(unittest.TestCase):
    """--check / --if-changed: a library stands while its <library>.stamp equals the kit's."""
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.out = os.path.join(self.dir, 'freeriders.dll')
        self.status = os.path.join(self.dir, 'status')

    def run_check(self, *flags, kit='kit-1'):
        with mock.patch.object(build_xbox_code, 'kit_stamp', return_value=kit), \
                mock.patch.object(build_xbox_code, 'find_vs', return_value=None):
            code = build_xbox_code.main(['--game', 'freeriders', '--out', self.out, '--status', self.status, *flags])
        with open(self.status, encoding='utf-8') as f:
            return code, f.read()

    def write(self, path, text):
        with open(path, 'w', encoding='utf-8') as f:
            f.write(text)

    def test_unchanged_with_the_same_stamp(self):
        self.write(self.out, 'library')
        self.write(self.out + '.stamp', 'kit-1\n')
        self.assertEqual(self.run_check('--check'), (0, "ok unchanged The game's library was built with this "
                                                        "program's build kit: nothing to build\n"))
        self.assertEqual(self.run_check('--if-changed')[0], 0)

    def test_changed_with_another_stamp_or_none(self):
        self.write(self.out, 'library')
        self.write(self.out + '.stamp', 'kit-0\n')
        code, status = self.run_check('--check')
        self.assertEqual(code, 0)
        self.assertTrue(status.startswith('ok changed '))
        os.remove(self.out + '.stamp')
        self.assertTrue(self.run_check('--check')[1].startswith('ok changed '))

    def test_if_changed_builds_and_says_why_it_cant(self):
        # another stamp: --if-changed goes on to build, which without Visual Studio stops with the
        # message the hub shows (the status line)
        self.write(self.out, 'library')
        self.write(self.out + '.stamp', 'kit-0\n')
        code, status = self.run_check('--if-changed')
        self.assertEqual(code, 1)
        if os.name == 'nt':
            self.assertIn('Build Tools', status)
        self.assertTrue(status.startswith('failed '))


if __name__ == '__main__':
    unittest.main()
