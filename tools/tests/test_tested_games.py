# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/tested_games.py: reading all-games pass results, the hand notes over them,
and the C++ table it writes (sorted by game ID, for the program's binary search).

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import contextlib
import csv
import io
import json
import os
import sys
import tempfile
import unittest
from unittest import mock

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
        tested, rec = tested_games.pass_results([p], {'G8ME01'})
        self.assertEqual(tested, {})
        self.assertEqual(set(rec), {'GALE01', 'RSBE01', 'G8ME01'})
        d = tested_games.differences(tested, rec, None, {}, {})
        self.assertEqual(sorted((x[1], x[5]) for x in d), [('G8ME01', True), ('RSBE01', True)])

    def test_recipe_games_later_file_wins(self):
        # like the other games, whichever kind of row a file has; in one file the worse disc wins
        crash = self.csv('crash.csv', [{'Id': 'GALE01', 'Stage': 'built-in crash'}])
        runs = self.csv('runs.csv', [{'Id': 'GALE01', 'Stage': 'built-in runs'}])
        plain = self.csv('plain.csv', [{'Id': 'GALE01', 'Stage': 'crash'}])
        both = self.csv('both.csv', [{'Id': 'GALE01', 'Stage': 'built-in crash'},
                                     {'Id': 'GALE01', 'Stage': 'built-in runs'}])
        skipped = self.csv('skipped.csv', [{'Id': 'GALE01', 'Stage': 'built-in (skipped)'}])

        def got(*paths):
            discs, rec = tested_games.pass_results(paths, set())
            self.assertEqual(discs, {})
            return rec['GALE01']['status'], rec['GALE01']['stage']
        self.assertEqual(got(crash, runs), ('runs', 'runs'))
        self.assertEqual(got(runs, crash), ('problem', 'crash'))
        self.assertEqual(got(runs, plain), ('problem', 'It crashed in our test'))
        self.assertEqual(got(plain, runs), ('runs', 'runs'))
        self.assertEqual(got(runs, both), ('problem', 'crash'))
        self.assertEqual(got(crash, skipped), ('problem', 'crash'))   # (a skipped game has no new result)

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

    def test_consoles_list_round_trip(self):
        # sorted, and read back as written; a word it doesn't know is an error
        text = tested_games.render_consoles({'ps1': {'status': 'runs'}, 'md': {'status': 'problem'}})
        self.assertLess(text.index('"md"'), text.index('"ps1"'))
        p = os.path.join(self.dir, 'c.json')
        with open(p, 'w', encoding='utf-8') as f: f.write(text)
        self.assertEqual(tested_games.stored_consoles(p), {'md': 'problem', 'ps1': 'runs'})
        with open(p, 'w', encoding='utf-8') as f: f.write(text.replace('"runs"', '"maybe"'))
        with self.assertRaises(SystemExit):
            tested_games.stored_consoles(p)

    def test_stored_games_reads_inc(self):
        g = {'GAAE01': {'status': 'plays', 'title': 'A, B', 'note': '', 'console': 'gc'}}
        p = os.path.join(self.dir, 'g.inc')
        with open(p, 'w', encoding='utf-8') as f: f.write(tested_games.render_inc(g))
        self.assertEqual(tested_games.stored_games(p), {'GAAE01': 'plays'})

    def test_shipped_lists_parse(self):
        # the lists in the checkout read back (so the regression check sees every entry)
        with open(tested_games.INC, encoding='utf-8') as f: inc = f.read()
        self.assertEqual(len(tested_games.stored_games()), sum(1 for l in inc.splitlines() if l.startswith('{ "')))
        self.assertTrue(tested_games.stored_consoles())

    def test_parse_args(self):
        a = tested_games.parse_args(['a.csv', '--check', '--consoles', 'c.csv', 'd.csv'])
        self.assertEqual((a.passes, a.consoles, a.check, a.regressions), (['a.csv'], ['c.csv', 'd.csv'], True, False))


class MainTest(unittest.TestCase):
    """main() on made-up lists in a scratch folder: exit statuses, and what it writes."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        d = self.dir = self.tmp.name
        paths = {'ROOT': d, 'NOTES': os.path.join(d, 'notes.json'), 'INC': os.path.join(d, 'games.inc'),
                 'CONSOLES': os.path.join(d, 'consoles.json'), 'DOC': os.path.join(d, 'games.md'),
                 'TITLES': os.path.join(d, 'none.txt')}
        p = mock.patch.multiple(tested_games, **paths)
        p.start()
        self.addCleanup(p.stop)
        self.write('recipes/gc/r/recipe.json', '{ "releases": [ { "game_id": "GRRE01" } ] }')
        self.write('notes.json', json.dumps({
            'leave_out': ['GXXE01'],
            'games': {'GPPE01': {'status': 'plays', 'title': 'P', 'console': 'gc'}}}))
        # listed: A and B run, C is a problem, P was played (by hand); two consoles run
        self.good = {'GAAE01': 'runs', 'GBBE01': 'runs', 'GCCE01': 'crash'}
        self.assertEqual(self.main(self.passes('first.csv', self.good), '--consoles',
                                   self.consoles('first_c.csv', {'md': 'runs', 'nes': 'runs'}))[0], 0)
        self.before = self.files()

    def write(self, name, text):
        p = os.path.join(self.dir, *name.split('/'))
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, 'w', encoding='utf-8', newline='') as f: f.write(text)
        return p

    def passes(self, name, stages):
        p = os.path.join(self.dir, name)
        write_csv(p, [{'Id': k, 'Console': 'gc', 'Title': k, 'Stage': s} for k, s in stages.items()])
        return p

    def consoles(self, name, stages):
        return self.write(name, 'Console,Stage\n' + ''.join(f'{k},{s}\n' for k, s in stages.items()))

    def files(self):
        out = {}
        for p in (tested_games.INC, tested_games.CONSOLES, tested_games.DOC):
            with open(p, encoding='utf-8') as f: out[p] = f.read()
        return out

    def main(self, *argv):
        """(exit status, what it printed)"""
        out = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
            try:
                code = tested_games.main(list(argv))
            except SystemExit as e:
                code = e.code
        return code, out.getvalue()

    def refused(self, code, *argv, says=''):
        """main() ends with this status, says so, and wrote nothing."""
        got, out = self.main(*argv)
        self.assertEqual(got, code, out)
        self.assertIn(says, out)
        self.assertEqual(self.files(), self.before)
        return out

    def test_fine(self):
        p, c = self.passes('p.csv', self.good), self.consoles('c.csv', {'md': 'runs', 'nes': 'runs'})
        for mode in ('--regressions', '--check'):
            out = self.refused(0, p, '--consoles', c, mode, says='0 regressed')
            self.assertIn('no result for 1 of 4 listed games, 1 of them noted by hand', out)
        self.refused(0, p, '--consoles', c)   # (a write that changes nothing)

    def test_regressed(self):
        p = self.passes('p.csv', {**self.good, 'GAAE01': 'crash'})
        self.refused(1, p, '--regressions', says='REGRESSED game GAAE01')
        self.refused(1, p, '--check', says='REGRESSED game GAAE01')
        c = self.consoles('c.csv', {'md': 'crash', 'nes': 'runs'})
        self.refused(1, '--consoles', c, '--regressions', says='REGRESSED console md')
        # a recipe game's, and a game's that has a hand note: the files would stay the same, so only
        # the regression itself can make --check fail
        for gid, stage in (('GRRE01', 'hang'), ('GPPE01', 'crash')):
            p = self.passes('r.csv', {**self.good, gid: stage})
            for mode in ('--regressions', '--check'):
                self.assertNotIn('out of date', self.refused(1, p, mode, says=f'game {gid}'))

    def test_regression_stays_until_accepted(self):
        p = self.passes('p.csv', {**self.good, 'GAAE01': 'crash', 'GBBE01': 'hang'})
        self.refused(1, p, says='nothing written')
        self.refused(1, p, '--accept', 'GAAE01', says='GBBE01')          # each one by its name
        self.refused(2, p, '--accept', 'GCCE01', says='not among the regressions')
        self.refused(1, p, '--regressions', says='2 regressed')          # the signal is still there
        code, out = self.main(p, '--accept', 'GAAE01', '--accept', 'GBBE01')
        self.assertEqual(code, 0, out)
        self.assertEqual(tested_games.stored_games()['GAAE01'], 'problem')
        c = self.consoles('c.csv', {'md': 'runs', 'nes': 'hang'})
        self.assertEqual(self.main('--consoles', c)[0], 1)
        self.assertEqual(self.main('--consoles', c, '--accept', 'nes')[0], 0)
        self.assertEqual(tested_games.stored_consoles(), {'md': 'runs', 'nes': 'problem'})

    def test_played_never_becomes_runs_by_itself(self):
        # the hand note of a played game is gone and the pass says "runs": the tests agree, but the
        # list would get worse
        self.write('notes.json', '{ "games": {} }')
        p = self.passes('p.csv', {**self.good, 'GPPE01': 'runs'})
        self.refused(0, p, '--regressions')
        self.refused(1, p, says='GPPE01')
        self.assertEqual(self.main(p, '--accept', 'GPPE01')[0], 0)

    def test_nothing_tested_is_an_error(self):
        files = {
            'empty': self.write('empty.csv', ''),
            'header': self.passes('header.csv', {}),
            'skipped': self.passes('skipped.csv', {'GAAE01': 'built-in (skipped)'}),
            'columns': self.write('columns.csv', 'A,B\n1,2\n'),
            'cut off': self.write('cut.csv', 'Id,Console,Title,Stage\nGAAE01,gc,A,runs\nGBBE01,gc'),
            'open quote': self.write('quote.csv', 'Id,Stage\nGAAE01,runs\nGBBE01,"ru'),
            'no stage': self.passes('stage.csv', {**self.good, 'GAAE01': ''}),
            'missing': os.path.join(self.dir, 'missing.csv'),
        }
        good = self.passes('p.csv', self.good)
        for name, p in files.items():
            with self.subTest(name):
                for flags in (['--regressions'], ['--regressions', '--partial'], ['--check'], [], ['--allow-drop']):
                    self.refused(2, p, *flags, says='incomplete results')
                self.refused(2, good, p, '--regressions', says='incomplete results')   # beside a good one
        for p in (self.write('ce.csv', ''), self.consoles('ch.csv', {})):
            for flags in (['--regressions'], ['--check'], [], ['--allow-drop']):
                self.refused(2, '--consoles', p, *flags, says='incomplete results')

    def test_pass_results_after_consoles(self):
        # --consoles takes every file after it: a pass there must not be read as console results
        # (its games would never be compared, and a "gc" row written)
        c = self.consoles('c.csv', {'md': 'runs', 'nes': 'runs'})
        p = self.passes('p.csv', {**self.good, 'GAAE01': 'crash'})
        small = self.write('small.csv', 'id,Console,Stage\nGAAE01,gc,crash\n')
        for bad in (p, small):
            for flags in (['--regressions'], ['--regressions', '--partial'], ['--check'], [], ['--allow-drop']):
                self.refused(2, '--consoles', c, bad, *flags, says='give them before --consoles')
        self.refused(2, c, '--regressions', says='no column "Id"')          # and the other way round
        self.refused(1, p, '--consoles', c, '--regressions', says='REGRESSED game GAAE01')
        usage = self.main('--help')[1].split('Writes the')[0]
        self.assertLess(usage.index('PASS_RESULTS.csv'), usage.index('--consoles'))

    def test_recipe_games_without_a_result(self):
        # named, but the exit status stays: an all-games pass never tests them
        self.write('recipes/wii/lost/recipe.json', '{ "game_id": "RLLE01" }')
        self.write('recipes/x360/other/recipe.json', '{ "game_id": "XXXUSA" }')   # (not in these tests at all)
        p = self.passes('p.csv', {**self.good, 'GRRE01': 'built-in runs'})
        out = self.refused(0, p, '--regressions', says='no result for 1 games with a recipe: wii/lost\n')
        self.assertNotIn('GRRE01', out)
        p = self.passes('q.csv', {**self.good, 'GRRE01': 'built-in (skipped)'})
        self.refused(0, p, '--regressions', says='no result for 2 games with a recipe: gc/r, wii/lost\n')
        p = self.passes('r.csv', {**self.good, 'GRRE01': 'built-in runs', 'RLLE01': 'built-in runs'})
        self.assertNotIn('with a recipe', self.refused(0, p, '--regressions'))

    def test_listed_game_that_has_a_recipe_now(self):
        # its result counts, whichever kind of row it has: it isn't called "not tested", and it may
        # leave the list without --allow-drop
        self.write('recipes/gc/new/recipe.json', '{ "game_id": "GAAE01" }')
        for stage in ('runs', 'built-in runs'):
            p = self.passes('p.csv', {**self.good, 'GAAE01': stage})
            self.assertNotIn('not tested', self.refused(0, p, '--regressions'))
        self.refused(1, self.passes('c.csv', {**self.good, 'GAAE01': 'built-in crash'}), '--regressions',
                     says='recipe game GAAE01')
        self.assertEqual(self.main(p)[0], 0)
        self.assertNotIn('GAAE01', tested_games.stored_games())

    def test_partial(self):
        p = self.passes('p.csv', {'GAAE01': 'runs'})
        out = self.refused(2, p, '--regressions', says='no result for 3 of 4 listed games, 1 of them noted by hand')
        self.assertIn('not tested: GBBE01, GCCE01', out)
        self.refused(0, p, '--regressions', '--partial', says='no result for 3 of 4')
        self.refused(2, p, '--check')
        c = self.consoles('c.csv', {'md': 'runs'})
        self.refused(2, '--consoles', c, '--regressions', says='not tested: nes')
        self.refused(0, '--consoles', c, '--regressions', '--partial')
        # a regression among a few games is one all the same
        self.refused(1, self.passes('q.csv', {'GAAE01': 'crash'}), '--regressions', '--partial')

    def test_never_shorter_by_accident(self):
        p, c = self.passes('p.csv', {'GAAE01': 'runs'}), self.consoles('c.csv', {'md': 'runs'})
        self.refused(2, p, says='would disappear')
        self.refused(2, '--consoles', c, says='would disappear')
        self.assertEqual(self.main(p, '--consoles', c, '--allow-drop')[0], 0)
        self.assertEqual(tested_games.stored_games(), {'GAAE01': 'runs', 'GPPE01': 'plays'})
        self.assertEqual(tested_games.stored_consoles(), {'md': 'runs'})

    def test_wrong_command_line(self):
        p = self.passes('p.csv', {**self.good, 'GDDE01': 'runs'})   # (a write would change the list)
        for flags in (['--regression'], ['--chek'], ['--consoles'], ['--partial'], ['--check', '--partial'],
                      ['--check', '--regressions'], ['--check', '--accept', 'GAAE01'],
                      ['--regressions', '--allow-drop']):
            with self.subTest(flags):
                self.refused(2, p, *flags)
        self.refused(2)
        self.refused(0, '--help', says='Exit status')

    def test_check_out_of_date(self):
        p = self.passes('p.csv', {**self.good, 'GDDE01': 'runs'})
        self.refused(1, p, '--check', says='out of date: games.inc')
        self.refused(0, p, '--regressions', says='CHANGED   game GDDE01')
        self.assertEqual(self.main(p)[0], 0)
        self.assertEqual(self.main(p, '--check')[0], 0)

    def test_left_out_and_recipe_games_not_listed(self):
        p = self.passes('p.csv', {**self.good, 'GXXE01': 'runs', 'GRRE01': 'runs', 'GQQE01': 'built-in runs'})
        out = self.refused(0, p)
        self.assertNotIn('GXXE01', out)

    def test_nothing_to_compare_with(self):
        os.remove(tested_games.INC)
        self.assertEqual(self.main(self.passes('p.csv', self.good), '--regressions')[0], 2)


if __name__ == '__main__':
    unittest.main()
