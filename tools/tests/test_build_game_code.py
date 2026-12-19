# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/build_game_code.py's marking of the memory dumps a build used (the hub's
module_dump/<ID>/pending.txt -> included.txt), with a made-up hub.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import shutil
import sys
import tempfile
import time
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import build_game_code   # noqa: E402


class MarkDumpsTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        # the hub: games/<game>/build/ (the build's work folder) and module_dump/<ID>/
        self.work = os.path.join(self.dir, 'games', 'AnimalCrossing', 'build')
        self.dump = os.path.join(self.dir, 'module_dump', 'GAFE01')
        os.makedirs(self.dump)
        os.makedirs(os.path.join(self.work, 'out', 'GAFE01'))
        self.touch(os.path.join(self.dump, 'mem1_dump.bin'))
        self.touch(os.path.join(self.dump, 'pending.txt'))

    def touch(self, path, when=None):
        with open(path, 'w') as f:
            f.write('x')
        if when is not None:
            os.utime(path, (when, when))

    def info(self, when):
        self.touch(os.path.join(self.work, 'out', 'GAFE01', 'rso_info.json'), when)

    def test_used_dump_is_marked_included(self):
        # the module was made from the dump (rso_info.json newer than it)
        self.info(time.time() + 10)
        build_game_code.mark_dumps_used({}, self.work)
        self.assertFalse(os.path.exists(os.path.join(self.dump, 'pending.txt')))
        self.assertTrue(os.path.exists(os.path.join(self.dump, 'included.txt')))

    def test_newer_dump_stays_pending(self):
        # a dump taken after the module was made (another module, a later session): not used yet
        self.info(time.time() - 100)
        build_game_code.mark_dumps_used({}, self.work)
        self.assertTrue(os.path.exists(os.path.join(self.dump, 'pending.txt')))

    def test_no_module_made_stays_pending(self):
        build_game_code.mark_dumps_used({}, self.work)
        self.assertTrue(os.path.exists(os.path.join(self.dump, 'pending.txt')))

    def test_hub_from_the_environment(self):
        # an experimental game's build names the hub's games/ (RECOMP_HUB_GAMES)
        self.info(time.time() + 10)
        build_game_code.mark_dumps_used({'RECOMP_HUB_GAMES': os.path.join(self.dir, 'games')}, self.work)
        self.assertTrue(os.path.exists(os.path.join(self.dump, 'included.txt')))


class CheckTest(unittest.TestCase):
    """--check / --if-changed: a library is noted as up to date only when a build would make it
    again unchanged (tools/build_game_dll.py --plan)."""

    def test_unchanged(self):
        plan = {'compile': [], 'files': 3, 'flags_changed': False, 'stamp': 'gen:n lib:l', 'library_stamp': 'gen:o lib:l'}
        self.assertTrue(build_game_code.unchanged(plan))
        self.assertFalse(build_game_code.unchanged({**plan, 'compile': ['ppc_recomp.80003100.cpp']}))
        self.assertFalse(build_game_code.unchanged({**plan, 'flags_changed': True}))
        self.assertFalse(build_game_code.unchanged({**plan, 'library_stamp': None}))

    def test_verified_file(self):
        d = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, d)
        out = os.path.join(d, 'melee.dll')
        build_game_code.write_verified(out, {'library_stamp': 'gen:o lib:l', 'stamp': 'gen:n lib:l'})
        with open(out + '.verified', encoding='utf-8') as f:
            self.assertEqual(f.read(), 'gen:o lib:l\ngen:n lib:l\n')


class LoadedPieceKeyTest(unittest.TestCase):
    """carry_loaded_code's reading of a piece's name (runtime/cpu/hot_code.cpp Key)."""

    def test_release(self):
        self.assertEqual(build_game_code.loaded_piece_key('G9SE8P_L00112233445566aa_80A20824'),
                         ('G9SE8P', '00112233445566aa', 0x80A20824))

    def test_other_program_with_underscores(self):
        # (another program of the disc in main.dol's place: its name has '_' and even "_L")
        self.assertEqual(build_game_code.loaded_piece_key('GQCE52~kasserine_Lpass_Lffffffffffffffff_81300488'),
                         ('GQCE52~kasserine_Lpass', 'ffffffffffffffff', 0x81300488))

    def test_not_loaded_code(self):
        self.assertIsNone(build_game_code.loaded_piece_key('GQCE52_800447A0'))   # main.dol's code
        self.assertIsNone(build_game_code.loaded_piece_key('GQCE52~prologue_800447A0'))
        self.assertIsNone(build_game_code.loaded_piece_key('RSBE01_Lsomemod_80001234'))   # a module, not a hash


if __name__ == '__main__':
    unittest.main()
