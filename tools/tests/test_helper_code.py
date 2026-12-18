# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests for small helpers with made-up files in a temporary folder: game_addrs.all_addr_names
(listing files), Region.out / repr, Executable.source_file.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault('RECOMP_GAME', 'brawl')
import game_addrs   # noqa: E402
import regions      # noqa: E402


class AllAddrNamesTest(unittest.TestCase):
    def test_names_in_file_and_line_order(self):
        with tempfile.TemporaryDirectory() as tmp:
            os.makedirs(os.path.join(tmp, 'g1'))
            os.makedirs(os.path.join(tmp, 'recipes', 'sdk_masters'))
            with open(os.path.join(tmp, 'g1', 'game_addrs.txt'), 'w') as f:
                f.write('# comment\nalpha 0x1  # tail\n\n   \n@build x\nbeta\r\n  gamma 2\n')
            with open(os.path.join(tmp, 'recipes', 'runtime_names.txt'), 'w') as f:
                f.write('rt1\n#only comment\nrt2 x')
            for n, body in (('b.txt', '@from y\nmb\n'), ('a.txt', 'ma # c\n')):
                with open(os.path.join(tmp, 'recipes', 'sdk_masters', n), 'w') as f:
                    f.write(body)
            with mock.patch.object(game_addrs, 'ROOT', tmp), \
                    mock.patch.object(game_addrs, 'all_games', lambda: ['g1']), \
                    mock.patch.object(game_addrs, 'recipe_dir', lambda g: os.path.join(tmp, g)):
                self.assertEqual(game_addrs.all_addr_names(),
                                 ['alpha', 'beta', 'gamma', 'rt1', 'rt2', 'ma', 'mb'])


class RegionTest(unittest.TestCase):
    def test_out_and_repr(self):
        r = regions.Region('RABC01', 'USA', 'usa')
        with mock.patch.object(regions, 'WORK', 'W'):
            self.assertEqual(r.out(), os.path.join('W', 'out', 'RABC01'))
            self.assertEqual(r.out('a', 'b.json'), os.path.join('W', 'out', 'RABC01', 'a', 'b.json'))
        self.assertEqual(repr(r), 'RABC01')

    def test_source_file(self):
        parent = regions.Region('RABC01', 'USA', 'usa')
        with tempfile.TemporaryDirectory() as tmp:
            os.makedirs(os.path.join(tmp, 'files', 'sub'))
            for p in ('files/zz.txt', 'files/zlj_f.bin', 'files/sub/zlj_f.TGC'):
                open(os.path.join(tmp, *p.split('/')), 'w').close()
            with mock.patch.object(regions.Executable, 'data_dir', lambda self: tmp):
                self.assertEqual(regions.Executable(parent, 'zlj_f').source_file(),
                                 os.path.join(tmp, 'files', 'sub', 'zlj_f.TGC'))
                self.assertIsNone(regions.Executable(parent, 'nope').source_file())
                self.assertEqual(regions.Executable(parent, 'x', 'files/a/b.tgc').source_file(),
                                 os.path.join(tmp, 'files', 'a', 'b.tgc'))
            with mock.patch.object(regions.Executable, 'data_dir', lambda self: None):
                self.assertIsNone(regions.Executable(parent, 'x').source_file())


if __name__ == '__main__':
    unittest.main()
