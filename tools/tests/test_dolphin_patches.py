# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests for Dolphin's default-on game patches: tools/dolphin_flags.py reading them from a
GameSettings .ini and tools/stage.py turning them into Gecko writes (no game data needed).

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import json
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault('RECOMP_GAME', 'brawl')   # game_config needs a game to import
import dolphin_flags   # noqa: E402
import gecko   # noqa: E402
import stage   # noqa: E402
from dol import Dol   # noqa: E402
from test_gecko import DATA, TEXT, make_dol   # noqa: E402  (its DOL: nops at TEXT)

INI = """# GXXX01 - made up
[OnFrame]
$Frame limiter
0x{t:08X}:dword:0x4E800020
$Only when it holds a nop
0x{t4:08X}:dword:0x38600001:0x60000000
$Only when it holds something else
0x{t8:08X}:dword:0x38600002:0x12345678 # note after the line
$Data fix
0x{d:08X}:byte:0x01
$Not turned on
0x{t:08X}:dword:0x00000000

[OnFrame_Enabled]
$Frame limiter
$Only when it holds a nop
$Only when it holds something else
$Data fix
""".format(t=TEXT, t4=TEXT + 4, t8=TEXT + 8, d=DATA)


class DolphinPatchesTest(unittest.TestCase):
    def setUp(self):
        fd, self.ini = tempfile.mkstemp(suffix='.ini')
        with os.fdopen(fd, 'w') as f:
            f.write(INI)
        self.dol_path, _ = make_dol()

    def tearDown(self):
        os.remove(self.ini)
        os.remove(self.dol_path)

    def test_read_only_enabled(self):
        p = dolphin_flags.read_patches(self.ini)
        self.assertEqual([x['name'] for x in p],
                         ['Frame limiter', 'Only when it holds a nop', 'Only when it holds something else', 'Data fix'])
        self.assertEqual(p[0]['writes'], [[TEXT, 4, 0x4E800020, None]])
        self.assertEqual(p[2]['writes'], [[TEXT + 8, 4, 0x38600002, 0x12345678]])
        self.assertEqual(p[3]['writes'], [[DATA, 1, 1, None]])

    def test_codes_and_classify(self):
        table = {'patches': {'GXX': dolphin_flags.read_patches(self.ini)}}
        fd, path = tempfile.mkstemp(suffix='.json')
        with os.fdopen(fd, 'w') as f:
            json.dump(table, f)
        old = stage.DOLPHIN_PATCHES
        stage.DOLPHIN_PATCHES = path
        try:
            dol = Dol(self.dol_path)
            codes, notes = stage.dolphin_codes('GXXE01', dol)
        finally:
            stage.DOLPHIN_PATCHES = old
            os.remove(path)
        # the compare that doesn't match main.dol is left out, with a note
        self.assertEqual(len(codes), 3)
        self.assertEqual(len(notes), 1)
        self.assertIn('not 12345678', notes[0])
        # writes into the code are baked, the data write stays a runtime code
        j = gecko.classify(codes, dol, []).to_json()
        self.assertEqual(sorted(b['addr'] for b in j['baked']), [f'{TEXT:08X}', f'{TEXT + 4:08X}'])
        self.assertEqual(len(j['runtime']), 1)


if __name__ == '__main__':
    unittest.main()
