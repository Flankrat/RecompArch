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

    # ---- the regression check: a new result against the status the program lists

    def test_game_regressed_and_changed(self):
        # listed runs, now crashes: REGRESSED; listed problem, now runs: changed, not regressed;
        # listed plays, runs in the short test: the same (it can't tell); a new disc: changed
        p = self.csv('a.csv', [
            {'Id': 'GAAE01', 'Title': 'A', 'Stage': 'crash'},
            {'Id': 'GBBE01', 'Title': 'B', 'Stage': 'runs'},
            {'Id': 'GCCE01', 'Title': 'C', 'Stage': 'runs'},
            {'Id': 'GDDE01', 'Title': 'D', 'Stage': 'runs'},
        ])
        listed = {'GAAE01': 'runs', 'GBBE01': 'problem', 'GCCE01': 'plays'}
        d = tested_games.differences(tested_games.from_pass([p]), {}, None, listed, {})
        got = {x[1]: (x[3], x[4], x[5]) for x in d}
        self.assertEqual(got['GAAE01'], ('runs', 'problem', True))
        self.assertEqual(got['GBBE01'], ('problem', 'runs', False))
        self.assertNotIn('GCCE01', got)
        self.assertEqual(got['GDDE01'], ('not listed', 'runs', False))
        self.assertEqual(d[0][1], 'GAAE01')   # regressions first

    def test_recipe_games_compared_never_listed(self):
        # "built-in runs" agrees with Functional; "built-in crash" regressed; skipped: not tested;
        # a pass row of a game that has a recipe now moves to the recipe games
        p = self.csv('a.csv', [
            {'Id': 'GALE01', 'Title': 'Melee', 'Stage': 'built-in runs'},
            {'Id': 'RSBE01', 'Title': 'Brawl', 'Stage': 'built-in crash'},
            {'Id': 'GMSE01', 'Title': 'Sunshine', 'Stage': 'built-in (skipped)'},
            {'Id': 'G8ME01', 'Title': 'TTYD', 'Stage': 'hang'},
        ])
        rec = tested_games.recipe_results([p])
        self.assertEqual(set(rec), {'GALE01', 'RSBE01'})
        tested, rec = tested_games.split_recipes(tested_games.from_pass([p]), rec, {'G8ME01'})
        self.assertEqual(tested, {})
        d = tested_games.differences(tested, rec, None, {}, {})
        self.assertEqual(sorted((x[1], x[5]) for x in d), [('G8ME01', True), ('RSBE01', True)])

    def test_recipe_ids_from_recipes(self):
        # the checkout's own recipes are read: Black Knight's release is one of them
        self.assertIn('RENE8P', tested_games.recipe_ids())

    def write_consoles(self, name, rows):
        p = os.path.join(self.dir, name)
        with open(p, 'w', encoding='utf-8', newline='') as f:
            w = csv.writer(f)
            w.writerow(['Console', 'Stage', 'Note'])
            w.writerows(rows)
        return p

    def test_consoles(self):
        # in one file the worse row wins, a later file wins; notes win over both
        a = self.write_consoles('a.csv', [('md', 'runs', ''), ('md', 'crash', 'x'), ('nes', 'runs', '')])
        b = self.write_consoles('b.csv', [('nes', 'plays', '')])
        c = tested_games.from_consoles([a, b])
        self.assertEqual((c['md']['status'], c['nes']['status']), ('problem', 'plays'))
        m = tested_games.merge_consoles(c, {'md': {'status': 'runs'}, '_x': {}})
        self.assertEqual(m['md']['status'], 'runs')
        with self.assertRaises(SystemExit):
            tested_games.merge_consoles({}, {'md': {'status': 'maybe'}})

    def test_console_regressed_and_missing(self):
        listed = {'md': 'runs', 'ps1': 'runs', 'nes': 'runs'}
        d = tested_games.differences({}, {}, {'md': {'status': 'problem'}, 'nes': {'status': 'runs'},
                                              'dc': {'status': 'runs'}}, {}, listed)
        got = {x[1]: (x[3], x[4], x[5]) for x in d}
        self.assertEqual(got['md'], ('runs', 'problem', True))
        self.assertEqual(got['dc'], ('not listed', 'runs', False))
        self.assertEqual(got['ps1'], ('runs', 'no result', False))
        self.assertNotIn('nes', got)

    def test_consoles_inc_round_trip(self):
        # sorted, an empty end row (the table is never empty), and read back as written
        inc = tested_games.render_consoles_inc({'ps1': {'status': 'runs'}, 'md': {'status': 'problem'}})
        rows = [l for l in inc.splitlines() if l.startswith('{')]
        self.assertEqual(rows, ['{ "md", TestedStatus::Problem },', '{ "ps1", TestedStatus::Runs },',
                                '{ "", TestedStatus::Problem },'])
        p = os.path.join(self.dir, 'c.inc')
        with open(p, 'w', encoding='utf-8') as f: f.write(inc)
        self.assertEqual(tested_games.stored_consoles(p), {'md': 'problem', 'ps1': 'runs'})
        empty = tested_games.render_consoles_inc({})
        self.assertEqual([l for l in empty.splitlines() if l.startswith('{')], ['{ "", TestedStatus::Problem },'])

    def test_stored_games_reads_inc(self):
        g = {'GAAE01': {'status': 'plays', 'title': 'A, B', 'note': '', 'console': 'gc'}}
        p = os.path.join(self.dir, 'g.inc')
        with open(p, 'w', encoding='utf-8') as f: f.write(tested_games.render_inc(g))
        self.assertEqual(tested_games.stored_games(p), {'GAAE01': 'plays'})

    def test_shipped_lists_parse(self):
        # the lists in the checkout read back (so the regression check sees every entry)
        with open(tested_games.INC, encoding='utf-8') as f: inc = f.read()
        self.assertEqual(len(tested_games.stored_games()), sum(1 for l in inc.splitlines() if l.startswith('{ "')))
        with open(tested_games.CONSOLES_INC, encoding='utf-8') as f: cinc = f.read()
        self.assertEqual(len(tested_games.stored_consoles()), sum(1 for l in cinc.splitlines() if l.startswith('{ "') and not l.startswith('{ ""')))

    def test_parse_args(self):
        self.assertEqual(tested_games.parse_args(['a.csv', '--check', '--consoles', 'c.csv', 'd.csv']),
                         (['a.csv'], ['c.csv', 'd.csv'], {'--check'}))


if __name__ == '__main__':
    unittest.main()
