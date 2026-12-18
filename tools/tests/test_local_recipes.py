# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests for experimental games' recipes made on a player's PC (tools/recipes.py
local_recipe_dirs, tools/new_game.py --local, tools/code_stamp.py): a made-up hub with one.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import importlib
import json
import os
import shutil
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import recipes   # noqa: E402


class LocalRecipeTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        # a hub's games/ with an experimental game (recipe made) and a game without one yet
        self.games = os.path.join(self.dir, 'games')
        self.recipe = os.path.join(self.games, 'ChibiRobo', 'recipe')
        os.makedirs(self.recipe)
        with open(os.path.join(self.recipe, 'recipe.json'), 'w', encoding='utf-8') as f:
            json.dump({'title': 'Chibi-Robo!', 'console': 'gc', 'core': 'core_gc_wii', 'app_name': 'ChibiRoboRecomp',
                       'short': 'xggte', 'experimental': True,
                       'releases': [{'game_id': 'GGTE01', 'name': 'USA', 'ns': 'ggte01'}]}, f)
        with open(os.path.join(self.recipe, 'game_addrs.txt'), 'w', encoding='utf-8') as f:
            f.write('OSReport func 80163E54\n')
        os.makedirs(os.path.join(self.games, 'Other', 'game', 'GXXE01'))
        os.environ['RECOMP_HUB_GAMES'] = self.games
        self.addCleanup(os.environ.pop, 'RECOMP_HUB_GAMES')
        importlib.reload(recipes)
        self.addCleanup(importlib.reload, recipes)

    def test_found_by_its_short_name(self):
        self.assertEqual(recipes.local_recipe_dirs(), {'xggte': self.recipe})
        self.assertEqual(recipes.recipe_dir('xggte'), self.recipe)
        self.assertTrue(recipes.is_local('xggte'))
        self.assertFalse(recipes.is_local('brawl'))

    def test_not_built_into_the_program(self):
        # all_games() is what CMake builds in: the checkout's recipes only
        self.assertNotIn('xggte', recipes.all_games())
        self.assertIn('brawl', recipes.all_games())

    def test_half_written_recipe_is_skipped(self):
        bad = os.path.join(self.games, 'Broken', 'recipe')
        os.makedirs(bad)
        with open(os.path.join(bad, 'recipe.json'), 'w', encoding='utf-8') as f:
            f.write('{"short": ')
        self.assertEqual(list(recipes.local_recipe_dirs()), ['xggte'])

    def test_stamp_follows_the_recipe(self):
        import code_stamp
        before = code_stamp.gen_part('xggte')
        with open(os.path.join(self.recipe, 'game_addrs.txt'), 'a', encoding='utf-8') as f:
            f.write('OSPanic func 80163F00\n')
        self.assertNotEqual(code_stamp.gen_part('xggte'), before)
        with self.assertRaises(KeyError):
            code_stamp.gen_part('nosuchgame')

    def test_new_game_local_recipe_json(self):
        import new_game
        cfg = json.loads(new_game.recipe_json('Chibi-Robo!', 'gc', 'ChibiRoboRecomp', 'GGTE01', None, 'xggte'))
        self.assertEqual(cfg['short'], 'xggte')
        self.assertTrue(cfg['experimental'])
        self.assertEqual(cfg['releases'][0]['game_id'], 'GGTE01')
        # a recipe for the repository has neither
        cfg = json.loads(new_game.recipe_json('Chibi-Robo!', 'gc', 'ChibiRoboRecomp', 'GGTE01', None))
        self.assertNotIn('short', cfg)
        self.assertNotIn('experimental', cfg)

    def test_new_game_local_analysis_is_its_own(self):
        # --local analyses main.dol without the build's function starts: into a folder of its
        # own, never the build's out/<ID>/functions.json (4x4 Evolution 2, Dec 14 2026)
        import new_game
        work = os.path.join('games', 'X', 'build')
        d = new_game.analysis_dir('GE4E7D', local=True, work=work)
        self.assertNotEqual(os.path.normpath(os.path.join(d, 'functions.json')),
                            os.path.normpath(os.path.join(work, 'out', 'GE4E7D', 'functions.json')))
        self.assertEqual(os.path.normpath(d), os.path.normpath(os.path.join(work, 'out', 'GE4E7D', 'new_game')))
        # a trial run (--recipe-dir) keeps its analysis in that folder; a repo recipe the repo's out/
        self.assertEqual(new_game.analysis_dir('GE4E7D', recipe_dir='r'), os.path.join('r', 'analysis'))
        self.assertIsNone(new_game.analysis_dir('GE4E7D'))


if __name__ == '__main__':
    unittest.main()
