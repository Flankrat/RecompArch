# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes the tested-games list the program ships with: what we saw of each GameCube / Wii disc
without a recipe that we tried (runtime/install/tested_games.inc, which the hub and the Android app
show next to such a game before it is built, and docs/tested-games.md), and keeps what our tests say
of each console as a whole (tools/data/tested_consoles.json, only for this comparison: the program
doesn't have it). Every time, it compares the new test results with the listed status and prints each
game or console whose result is different: a worse one is a regression.

  python tools/tested_games.py PASS_RESULTS.csv [...] [--consoles CONSOLES.csv ...]
                               [--accept ID ...] [--allow-drop]     write the files
  python tools/tested_games.py PASS_RESULTS.csv [...] --check       write nothing: are they current,
                                                                    and did anything regress?
  python tools/tested_games.py PASS_RESULTS.csv [...] --regressions [--partial]
                                                                    write nothing: only compare
                                                                    with the listed status
  python tools/tested_games.py --consoles CONSOLES.csv [...]        only the console list
  python tools/tested_games.py --help

Exit status: 0 fine; 1 something regressed, or (--check) a file is out of date; 2 the results are
incomplete or can't be read, or the command line is wrong: then nothing can be said about what is
missing. A listed game or console without a result is counted and named, and makes the results
incomplete unless it is in tools/data/tested_games.json (some discs there aren't part of a pass).
--partial says that only some games were meant to be tested. GameCube and Wii games with a recipe
that have no result are named too, but don't change the exit status: an all-games pass skips them,
and a master test run can be a short one. A file without a single result, or
with a broken row (a run that was cut off), is always an error.

Writing never loses anything silently. Only the lists whose results are given are written (the
games' list and docs/tested-games.md from passes, the console list from --consoles), each from the
given files alone, and nothing at all is written when
  - something regressed: the difference from the listed status is the signal, so the listed status
    stays until the game works again or --accept names it (its game or console ID, once for each);
  - a listed game or console would disappear, unless --allow-drop is given.

Games with a recipe now (recipes/*/*/recipe.json "game_id") are never listed, even from a pass
made before their recipe; tools/data/tested_games.json's "leave_out" IDs aren't either.

A pass's rows for games with a recipe ("built-in <stage>", e.g. from the master test) are only
compared: such a game is listed as Functional, so any result but "runs" is a regression. Rows
"built-in (skipped)" weren't tested and are left out.

CONSOLES.csv: every file after --consoles, so the pass results go before it (one among them is an
error). One row per console test (columns Console, Stage[, Note]): Console is the
program's console id (consoles.h / rom_games.h: "md", "ps1"), Stage "plays" (we played games on
it), "runs" (our homebrew gate passed: our own test programs and the homebrew run), or anything
else (a problem). For one console in several rows the worse wins. tools/data/tested_games.json's
"consoles" section wins over it. Without --consoles the console list stays as it is.

What the hub's Compatibility column says, for every console: plays is Functional, runs is
Experimental, just the word. A game nobody has tried is Experimental too, whatever its console's
result, so it never ranks above one that ran. There is no word yet for a problem: such a game is
listed as Experimental as well.

PASS_RESULTS.csv: the results of an all-games pass (each disc installed into a test hub and
built like the hub's "Try building it", then played for about 20 seconds pressing A: columns
Image, Id, Console, Title, Stage, What, ...). Several passes can be given (GameCube and Wii);
for a disc ID in more than one, the later file wins, and for one ID listed more than once in
a file (the discs of a two-disc game) the worse result wins.

tools/data/tested_games.json adds what a pass can't tell, and wins over it: games we have
played further ("plays"), games fixed since the last pass ("runs" again, with a note), and
problems found by hand. Each entry: "status" (plays / runs / problem), "title" (when the pass
doesn't have the game) and "note" (one sentence players read).

What each status means to players:
  plays    we played it (menus and some gameplay): the hub lists it as Functional
  runs     it built and started in our test (it showed frames and took button presses for
           20 seconds): nobody has played it further yet
  problem  something went wrong in our test: the note says what

Discs are matched by game ID only (the passes don't record revisions); games with a recipe
(built in) are never listed.
"""
import argparse
import csv
import json
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NOTES = os.path.join(ROOT, 'tools', 'data', 'tested_games.json')
INC = os.path.join(ROOT, 'runtime', 'install', 'tested_games.inc')
CONSOLES = os.path.join(ROOT, 'tools', 'data', 'tested_consoles.json')
DOC = os.path.join(ROOT, 'docs', 'tested-games.md')
# GameTDB's English titles, which the hub shows too (runtime/install/title_db.h)
TITLES = os.path.join(ROOT, 'data', 'titles', 'wiitdb-en.txt')

# worst last: of two discs of one game, the later status here wins
ORDER = ['plays', 'runs', 'problem']
# allgames_pass.ps1's stages and what players are told about them
STAGE_NOTES = {
    'crash': 'it crashed in our test',
    'fatal': 'it stopped with an error in our test',
    'hang': 'it stopped responding in our test',
    'no frames': 'it showed nothing in our test',
    'build failed': "its code didn't build in our test",
    'install failed': "it didn't install in our test",
    'recipe failed': "its code couldn't be worked out in our test",
}


def c_str(s):
    """s as a C++ string literal's contents."""
    return s.replace('\\', '\\\\').replace('"', '\\"')


def load_titles():
    """{game ID: title} from GameTDB's list ("ID = Title" lines)."""
    titles = {}
    if os.path.exists(TITLES):
        with open(TITLES, encoding='utf-8') as f:
            for line in f:
                gid, sep, title = line.partition(' = ')
                if sep and len(gid) == 6:
                    titles[gid] = title.strip()
    return titles


class Incomplete(Exception):
    """A results file that can't be relied on: missing, empty, cut off."""


def read_rows(path, key):
    """The rows of a results file (key: its first needed column, "Id" or "Console"; the other is
    "Stage"). Incomplete when the file can't be read, has no such columns or has a broken row."""
    rows = []
    try:
        with open(path, encoding='utf-8-sig', newline='') as f:
            reader = csv.DictReader(f, strict=True)
            for col in (key, 'Stage'):
                if col not in (reader.fieldnames or []):
                    raise Incomplete(f'{path}: no column "{col}"')
            # (a pass has Console and Stage too: read as console results, its games would be lost)
            if key == 'Console' and any(c.strip().lower() == 'id' for c in reader.fieldnames):
                raise Incomplete(f'{path}: these are pass results (column "Id"): give them before --consoles')
            for row in reader:
                # (None: the row has fewer fields than the first line, so it was cut off)
                if None in row.values() or (row[key].strip() and not row['Stage'].strip()):
                    raise Incomplete(f'{path}: line {reader.line_num} is broken: was the run cut off?')
                rows.append(row)
    except (OSError, UnicodeDecodeError, csv.Error) as e:
        raise Incomplete(f'{path}: {e}') from e
    return rows


def need_results(path, key):
    """Incomplete when a file has no result at all: that is a run that didn't test anything."""
    for row in read_rows(path, key):
        if row[key].strip() and not row['Stage'].strip().startswith('built-in ('):
            return
    raise Incomplete(f'{path}: no results in it')


def from_pass(paths):
    """{id: {"status", "title", "console", "note"}} from the pass result files."""
    games = {}
    for path in paths:
        seen = {}
        for row in read_rows(path, 'Id'):
            gid, stage = row['Id'].strip(), row['Stage'].strip()
            if not gid or stage.startswith('built-in'):
                continue   # (a game with a recipe: not this list's)
            if stage == 'runs':
                entry = {'status': 'runs', 'note': ''}
            else:
                what = STAGE_NOTES.get(stage, f'{stage} in our test')
                entry = {'status': 'problem', 'note': what[0].upper() + what[1:] + '.'}
            entry['title'] = row.get('Title', '').strip() or gid
            entry['console'] = row.get('Console', '').strip()
            old = seen.get(gid)
            if old and ORDER.index(old['status']) > ORDER.index(entry['status']):
                continue   # another disc of the game did worse
            seen[gid] = entry
        games.update(seen)
    return games


def status_of(stage):
    """A test's stage as a status: plays, runs, else problem."""
    return stage if stage in ('plays', 'runs') else 'problem'


def rank(status):
    """How bad a status is (ORDER: worst last)."""
    return ORDER.index(status)


def built_in_rows(path):
    """[(id, stage, title)] of a pass's games with a recipe, its rows "built-in <stage>"; stage ""
    for "built-in (skipped)", which wasn't tested."""
    out = []
    for row in read_rows(path, 'Id'):
        gid, stage = row['Id'].strip(), row['Stage'].strip()
        if gid and stage.startswith('built-in'):
            stage = stage[len('built-in'):].strip()
            out.append((gid, '' if stage.startswith('(') else stage, row.get('Title', '').strip() or gid))
    return out


def recipe_games(root=None):
    """{"<console>/<game>": its game IDs} of the recipes (recipes/*/*/recipe.json "game_id")."""
    games = {}
    base = os.path.join(root or ROOT, 'recipes')
    for dirpath, _, files in os.walk(base):
        if 'recipe.json' in files:
            with open(os.path.join(dirpath, 'recipe.json'), encoding='utf-8') as f:
                text = f.read()
            name = os.path.relpath(dirpath, base).replace(os.sep, '/')
            games[name] = set(re.findall(r'"game_id"\s*:\s*"([A-Z0-9]{6})"', text))
    return games


def recipe_ids(root=None):
    """The game IDs the recipes know: such games are never listed, even when a pass from before
    their recipe tested them as discs without one."""
    return set().union(*recipe_games(root).values())


def pass_results(paths, ids):
    """(discs, recipe games) of the passes: from_pass's entries, and {id: {"status", "title",
    "stage"}} of the games with a recipe (ids, or a "built-in" row in any of the files), which are
    only compared, never listed. For both a later file wins, and in one file the worse row does."""
    known = set(ids)
    for path in paths:
        known |= {gid for gid, _, _ in built_in_rows(path)}
    discs, recipes = {}, {}
    for path in paths:
        rows = [(gid, stage, title) for gid, stage, title in built_in_rows(path) if stage]
        for gid, e in from_pass([path]).items():
            if gid in known:   # (tested as a disc without a recipe, but it has one)
                rows.append((gid, e['note'].rstrip('.') or 'runs', e['title']))
            else:
                discs[gid] = e
        seen = {}
        for gid, stage, title in rows:
            entry = {'status': status_of(stage), 'title': title, 'stage': stage}
            if gid not in seen or rank(entry['status']) > rank(seen[gid]['status']):
                seen[gid] = entry
        recipes.update(seen)
    return discs, recipes


def from_consoles(paths):
    """{console id: {"status", "note"}} from CONSOLES.csv files (columns Console, Stage[, Note]):
    a later file wins, in one file the worse row of a console wins."""
    consoles = {}
    for path in paths:
        seen = {}
        for row in read_rows(path, 'Console'):
            cid, stage = row['Console'].strip(), row['Stage'].strip()
            if not cid:
                continue
            entry = {'status': status_of(stage), 'note': (row.get('Note') or '').strip()}
            if cid not in seen or rank(entry['status']) > rank(seen[cid]['status']):
                seen[cid] = entry
        consoles.update(seen)
    return consoles


def merge_consoles(consoles, notes):
    """The console results with tools/data/tested_games.json's "consoles" entries over them."""
    out = {k: dict(v) for k, v in consoles.items()}
    for cid, n in notes.items():
        if cid.startswith('_'):
            continue
        if n['status'] not in ORDER:
            sys.exit(f'{NOTES}: consoles: {cid}: status must be one of {", ".join(ORDER)}')
        out[cid] = {'status': n['status'], 'note': n.get('note', '')}
    return out


STATUS_WORDS = {'Plays': 'plays', 'Runs': 'runs', 'Problem': 'problem'}


def stored_games(path=None):
    """{id: status} of the list the program has now (tested_games.inc)."""
    path = path or INC
    if not os.path.exists(path):
        return {}
    pat = re.compile(r'^\{ "([^"]+)", TestedStatus::(\w+),')
    out = {}
    with open(path, encoding='utf-8') as f:
        for line in f:
            m = pat.match(line)
            if m: out[m.group(1)] = STATUS_WORDS[m.group(2)]
    return out


def stored_consoles(path=None):
    """{console id: status} of the console list (tools/data/tested_consoles.json)."""
    path = path or CONSOLES
    if not os.path.exists(path):
        return {}
    with open(path, encoding='utf-8') as f:
        out = json.load(f)['consoles']
    for cid, status in out.items():
        if status not in ORDER:
            sys.exit(f'{path}: {cid}: status must be one of {", ".join(ORDER)}')
    return out


def same(listed, tested):
    """Whether a test result agrees with a listed status: a short test can't tell "plays" from
    "runs", so a game listed as played that runs in the test agrees."""
    return listed == tested or (listed == 'plays' and tested == 'runs')


def differences(tested, recipes, consoles, listed_games, listed_consoles):
    """Each game or console whose new test result differs from what the program lists, as
    (kind, key, title, listed, tested, regressed) tuples, regressions first. tested: from_pass's
    results (before the hand notes); recipes: pass_results's (a recipe game is listed Functional,
    i.e. it is expected to run); consoles: from_consoles's (None: no console results given)."""
    out = []
    for gid, e in sorted(tested.items()):
        listed = listed_games.get(gid)
        if listed is None:
            out.append(('game', gid, e.get('title', gid), 'not listed', e['status'], False))
        elif not same(listed, e['status']):
            out.append(('game', gid, e.get('title', gid), listed, e['status'], e['status'] == 'problem'))
    for gid, e in sorted(recipes.items()):
        if e['status'] == 'problem':
            out.append(('recipe game', gid, e['title'], 'runs', f'problem ({e["stage"]})', True))
    for cid, e in sorted((consoles or {}).items()):
        listed = listed_consoles.get(cid)
        if listed is None:
            out.append(('console', cid, cid, 'not listed', e['status'], False))
        elif not same(listed, e['status']):
            out.append(('console', cid, cid, listed, e['status'], e['status'] == 'problem'))
    if consoles is not None:
        # a console listed as working whose test results are gone: it wasn't tested this time
        for cid, listed in sorted(listed_consoles.items()):
            if cid not in consoles:
                out.append(('console', cid, cid, listed, 'no result', False))
    out.sort(key=lambda d: not d[5])
    return out


def print_differences(diffs):
    """Prints differences(): REGRESSED for a worse result, CHANGED for any other."""
    for kind, key, title, listed, tested, regressed in diffs:
        name = key if title == key else f'{key} ({title})'
        print(f'{"REGRESSED" if regressed else "CHANGED  "} {kind} {name}: listed {listed}, test now {tested}')


def merge(games, notes):
    """The pass results with tools/data/tested_games.json's entries over them."""
    out = {k: dict(v) for k, v in games.items()}
    # the name players know (GameTDB's) over the disc header's ("AnimalCrossing")
    titles = load_titles()
    for gid, e in out.items():
        if gid in titles: e['title'] = titles[gid]
    for gid, n in notes.items():
        if gid.startswith('_'):
            continue
        if n['status'] not in ORDER:
            sys.exit(f'{NOTES}: {gid}: status must be one of {", ".join(ORDER)}')
        e = out.setdefault(gid, {'title': gid, 'console': ''})
        e['status'] = n['status']
        e['note'] = n.get('note', '')
        if n.get('title'): e['title'] = n['title']
        if n.get('console'): e['console'] = n['console']
    return out


def render_inc(games):
    lines = ['// Generated by tools/tested_games.py from the all-games pass results and',
             '// tools/data/tested_games.json: do not edit. The discs without a recipe we have tried',
             '// (runtime/install/tested_games.h). { game ID, status, title, note }']
    for gid in sorted(games):
        e = games[gid]
        status = {'plays': 'Plays', 'runs': 'Runs', 'problem': 'Problem'}[e['status']]
        lines.append(f'{{ "{gid}", TestedStatus::{status}, "{c_str(e["title"])}", "{c_str(e["note"])}" }},')
    return '\n'.join(lines) + '\n'


def render_doc(games):
    words = {'plays': 'Plays', 'runs': 'Runs', 'problem': 'Problem'}
    out = ['# Tested games', '',
           'GameCube and Wii discs without a recipe that we have tried, and what we saw. The hub',
           '(and the Android app) shows this next to such a game before you build it. Generated by',
           '`tools/tested_games.py` from the all-games pass and `tools/data/tested_games.json`.', '',
           '* **Plays**: we played it (menus and some gameplay). The hub lists it as *Functional*.',
           '* **Runs**: it built and started in our test (it showed frames and took button presses',
           '  for about 20 seconds). Nobody has played it further yet.',
           '* **Problem**: something went wrong in our test (the note says what).', '',
           'Discs are matched by game ID. A game not listed here has not been tried.', '']
    for console, name in (('gc', 'GameCube'), ('wii', 'Wii')):
        rows = sorted((e['title'].lower(), gid) for gid, e in games.items() if e['console'] == console)
        if not rows:
            continue
        out += [f'## {name}', '', '| Game | ID | Status | Note |', '|---|---|---|---|']
        for _, gid in rows:
            e = games[gid]
            out.append(f'| {e["title"]} | {gid} | {words[e["status"]]} | {e["note"]} |')
        out.append('')
    other = sorted(gid for gid, e in games.items() if e['console'] not in ('gc', 'wii'))
    if other:
        out += ['## Other', '', '| Game | ID | Status | Note |', '|---|---|---|---|']
        out += [f'| {games[g]["title"]} | {g} | {words[games[g]["status"]]} | {games[g]["note"]} |' for g in other]
        out.append('')
    return '\n'.join(out)


def render_consoles(consoles):
    comment = ('Written by tools/tested_games.py --consoles: do not edit. What our tests say of each console as a '
               'whole (plays / runs / problem), which its next results are compared with.')
    return json.dumps({'_comment': comment, 'consoles': {c: consoles[c]['status'] for c in sorted(consoles)}},
                      indent=4, ensure_ascii=False) + '\n'


def parse_args(argv):
    """The command line; a wrong one (an unknown flag, too) ends the program with exit status 2."""
    # (allow_abbrev: "--regression" must be an error, not a guess)
    # (usage: argparse's own puts the pass results last, where --consoles would take them)
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter,
                                 allow_abbrev=False, usage='''%(prog)s [PASS_RESULTS.csv ...]
           [--check | --regressions [--partial] | [--accept ID ...] [--allow-drop]]
           [--consoles CONSOLES.csv ...]''')
    ap.add_argument('passes', nargs='*', metavar='PASS_RESULTS.csv')
    ap.add_argument('--consoles', nargs='+', action='extend', default=[], metavar='CONSOLES.csv')
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument('--check', action='store_true', help='write nothing: are the files current?')
    mode.add_argument('--regressions', action='store_true', help='write nothing: only compare')
    ap.add_argument('--partial', action='store_true', help='with --regressions: only some games were tested')
    ap.add_argument('--accept', action='append', default=[], metavar='ID', help='store this regression')
    ap.add_argument('--allow-drop', action='store_true', help='listed games without a result may go')
    a = ap.parse_intermixed_args(argv)
    if not a.passes and not a.consoles:
        ap.error('give pass results and/or --consoles files')
    if a.partial and not a.regressions:
        ap.error('--partial goes with --regressions (a list is never made from some of the games)')
    if (a.check or a.regressions) and (a.accept or a.allow_drop):
        ap.error('--accept and --allow-drop are for writing')
    return a


def no_result(what, listed, tested, noted):
    """Prints how many listed games (or consoles) have no result, and returns those that aren't
    noted by hand either: the ones a list made from these results would lose."""
    missing = sorted(set(listed) - set(tested))
    lost = [k for k in missing if k not in noted]
    if missing:
        by_hand = f', {len(missing) - len(lost)} of them noted by hand' if len(lost) < len(missing) else ''
        print(f'no result for {len(missing)} of {len(listed)} listed {what}{by_hand}')
    if lost:
        print('  not tested: ' + ', '.join(lost[:20]) + (f' and {len(lost) - 20} more' if len(lost) > 20 else ''))
    return lost


def main(argv):
    a = parse_args(argv)
    try:
        for path in a.passes: need_results(path, 'Id')
        for path in a.consoles: need_results(path, 'Console')
        return run(a)
    except Incomplete as e:
        print(f'incomplete results: {e}')
        return 2


def run(a):
    """Compares, then checks or writes; the exit status."""
    with open(NOTES, encoding='utf-8') as f:
        notes = json.load(f)
    game_notes, console_notes = notes.get('games', {}), notes.get('consoles', {})
    leave_out, ids = set(notes.get('leave_out', [])), recipe_ids()
    # (games with a recipe are compared as such, never listed; games left out on purpose neither)
    tested, recipes = pass_results(a.passes, ids)
    tested = {k: v for k, v in tested.items() if k not in leave_out}
    console_results = from_consoles(a.consoles) if a.consoles else None
    listed_games, listed_consoles = stored_games(), stored_consoles()

    # what the program lists now, against the new results: a worse result is a regression
    diffs = differences(tested, recipes, console_results, listed_games, listed_consoles)
    lost = []   # listed, but without a result (and not noted by hand)
    if a.passes:
        lost += no_result('games', set(listed_games) - leave_out, set(tested) | set(recipes), game_notes)
        without = sorted(name for name, gids in recipe_games().items()
                         if name.split('/')[0] in ('gc', 'wii') and not gids & set(recipes))
        if without:
            print(f'no result for {len(without)} games with a recipe: ' + ', '.join(without))
    if a.consoles:
        lost += no_result('consoles', listed_consoles, console_results, console_notes)
    want, worse = {}, []
    if a.passes:
        # (no pass results given: the games' list and its page stay as they are)
        games = merge(tested, game_notes)
        want[INC], want[DOC] = render_inc(games), render_doc(games)
        worse += [(k, listed_games[k], e['status']) for k, e in games.items() if k in listed_games]
    if a.consoles:
        # (no console results given: the console list stays as it is)
        consoles = merge_consoles(console_results, console_notes)
        want[CONSOLES] = render_consoles(consoles)
        worse += [(k, listed_consoles[k], e['status']) for k, e in consoles.items() if k in listed_consoles]
    # a status that would be stored worse than it is listed though the tests agree ("plays" whose
    # note is gone would become "runs"): a regression of the list
    known = {d[1] for d in diffs if d[5]}
    if not a.regressions:
        diffs += [('entry', k, k, old, new, True) for k, old, new in sorted(worse)
                  if rank(new) > rank(old) and k not in known]
    print_differences(diffs)
    regressed = {d[1] for d in diffs if d[5]}
    print(f'{len(regressed)} regressed, {len(diffs) - sum(1 for d in diffs if d[5])} other changes')

    if a.regressions or a.check:
        if (a.passes and not listed_games) or (a.consoles and not listed_consoles):
            raise Incomplete('the program lists nothing to compare with')
        if regressed: return 1
        if lost and not a.partial: raise Incomplete(f'{len(lost)} listed without a result (--partial if meant)'
                                                    if a.regressions else f'{len(lost)} listed without a result')
        if a.regressions: return 0
    stale = []
    for p, text in want.items():
        old = None
        if os.path.exists(p):
            with open(p, encoding='utf-8') as f: old = f.read()
        if old != text: stale.append(p)
    if a.check:
        for p in stale: print(f'out of date: {os.path.relpath(p, ROOT)}')
        return 1 if stale else 0

    # writing: never over a regression nobody accepted, never a shorter list by accident
    unknown = sorted(set(a.accept) - regressed)
    if unknown:
        print(f'nothing written: --accept {", ".join(unknown)}: not among the regressions')
        return 2
    open_ones = sorted(regressed - set(a.accept))
    if open_ones:
        print(f'nothing written: regressed and not accepted (--accept ID): {", ".join(open_ones)}')
        return 1
    if lost and not a.allow_drop:
        print(f'nothing written: {len(lost)} listed without a result would disappear (--allow-drop if meant)')
        return 2
    for p in stale:
        with open(p, 'w', encoding='utf-8', newline='\n') as f:
            f.write(want[p])
        print(f'wrote {os.path.relpath(p, ROOT)}')
    if a.passes:
        counts = {s: sum(1 for e in games.values() if e['status'] == s) for s in ORDER}
        print(f'{len(games)} games: ' + ', '.join(f'{n} {s}' for s, n in counts.items()))
    if a.consoles:
        print(f'{len(consoles)} consoles')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
