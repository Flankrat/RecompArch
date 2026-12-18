# SPDX-License-Identifier: GPL-2.0-or-later
"""Writes the tested-games list the program ships with: what we saw of each GameCube / Wii disc
without a recipe that we tried (runtime/install/tested_games.inc, which the hub and the Android app
show next to such a game before it is built, and docs/tested-games.md).

  python tools/tested_games.py PASS_RESULTS.csv [...]      write both files
  python tools/tested_games.py PASS_RESULTS.csv --check    only say whether they are current
  python tools/tested_games.py --help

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
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NOTES = os.path.join(ROOT, 'tools', 'data', 'tested_games.json')
INC = os.path.join(ROOT, 'runtime', 'install', 'tested_games.inc')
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


def main(argv):
    if not argv or '-h' in argv or '--help' in argv:
        print(__doc__)
        return 0
    check = '--check' in argv
    paths = [a for a in argv if not a.startswith('--')]
    notes = json.load(open(NOTES, encoding='utf-8'))
    games = merge(from_pass(paths), notes.get('games', {}))
    want = {INC: render_inc(games), DOC: render_doc(games)}
    stale = [p for p, text in want.items()
             if not os.path.exists(p) or open(p, encoding='utf-8').read() != text]
    if check:
        for p in stale: print(f'out of date: {os.path.relpath(p, ROOT)}')
        return 1 if stale else 0
    for p in stale:
        with open(p, 'w', encoding='utf-8', newline='\n') as f:
            f.write(want[p])
        print(f'wrote {os.path.relpath(p, ROOT)}')
    counts = {s: sum(1 for e in games.values() if e['status'] == s) for s in ORDER}
    print(f'{len(games)} games: ' + ', '.join(f'{n} {s}' for s, n in counts.items()))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
