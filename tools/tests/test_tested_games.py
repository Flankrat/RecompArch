# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/tested_games.py: reading all-games pass results, the hand notes over them,
and the C++ table it writes (sorted by game ID, for the program's binary search).

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import csv
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import tested_games   # noqa: E402

FIELDS = ['Image', 'Id', 'Console', 'Title', 'Folder', 'Stage', 'Frames', 'Kind', 'What', 'Lr', 'Caller',
          'Report', 'Minutes']


def write_csv(path, rows):
    with open(path, 'w', encoding='utf-8-sig', newline='') as f:
        w = csv.DictWriter(f, FIELDS)
        w.writeheader()
        for r in rows:
            w.writerow({k: r.get(k, '') for k in FIELDS})


class TestedGamesTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def csv(self, name, rows):
        p = os.path.join(self.dir, name)
        write_csv(p, rows)
        return p

    def test_stages(self):
        # runs -> runs; a crash -> problem with a sentence players read; built-in games are left out
        p = self.csv('a.csv', [
            {'Id': 'GAAE01', 'Console': 'gc', 'Title': 'A', 'Stage': 'runs'},
            {'Id': 'GBBE01', 'Console': 'gc', 'Title': 'B', 'Stage': 'crash', 'What': 'host exception'},
            {'Id': 'GALE01', 'Console': 'gc', 'Title': 'Melee', 'Stage': 'built-in (skipped)'},
        ])
        g = tested_games.from_pass([p])
        self.assertEqual(g['GAAE01']['status'], 'runs')
        self.assertEqual(g['GBBE01']['status'], 'problem')
        self.assertEqual(g['GBBE01']['note'], 'It crashed in our test.')
        self.assertNotIn('GALE01', g)

    def test_two_discs_worse_wins(self):
        # the two discs of one game: the worse result is the game's, whichever comes first
        p = self.csv('a.csv', [
            {'Id': 'GTTE01', 'Stage': 'hang'},
            {'Id': 'GTTE01', 'Stage': 'runs'},
        ])
        self.assertEqual(tested_games.from_pass([p])['GTTE01']['status'], 'problem')

    def test_later_pass_wins(self):
        # the same disc in two passes: the later file's result
        a = self.csv('a.csv', [{'Id': 'GCCE01', 'Stage': 'crash'}])
        b = self.csv('b.csv', [{'Id': 'GCCE01', 'Stage': 'runs'}])
        self.assertEqual(tested_games.from_pass([a, b])['GCCE01']['status'], 'runs')

    def test_notes_win(self):
        # a hand note (a game fixed since the pass) over the pass's result, and a game the
        # pass doesn't have at all
        p = self.csv('a.csv', [{'Id': 'GDDE01', 'Console': 'gc', 'Title': 'D', 'Stage': 'crash'}])
        g = tested_games.merge(tested_games.from_pass([p]), {
            'GDDE01': {'status': 'runs', 'note': 'Fixed.'},
            'GEEE01': {'status': 'plays', 'title': 'E', 'console': 'gc'},
        })
        self.assertEqual((g['GDDE01']['status'], g['GDDE01']['note']), ('runs', 'Fixed.'))
        self.assertEqual(g['GEEE01']['status'], 'plays')

    def test_bad_status(self):
        with self.assertRaises(SystemExit):
            tested_games.merge({}, {'GFFE01': {'status': 'maybe'}})

    def test_inc_sorted_and_escaped(self):
        # sorted by ID as the program's lower_bound needs; quotes and backslashes escaped
        g = {'GZZE01': {'status': 'runs', 'title': 'Z', 'note': '', 'console': 'gc'},
             'GAAE01': {'status': 'problem', 'title': 'A "quoted" \\ one', 'note': 'x', 'console': 'gc'}}
        inc = tested_games.render_inc(g)
        rows = [l for l in inc.splitlines() if l.startswith('{')]
        self.assertTrue(rows[0].startswith('{ "GAAE01", TestedStatus::Problem, "A \\"quoted\\" \\\\ one"'))
        self.assertTrue(rows[1].startswith('{ "GZZE01", TestedStatus::Runs'))


if __name__ == '__main__':
    unittest.main()
