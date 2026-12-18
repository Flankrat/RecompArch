# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests for tools/patch_sites.py: sites from a recipe and from the program's
recomp_discovered.txt (main.dol and module ones; other lines ignored), and the list the
program gets.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import shutil
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import patch_sites   # noqa: E402


class FakeRegion:
    game_id = 'TEST01'

    def __init__(self, data):
        self.data = data

    def data_dir(self):
        return self.data


class PatchSitesTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        with open(os.path.join(self.dir, 'recomp_discovered.txt'), 'w') as fp:
            fp.write('# comment\n'
                     '801c7484 main lr=80574884\n'                       # a function: not a site
                     '80001234 patch word=4903a1f8\n'
                     '81014c2c patch word=4b000000 module=sora_menu_sel_char\n'
                     '810148dc entry module=sora_menu_sel_char lr=817c8380\n')

    def test_load(self):
        cfg = {'patch_sites': ['80026db4', 'sora_menu_sel_char:81000010']}
        sites = patch_sites.load(FakeRegion(self.dir), cfg)
        self.assertEqual(sites[None], {0x80026DB4, 0x80001234})
        self.assertEqual(sites['sora_menu_sel_char'], {0x81000010, 0x81014C2C})

    def test_module_entries(self):
        cfg = {'module_entries': ['sora_menu_sel_char:810148d8']}
        self.assertEqual(patch_sites.module_entries(FakeRegion(self.dir), cfg),
                         {'sora_menu_sel_char': {0x810148D8, 0x810148DC}})

    def test_module_data(self):
        cfg = {'module_data': ['sora_melee:81057d6c', '80001000']}   # a main.dol entry: ignored
        self.assertEqual(patch_sites.module_data(cfg), {'sora_melee': {0x81057D6C}})

    def test_runtime_text(self):
        sites = {None: {0x80026DB4}, 'sora_menu_sel_char': {0x81014C2C}}
        self.assertEqual(patch_sites.runtime_text(sites), '80026db4\nsora_menu_sel_char 81014c2c')

    def test_no_sites(self):
        self.assertEqual(patch_sites.load(FakeRegion(None), {}), {})


if __name__ == '__main__':
    unittest.main()
