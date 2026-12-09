"""Tests for the SDK masters (recipes/sdk_masters/*.txt: one game per SDK build with its SDK
addresses, tools/sdk_find.py load_masters) that need no game files, so they run in CI:

- every master names its game, build and console, and its game is a recipe here;
- the reference pack (tools/data/sdk_refs.json, tools/ref_pack.py) has an entry for every
  master with exactly the master's SDK addresses: a master changed without running
  tools/ref_pack.py again fails here (the pack once missed WPADControlLed for Brawl and Zero
  Gravity, Dec 9 2026);
- where a recipe's game_addrs.txt and its game's master both list a name, they agree
  (tools/recipe_guard.py's MASTER check; the guard's other checks need the releases installed).

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import sys
import unittest

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, TOOLS)
import sdk_find                                 # noqa: E402
from recipes import recipe_dirs                 # noqa: E402


class SdkMasters(unittest.TestCase):
    def setUp(self):
        self.masters = sdk_find.load_masters()

    def test_masters_are_complete(self):
        self.assertTrue(self.masters, 'no SDK masters in recipes/sdk_masters/')
        recipes = recipe_dirs()
        labels = [m['label'] for m in self.masters]
        self.assertEqual(len(labels), len(set(labels)), 'two masters stand for the same game')
        for m in self.masters:
            name = os.path.basename(m['path'])
            self.assertIn(m['label'], recipes, f'{name}: @from names no recipe')
            self.assertTrue(m['build'], f'{name}: no @build line')
            self.assertIn(m['console'], ('gc', 'wii'), f'{name}: @console')
            self.assertIn('OSSaveContext', m['addrs'], f'{name}: no OSSaveContext')
            for n, (kind, _) in m['addrs'].items():
                # (only what the search looks for: a game-specific name belongs in the recipe)
                sdk = (kind == 'func' and n.startswith(sdk_find.SDK_PREFIXES)) or n == 'OSExceptionTable'
                self.assertTrue(sdk, f'{name}: {n} is not an SDK name')

    def test_pack_matches_masters(self):
        pack = sdk_find.load_pack()
        for m in self.masters:
            entry = pack.get(m['label'])
            self.assertIsNotNone(entry, f'the reference pack has no {m["label"]}: run tools/ref_pack.py')
            self.assertEqual(sdk_find.pack_addrs(entry), m['addrs'],
                             f'the reference pack\'s {m["label"]} differs from its master: run tools/ref_pack.py')
            self.assertEqual(entry.get('game_id'), m['game_id'])
        extra = set(pack) - {m['label'] for m in self.masters}
        self.assertFalse(extra, f'the reference pack has entries without a master: {sorted(extra)}')

    def test_recipes_agree_with_masters(self):
        recipes = recipe_dirs()
        for m in self.masters:
            listed = sdk_find.recipe_addrs(recipes[m['label']])
            for n, (kind, addr) in m['addrs'].items():
                if n in listed:
                    self.assertEqual(listed[n], (kind, addr),
                                     f'{m["label"]}: game_addrs.txt and {os.path.basename(m["path"])} disagree on {n}')


if __name__ == '__main__':
    unittest.main()
