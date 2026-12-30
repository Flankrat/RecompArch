# SPDX-License-Identifier: GPL-3.0-or-later
"""Checks tools/data/dolphin_options.json (the codes Dolphin's game settings offer but leave off,
made by tools/dolphin_flags.py) and how tools/stage.py offers them as game options. No game data.

  python -m unittest discover -s tools/tests -p test_dolphin_options.py
"""
import json
import os
import re
import sys
import tempfile
import types
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
os.environ.setdefault('RECOMP_GAME', 'brawl')   # game_config needs a game to import
import dolphin_flags   # noqa: E402
import stage   # noqa: E402

with open(stage.DOLPHIN_OPTIONS, encoding='utf-8') as _f:
    LIST = json.load(_f)


def offered(game_id):
    """What stage.py offers a game from the list (no main.dol: only for games it offers nothing)."""
    return stage.dolphin_options(types.SimpleNamespace(game_id=game_id), None, 0)


class DolphinOptions(unittest.TestCase):
    def test_brawl_netplay_code_gone(self):
        # Dolphin dropped Brawl's "Global Brawl Netplay Settings", its only optional Brawl code
        for stem in ('R', 'RSB', 'RSBE01', 'RSBP01', 'RSBJ01'):
            self.assertFalse(stem in LIST['options'], stem)   # (assertNotIn would print the whole list)
        # neither Brawl nor Project+ gets an option from the list
        self.assertEqual(offered('RSBE01'), ([], []))
        self.assertEqual(offered('RSBEPP'), ([], []))

    def test_netplay_codes_never_offered(self):
        # one is still in Dolphin's files (Mario Power Tennis): stage.py leaves such codes out
        code = {'name': 'Global Settings for Netplay (made up)', 'kind': 'gecko', 'lines': [[0x04001000, 0]]}
        fd, path = tempfile.mkstemp(suffix='.json')
        with os.fdopen(fd, 'w') as f:
            json.dump({'options': {'GXXE01': [code]}}, f)
        old, stage.DOLPHIN_OPTIONS = stage.DOLPHIN_OPTIONS, path
        try:
            self.assertEqual(offered('GXXE01'), ([], []))
        finally:
            stage.DOLPHIN_OPTIONS = old
            os.remove(path)

    def test_games_keep_their_own_checks(self):
        # Dolphin's files offer a code that switches a game's own checks off: neither turned on nor
        # offered here (dolphin_flags.py NOT_OFFERED)
        ini = ('[OnFrame]\n$Bypass Metafortress [someone]\n0x80001000:dword:0x60000000\n'
               '$Something else\n0x80001004:dword:0x60000000\n')
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, 'GXXE01.ini')
            with open(path, 'w', encoding='utf-8') as f:
                f.write(ini)
            self.assertEqual(dolphin_flags.read_patches(path), [])
            self.assertEqual([o['name'] for o in dolphin_flags.read_optional(path)], ['Something else'])
        with open(stage.DOLPHIN_PATCHES, encoding='utf-8') as f:
            on = json.load(f)['patches']
        for lists in (on, LIST['options']):
            self.assertEqual([k for k, v in lists.items() if any('metafortress' in p['name'].lower() for p in v)], [])

    def test_same_dolphin_commit_as_the_tables(self):
        # one run of tools/dolphin_flags.py makes the option list, the patches and both tables
        found = {re.search(r'commit (\w+)', LIST['source']).group(1)}
        for rel in ('runtime/dolphin_game_flags.inc', 'runtime/dolphin_game_values.inc', 'tools/data/dolphin_patches.json'):
            with open(os.path.join(ROOT, *rel.split('/')), encoding='utf-8') as f:
                found.add(re.search(r'commit (\w+)', f.read(400)).group(1))
        self.assertEqual(len(found), 1, found)


if __name__ == '__main__':
    unittest.main()
