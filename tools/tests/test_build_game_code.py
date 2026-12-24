# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/build_game_code.py's marking of the memory dumps a build used (the hub's
module_dump/<ID>/pending.txt -> included.txt, or unused.txt when the build can't use one), with
a made-up hub.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import shutil
import sys
import tempfile
import time
import unittest
from unittest import mock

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

    def mark(self, env=None, read_from=None):
        """as after a build that began to read the code 5 s from now, when the files above are there"""
        with mock.patch('builtins.print'):
            return build_game_code.mark_dumps_used(env or {}, self.work, read_from or time.time() + 5)

    def info(self, when):
        self.touch(os.path.join(self.work, 'out', 'GAFE01', 'rso_info.json'), when)

    def test_used_dump_is_marked_included(self):
        # the module was made from the dump (rso_info.json newer than it)
        self.info(time.time() + 10)
        self.mark()
        self.assertFalse(os.path.exists(os.path.join(self.dump, 'pending.txt')))
        self.assertTrue(os.path.exists(os.path.join(self.dump, 'included.txt')))

    def test_newer_dump_stays_pending(self):
        # a dump taken after the module was made (another module, a later session): not used yet
        self.info(time.time() - 100)
        self.mark()
        self.assertTrue(os.path.exists(os.path.join(self.dump, 'pending.txt')))

    def test_release_not_read_stays_pending(self):
        # no module, and this build didn't read that release's code (out/<ID>/overrides.txt, which
        # tools/build_generated.py writes for each one it reads): the dump wasn't looked at
        self.assertEqual(self.mark(), [])
        self.assertTrue(os.path.exists(os.path.join(self.dump, 'pending.txt')))

    def read(self, when):
        self.touch(os.path.join(self.work, 'out', 'GAFE01', 'overrides.txt'), when)

    def test_dump_the_build_cant_use(self):
        # read, but no module made from it (rel_dump.py and rso.py found none): said once, and the
        # hub doesn't ask for the same build again (before, it did after every build)
        with open(os.path.join(self.dump, 'pending.txt'), 'w') as f:
            f.write('why it was saved\nmade: 90001234 v1\n')
        self.read(time.time() + 10)
        said = self.mark()
        self.assertEqual(len(said), 1)
        self.assertIn('GAFE01', said[0])
        self.assertFalse(os.path.exists(os.path.join(self.dump, 'pending.txt')))
        self.assertFalse(os.path.exists(os.path.join(self.dump, 'included.txt')))
        with open(os.path.join(self.dump, 'unused.txt'), encoding='utf-8') as f:
            self.assertIn('made: 90001234 v1\n', f.read())
        self.assertEqual(self.mark(), [])

    def test_second_unusable_dump_keeps_the_first_note(self):
        # (the program looks for each address it saved a dump for: runtime/cpu/build_notes.h)
        for made in ('made: 90001234 v1\n', 'made: 90005678 v1\n'):
            with open(os.path.join(self.dump, 'pending.txt'), 'w') as f:
                f.write(made)
            self.read(time.time() + 10)
            self.assertEqual(len(self.mark()), 1)
        with open(os.path.join(self.dump, 'unused.txt'), encoding='utf-8') as f:
            text = f.read()
        self.assertIn('made: 90001234 v1\n', text)
        self.assertIn('made: 90005678 v1\n', text)

    def test_dump_saved_after_the_reading_stays_pending(self):
        self.read(time.time() - 100)
        self.assertEqual(self.mark(), [])
        self.assertTrue(os.path.exists(os.path.join(self.dump, 'pending.txt')))

    def test_note_without_a_dump(self):
        # (writing the dump failed: a full drive)
        os.remove(os.path.join(self.dump, 'mem1_dump.bin'))
        self.read(time.time() + 10)
        self.assertEqual(len(self.mark()), 1)
        self.assertFalse(os.path.exists(os.path.join(self.dump, 'pending.txt')))

    def test_dump_saved_while_the_code_was_read(self):
        # after the dump tools ran and before the reading ended: nobody has looked at it
        now = time.time()
        self.read(now + 10)
        self.assertEqual(self.mark(read_from=now - 5), [])
        self.assertTrue(os.path.exists(os.path.join(self.dump, 'pending.txt')))
        self.assertFalse(os.path.exists(os.path.join(self.dump, 'unused.txt')))

    def test_note_that_cant_be_moved(self):
        # the library is built: the build must not fail for it (a folder stands where the file goes)
        for name, made in (('unused.txt', False), ('included.txt', True)):
            os.makedirs(os.path.join(self.dump, name, 'x'))
            self.read(time.time() + 10)
            if made:
                self.info(time.time() + 10)
            self.mark()   # (raises nothing)
            self.assertTrue(os.path.exists(os.path.join(self.dump, 'pending.txt')), name)

    def test_hub_from_the_environment(self):
        # an experimental game's build names the hub's games/ (RECOMP_HUB_GAMES)
        self.info(time.time() + 10)
        self.mark({'RECOMP_HUB_GAMES': os.path.join(self.dir, 'games')})
        self.assertTrue(os.path.exists(os.path.join(self.dump, 'included.txt')))


class OutcomeTest(unittest.TestCase):
    """main() with its steps replaced: what a build, a check and "build if changed" do with a memory
    dump they read and can't use, what they say, and the time they leave on the library."""

    def run_main(self, *options, same):
        d = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, d)
        self.work, self.dump = os.path.join(d, 'games', 'Game', 'build'), os.path.join(d, 'module_dump', 'GAFE01')
        self.out, status = os.path.join(d, 'games', 'Game', 'game_code', 'game.dll'), os.path.join(d, 'status')
        read = os.path.join(self.work, 'out', 'GAFE01', 'overrides.txt')
        for folder in (self.dump, os.path.dirname(self.out), os.path.dirname(read)):
            os.makedirs(folder)
        for path in (os.path.join(self.dump, 'mem1_dump.bin'), os.path.join(self.dump, 'pending.txt'), self.out):
            with open(path, 'w') as f:
                f.write('x')
            os.utime(path, (time.time() - 100, time.time() - 100))

        def generate(b):
            b.read_from = self.began = time.time() - 50
            with open(read, 'w') as f:
                f.write('')
            return True

        def compile_(b):
            with open(b.a.out, 'w') as f:
                f.write('new')
            return True
        plan = {'compile': [] if same else ['a.cpp'], 'files': 1, 'flags_changed': False, 'stamp': 'gen:n lib:l',
                'library_stamp': 'gen:o lib:l'}
        with mock.patch.multiple(build_game_code.Build, generate=generate, compile=compile_, plan=lambda b: plan,
                                 carry_loaded_code=lambda b: None, disc_loader_code=lambda b: None), \
                mock.patch.object(sys, 'argv', ['build_game_code.py', '--game', 'game', '--out', self.out, '--status', status,
                                                '--work', self.work, *options]), mock.patch('builtins.print'):
            self.assertEqual(build_game_code.main(), 0)
        with open(status, encoding='utf-8') as f:
            return f.read()

    def pending(self):
        return os.path.exists(os.path.join(self.dump, 'pending.txt'))

    def time_of(self, path):
        return round(os.path.getmtime(path) - self.began)

    def test_build(self):
        self.assertIn("can't be built in", self.run_main(same=False))
        self.assertFalse(self.pending())
        self.assertEqual(self.time_of(self.out), 0)   # (what was saved while it ran is asked for)

    def test_unchanged_build(self):
        said = self.run_main('--if-changed', same=True)
        self.assertTrue(said.startswith('ok unchanged '))
        self.assertIn("can't be built in", said)
        self.assertFalse(self.pending())
        self.assertEqual(self.time_of(self.out + '.verified'), 0)

    def test_check_only_compares(self):
        said = self.run_main('--check', same=True)
        self.assertTrue(said.startswith('ok unchanged '))
        self.assertNotIn("can't be built in", said)
        self.assertTrue(self.pending())
        self.assertEqual(self.time_of(self.out + '.verified'), 0)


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
