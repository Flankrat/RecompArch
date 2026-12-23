# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes the tested-games list the program ships with: what we saw of each GameCube / Wii disc
without a recipe that we tried (runtime/install/tested_games.inc, which the hub and the Android app
show next to such a game before it is built, and docs/tested-games.md), and what our tests say of
each console as a whole (runtime/install/tested_consoles.inc: the Compatibility of its games that
have no results of their own). Every time, it also compares the new test results with the status
the program lists now and prints each game or console whose result is different: a worse one is a
regression.

  python tools/tested_games.py PASS_RESULTS.csv [...] [--consoles CONSOLES.csv ...]
                                                           write the files
  python tools/tested_games.py PASS_RESULTS.csv [...] --check
                                                           only say whether they are current
                                                           and whether anything regressed
  python tools/tested_games.py PASS_RESULTS.csv [...] --regressions
                                                           only compare with the listed status
  python tools/tested_games.py --help

  python tools/tested_games.py --consoles CONSOLES.csv     only the console list

Exit status: 0 fine; 1 with --check: a file is out of date or something regressed; with
--regressions: something regressed. Only the lists whose results are given are written: the
games' list (and docs/tested-games.md) from pass results, the console list from --consoles. The
games' list is made from the given passes alone, so give a whole pass, not a few games.

Games with a recipe now (recipes/*/*/recipe.json "game_id") are never listed, even from a pass
made before their recipe; tools/data/tested_games.json's "leave_out" IDs aren't either.

A pass's rows for games with a recipe ("built-in <stage>", e.g. from the master test) are only
compared: such a game is listed as Functional, so any result but "runs" is a regression. Rows
"built-in (skipped)" weren't tested and are left out.

CONSOLES.csv: one row per console test (columns Console, Stage[, Note]): Console is the
program's console id (consoles.h / rom_games.h: "md", "ps1"), Stage "plays" (we played games on
it), "runs" (our homebrew gate passed: our own test programs and the homebrew run), or anything
else (a problem). For one console in several rows the worse wins. tools/data/tested_games.json's
"consoles" section wins over it. Without --consoles the console list stays as it is. A console's
games that have no results of their own are listed as: plays Functional, runs In progress,
problem Experimental; a console without an entry keeps the program's default (In progress for
the Xbox, Xbox 360 and other programs' games, else Experimental).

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
import csv
import json
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NOTES = os.path.join(ROOT, 'tools', 'data', 'tested_games.json')
INC = os.path.join(ROOT, 'runtime', 'install', 'tested_games.inc')
CONSOLES_INC = os.path.join(ROOT, 'runtime', 'install', 'tested_consoles.inc')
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
        for line in open(TITLES, encoding='utf-8'):
            gid, sep, title = line.partition(' = ')
            if sep and len(gid) == 6:
                titles[gid] = title.strip()
    return titles


def from_pass(paths):
    """{id: {"status", "title", "console", "note"}} from the pass result files."""
    games = {}
    for path in paths:
        seen = {}
        with open(path, encoding='utf-8-sig', newline='') as f:
            for row in csv.DictReader(f):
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


def worse(a, b):
    """The worse of two statuses (ORDER: worst last)."""
    return a if ORDER.index(a) > ORDER.index(b) else b


def recipe_results(paths):
    """{id: {"status", "title", "stage"}} of the games with a recipe that a pass tested: its rows
    "built-in <stage>" ("built-in (skipped)": not tested, left out). Only compared, never listed."""
    games = {}
    for path in paths:
        with open(path, encoding='utf-8-sig', newline='') as f:
            for row in csv.DictReader(f):
                gid, stage = row['Id'].strip(), row['Stage'].strip()
                if not gid or not stage.startswith('built-in'):
                    continue
                stage = stage[len('built-in'):].strip()
                if not stage or stage.startswith('('):
                    continue   # (skipped)
                st = status_of(stage)
                old = games.get(gid)
                if old: st = worse(old['status'], st)   # (two discs: the worse)
                games[gid] = {'status': st, 'title': row.get('Title', '').strip() or gid, 'stage': stage}
    return games


def recipe_ids(root=None):
    """The game IDs the recipes know (recipes/*/*/recipe.json "game_id"): such games are never
    listed, even when a pass from before their recipe tested them as discs without one."""
    ids = set()
    base = os.path.join(root or ROOT, 'recipes')
    for dirpath, _, files in os.walk(base):
        if 'recipe.json' in files:
            with open(os.path.join(dirpath, 'recipe.json'), encoding='utf-8') as f:
                text = f.read()
            ids |= set(re.findall(r'"game_id"\s*:\s*"([A-Z0-9]{6})"', text))
    return ids


def split_recipes(tested, recipes, ids):
    """Moves the pass's rows of games that have a recipe now from tested into recipes (compared
    as recipe games, never listed). Returns (tested, recipes) as new dicts."""
    tested, recipes = dict(tested), dict(recipes)
    for gid in sorted(set(tested) & (ids | set(recipes))):
        e = tested.pop(gid)
        if gid not in recipes:
            recipes[gid] = {'status': e['status'], 'title': e['title'], 'stage': e['note'].rstrip('.') or e['status']}
    return tested, recipes


def from_consoles(paths):
    """{console id: {"status", "note"}} from CONSOLES.csv files (columns Console, Stage[, Note]):
    a later file wins, in one file the worse row of a console wins."""
    consoles = {}
    for path in paths:
        seen = {}
        with open(path, encoding='utf-8-sig', newline='') as f:
            for row in csv.DictReader(f):
                cid, stage = row['Console'].strip(), row['Stage'].strip()
                if not cid:
                    continue
                entry = {'status': status_of(stage), 'note': (row.get('Note') or '').strip()}
                old = seen.get(cid)
                if old and worse(old['status'], entry['status']) == old['status'] and old['status'] != entry['status']:
                    continue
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
    """{console id: status} of the console list the program has now (tested_consoles.inc)."""
    path = path or CONSOLES_INC
    if not os.path.exists(path):
        return {}
    pat = re.compile(r'^\{ "([^"]+)", TestedStatus::(\w+) \}')
    out = {}
    with open(path, encoding='utf-8') as f:
        for line in f:
            m = pat.match(line)
            if m: out[m.group(1)] = STATUS_WORDS[m.group(2)]
    return out


def same(listed, tested):
    """Whether a test result agrees with a listed status: a short test can't tell "plays" from
    "runs", so a game listed as played that runs in the test agrees."""
    return listed == tested or (listed == 'plays' and tested == 'runs')


def differences(tested, recipes, consoles, listed_games, listed_consoles):
    """Each game or console whose new test result differs from what the program lists, as
    (kind, key, title, listed, tested, regressed) tuples, regressions first. tested: from_pass's
    results (before the hand notes); recipes: recipe_results's (a recipe game is listed Functional,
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


def render_consoles_inc(consoles):
    lines = ['// Generated by tools/tested_games.py from the consoles\' test results and',
             '// tools/data/tested_games.json: do not edit. What our tests say of each console as a whole',
             '// (runtime/install/tested_games.h). { console id, status }; the empty last row ends it']
    for cid in sorted(consoles):
        status = {'plays': 'Plays', 'runs': 'Runs', 'problem': 'Problem'}[consoles[cid]['status']]
        lines.append(f'{{ "{c_str(cid)}", TestedStatus::{status} }},')
    lines.append('{ "", TestedStatus::Problem },')
    return '\n'.join(lines) + '\n'


def parse_args(argv):
    """(pass files, console files, flags) from the command line: files after --consoles are
    console results, the others pass results."""
    passes, consoles, flags, target = [], [], set(), None
    for a in argv:
        if a == '--consoles':
            target = consoles
        elif a.startswith('--'):
            flags.add(a)
        else:
            (consoles if target is consoles else passes).append(a)
    return passes, consoles, flags


def main(argv):
    if not argv or '-h' in argv or '--help' in argv:
        print(__doc__)
        return 0
    paths, console_paths, flags = parse_args(argv)
    check = '--check' in flags
    if not paths and not console_paths:
        sys.exit('give pass results and/or --consoles files (--help)')
    notes = json.load(open(NOTES, encoding='utf-8'))
    # (games with a recipe now are compared as such, never listed; games left out on purpose too)
    leave_out = set(notes.get('leave_out', []))
    tested, recipes = split_recipes(from_pass(paths), recipe_results(paths), recipe_ids())
    tested = {k: v for k, v in tested.items() if k not in leave_out}
    console_results = from_consoles(console_paths) if console_paths else None
    # what the program lists now, against the new results: a worse result is a regression
    listed_consoles = stored_consoles()
    diffs = differences(tested, recipes, console_results, stored_games(), listed_consoles)
    print_differences(diffs)
    regressed = sum(1 for d in diffs if d[5])
    if '--regressions' in flags:
        print(f'{regressed} regressed, {len(diffs) - regressed} other changes')
        return 1 if regressed else 0
    want = {}
    if paths:
        # (no pass results given: the games' list and its page stay as they are)
        games = merge(tested, notes.get('games', {}))
        want[INC] = render_inc(games)
        want[DOC] = render_doc(games)
    if console_results is not None:
        # (no console results given: the console list stays as it is)
        consoles = merge_consoles(console_results, notes.get('consoles', {}))
        want[CONSOLES_INC] = render_consoles_inc(consoles)
    stale = [p for p, text in want.items()
             if not os.path.exists(p) or open(p, encoding='utf-8').read() != text]
    if check:
        for p in stale: print(f'out of date: {os.path.relpath(p, ROOT)}')
        if regressed: print(f'{regressed} regressed')
        return 1 if stale or regressed else 0
    for p in stale:
        with open(p, 'w', encoding='utf-8', newline='\n') as f:
            f.write(want[p])
        print(f'wrote {os.path.relpath(p, ROOT)}')
    if paths:
        counts = {s: sum(1 for e in games.values() if e['status'] == s) for s in ORDER}
        print(f'{len(games)} games: ' + ', '.join(f'{n} {s}' for s, n in counts.items()))
    if console_results is not None:
        print(f'{len(consoles)} consoles')
    print(f'{regressed} regressed')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
