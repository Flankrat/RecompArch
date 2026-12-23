# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for cores/xbox/generate.py (xboxrecomp's pipeline for an original Xbox game): every step
is told to read and write inside the game's own build folder, never the toolkit's own
tools/*/output/ folders (a packaged build kit stays read-only). The steps themselves are not run.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import importlib.util
import json
import os
import shutil
import sys
import tempfile
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
_spec = importlib.util.spec_from_file_location('xbox_generate', os.path.join(ROOT, 'cores', 'xbox', 'generate.py'))
generate = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(generate)


class PipelineFoldersTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.toolkit = os.path.join(self.dir, 'toolkit')
        os.makedirs(os.path.join(self.toolkit, 'tools', 'recomp'))
        self.xbe = os.path.join(self.dir, 'default.xbe')
        with open(self.xbe, 'wb') as f:
            f.write(b'XBEH')
        self.out_root = os.path.join(self.dir, 'out')
        self.steps = []

    def run_generate(self, extra=()):
        with mock.patch.object(generate, 'run', side_effect=lambda toolkit, args: self.steps.append(args)), \
                mock.patch.object(sys, 'argv', ['generate.py', 'sonicriders', '--toolkit', self.toolkit,
                                                '--xbe', self.xbe, '--out-root', self.out_root, *extra]):
            generate.main()

    def test_every_step_writes_into_the_games_folder(self):
        self.run_generate()
        pipe = os.path.join(self.out_root, 'sonicriders', 'pipeline')
        names = [s[0] for s in self.steps]
        self.assertEqual(names, ['tools.xbe_parser', 'tools.disasm', 'tools.abi_analysis', 'tools.recomp'])
        by = {s[0]: s for s in self.steps}
        self.assertEqual(by['tools.disasm'][by['tools.disasm'].index('-o') + 1], os.path.join(pipe, 'disasm'))
        self.assertEqual(by['tools.abi_analysis'][by['tools.abi_analysis'].index('--output-dir') + 1],
                         os.path.join(pipe, 'abi_analysis'))
        self.assertEqual(by['tools.recomp'][by['tools.recomp'].index('-o') + 1], os.path.join(pipe, 'recomp'))
        # and they read each other's files from there, not from <toolkit>/tools/<step>/output
        for flag, step in (('--disasm-dir', 'tools.abi_analysis'), ('--identified', 'tools.abi_analysis'),
                           ('--disasm-dir', 'tools.recomp'), ('--identified', 'tools.recomp'), ('--abi-dir', 'tools.recomp')):
            value = by[step][by[step].index(flag) + 1]
            self.assertTrue(value.startswith(pipe), f'{step} {flag} {value}')
        for step in self.steps:
            for arg in step:
                self.assertNotIn(os.path.join(self.toolkit, 'tools'), arg)

    def test_the_indirect_call_merge_uses_the_games_own_function_list(self):
        with open(os.path.join(os.path.dirname(self.xbe), 'icall_targets.dump'), 'w') as f:
            f.write('{}')
        self.run_generate()
        merge = self.steps[0]
        self.assertEqual(merge[0], 'tools.recomp.icall_feedback')
        self.assertEqual(merge[merge.index('--functions') + 1],
                         os.path.join(self.out_root, 'sonicriders', 'pipeline', 'disasm', 'functions.json'))

    def test_new_targets_of_the_recipe_reach_a_game_built_before(self):
        db = os.path.join(self.out_root, 'sonicriders', 'icall_targets.json')
        os.makedirs(os.path.dirname(db))
        with open(os.path.join(ROOT, 'recipes', 'xbox', 'sonicriders', 'icall_targets.json'), encoding='utf-8') as f:
            recipe = json.load(f)
        # an earlier build's database: one target of its own, and one the recipe has too, seen in another way
        own = {'start': '0x00012340', 'flags': 1, 'seen': 'resolved', 'source': 'icall-feedback'}
        both = dict(recipe[5], flags=3, seen='both')
        with open(db, 'w', encoding='utf-8') as f:
            json.dump([own, both], f)
        self.run_generate()
        with open(db, encoding='utf-8') as f:
            after = json.load(f)
        self.assertEqual({e['start'] for e in after}, {e['start'] for e in recipe} | {own['start']})
        self.assertEqual(len(after), len(recipe) + 1)
        self.assertIn(own, after)
        self.assertIn(both, after)
        with open(db, 'rb') as f:
            first = f.read()
        self.run_generate()
        with open(db, 'rb') as f:
            self.assertEqual(f.read(), first)

    def test_the_title_screens_steps_are_known(self):
        # Sonic Riders (USA): the title screen's steps in the table at 0x0007F720 (the recompiler finds the tenth,
        # 0x0007F61F, itself). Without 0x0007F2F3 the picture stayed black when nobody pressed anything.
        with open(os.path.join(ROOT, 'recipes', 'xbox', 'sonicriders', 'icall_targets.json'), encoding='utf-8') as f:
            known = {int(e['start'], 16) for e in json.load(f)}
        for step in (0x7F09A, 0x7F0DD, 0x7F116, 0x7F127, 0x7F1FC, 0x7F240, 0x7F1BB, 0x7F2A3, 0x7F2F3):
            self.assertIn(step, known)

    def test_every_tracks_program_is_known(self):
        # The game's table at 0x00211950 names one function for each track. 0x00114340 is Green Cave's: without it
        # only rider, rings and items showed, on blue.
        with open(os.path.join(ROOT, 'recipes', 'xbox', 'sonicriders', 'icall_targets.json'), encoding='utf-8') as f:
            known = {int(e['start'], 16) for e in json.load(f)}
        self.assertIn(0x114340, known)
        self.assertIn(0x116CF0, known)

    def test_none_of_the_recipes_targets_is_lost(self):
        # All 20 added for the title and Green Cave, each by name, and the count: the 372 the recipe had before plus those 20.
        # 17 are the title task's switch cases that its three jump tables point at (0x0007DB83 to 0x0007F2F3); 0x00114340
        # and 0x00116CF0 are in the tracks' table at 0x00211950; 0x00028820 is a title function that stands in the game's data.
        with open(os.path.join(ROOT, 'recipes', 'xbox', 'sonicriders', 'icall_targets.json'), encoding='utf-8') as f:
            recipe = json.load(f)
        known = {int(e['start'], 16) for e in recipe}
        added = (0x28820, 0x7DB83, 0x7DC76, 0x7E4C7, 0x7E743, 0x7EBCD, 0x7EBDE, 0x7EBEF, 0x7EC00, 0x7EF4B,
                 0x7F0DD, 0x7F116, 0x7F127, 0x7F1BB, 0x7F1FC, 0x7F240, 0x7F2A3, 0x7F2F3, 0x114340, 0x116CF0)
        self.assertEqual(len(added), 20)
        for a in added:
            self.assertIn(a, known, '0x%08X' % a)
        self.assertEqual(len(known), len(recipe))  # no address twice
        self.assertGreaterEqual(len(known), 392)


class RecipeTargetsMergeTest(unittest.TestCase):
    """add_recipe_targets on its own: the game's database is never left cut off or empty, and it reads
    the entries the toolkit's readers accept."""

    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.db = os.path.join(self.dir, 'icall_targets.json')
        self.seed = os.path.join(self.dir, 'recipe.json')

    def write(self, path, data):
        with open(path, 'w', encoding='utf-8') as f:
            f.write(data if isinstance(data, str) else json.dumps(data))

    def read_bytes(self):
        with open(self.db, 'rb') as f:
            return f.read()

    def test_a_failure_while_writing_leaves_the_database_whole(self):
        self.write(self.db, [{'start': '0x00012340', 'flags': 1}])
        self.write(self.seed, [{'start': '0x00056780', 'flags': 2}])
        before = self.read_bytes()
        with mock.patch.object(generate.os, 'replace', side_effect=OSError('stopped')):
            with self.assertRaises(OSError):
                generate.add_recipe_targets(self.db, self.seed)
        self.assertEqual(self.read_bytes(), before)
        with mock.patch.object(generate.json, 'dumps', side_effect=OSError('disk full')):
            with self.assertRaises(OSError):
                generate.add_recipe_targets(self.db, self.seed)
        self.assertEqual(self.read_bytes(), before)
        # and when nothing goes wrong the new target is there and no .tmp is left
        self.assertEqual(generate.add_recipe_targets(self.db, self.seed), 1)
        self.assertFalse(os.path.exists(self.db + '.tmp'))

    def test_a_database_that_is_not_a_list_is_left_as_it_is(self):
        self.write(self.db, '{}')
        self.write(self.seed, [{'start': '0x00056780', 'flags': 2}])
        with self.assertRaises(SystemExit):
            generate.add_recipe_targets(self.db, self.seed)
        self.assertEqual(self.read_bytes(), b'{}')

    def test_plain_numbers_and_entries_without_start_as_the_toolkit_reads_them(self):
        # icall_feedback.load_db and disasm's seed loader take a plain number as an address and skip what has no "start"
        odd = {'note': 'no address'}
        self.write(self.db, [0x56780, odd, {'start': '0x00012340', 'flags': 1}])
        self.write(self.seed, [{'start': '0x00056780', 'flags': 2}, {'flags': 2}, 0x9ABC0,
                               {'start': '0x000ABCD0', 'flags': 2}, {'start': '0x000abcd0', 'flags': 2}])
        self.assertEqual(generate.add_recipe_targets(self.db, self.seed), 2)
        with open(self.db, encoding='utf-8') as f:
            after = json.load(f)
        self.assertEqual(after, [{'start': '0x00012340', 'flags': 1}, 0x56780, 0x9ABC0,
                                 {'start': '0x000ABCD0', 'flags': 2}, odd])


if __name__ == '__main__':
    unittest.main()
