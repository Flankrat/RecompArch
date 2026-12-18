# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests for the games' program names (Dec 2026: BlackKnightRecomp became RecompArch_BlackKnight,
and so on for every game): recipes.hub_folder, new_game.app_name, and every recipe's app_name
and old_app_names (each game keeps its folder in the hub through the rename, so a player's
installs, saves and settings in games/<folder>/ stay where they are).

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import json
import os
import re
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import recipes   # noqa: E402


class AppNameTest(unittest.TestCase):
    def test_hub_folder(self):
        self.assertEqual(recipes.hub_folder('RecompArch_BlackKnight'), 'BlackKnight')
        self.assertEqual(recipes.hub_folder('BlackKnightRecomp'), 'BlackKnight')   # a recipe of the older kind
        self.assertEqual(recipes.hub_folder('RecompArch_ChibiRobo_GGTE'), 'ChibiRobo_GGTE')
        self.assertEqual(recipes.hub_folder('Plain'), 'Plain')
        self.assertEqual(recipes.hub_folder('RecompArch_'), 'RecompArch_')   # (nothing after the start: kept)
        self.assertEqual(recipes.hub_folder('RecompArch'), 'RecompArch')

    def test_new_game_name(self):
        import new_game
        self.assertEqual(new_game.app_name('Sonic and the Black Knight'), 'RecompArch_SonicAndTheBlackKnight')
        self.assertEqual(new_game.app_name('Chibi-Robo!'), 'RecompArch_ChibiRobo')
        self.assertEqual(recipes.hub_folder(new_game.app_name('Chibi-Robo!')), 'ChibiRobo')

    def test_recipes(self):
        dirs = recipes.recipe_dirs()
        self.assertIn('blackknight', dirs)
        for game, d in dirs.items():
            with self.subTest(game=game):
                cfg = json.load(open(os.path.join(d, 'recipe.json'), encoding='utf-8'))
                app = cfg['app_name']
                # RecompArch's name first; letters, digits and _ only (cores/x360 and cores/xbox
                # need that, and it is the exe's and the data folder's name)
                self.assertTrue(app.startswith('RecompArch_'), app)
                self.assertRegex(app, r'^[A-Za-z][A-Za-z0-9_]*$')
                self.assertNotIn('BlackKnightRecomp', app)
                old = cfg.get('old_app_names', [])
                self.assertIsInstance(old, list)
                for o in old:
                    self.assertIsInstance(o, str)
                    self.assertNotEqual(o, app)
                    self.assertRegex(o, r'^[A-Za-z][A-Za-z0-9_]*$')
                    # the hub folder is the same under the old name and the new one
                    self.assertEqual(recipes.hub_folder(o), recipes.hub_folder(app))
        bk = json.load(open(os.path.join(dirs['blackknight'], 'recipe.json'), encoding='utf-8'))
        self.assertEqual(bk['app_name'], 'RecompArch_BlackKnight')
        self.assertEqual(bk['old_app_names'], ['BlackKnightRecomp'])

    def test_cmake_rule_matches(self):
        # CMakeLists.txt derives the same folder (the "RecompArch_(.+)" match, else "Recomp" cut)
        text = open(os.path.join(recipes.ROOT, 'CMakeLists.txt'), encoding='utf-8').read()
        self.assertIn('game_app MATCHES "^RecompArch_(.+)$"', text)
        self.assertTrue(re.search(r'REGEX REPLACE "Recomp\$" "" folder', text))


if __name__ == '__main__':
    unittest.main()
