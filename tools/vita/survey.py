# SPDX-License-Identifier: GPL-3.0-or-later
"""What a Vita game asks of the system, and how much of that RecompArch can answer.

    python tools/vita/survey.py GAME...                      one line for the player per game, a table for us
    python tools/vita/survey.py --functions GAME             every function that is missing, too
    python tools/vita/survey.py --sources FOLDER...          the same count for homebrew that exists as C source
    python tools/vita/survey.py --from-vita3k FOLDER         writes system_functions.txt anew from Vita3K's source

Every program file of a game (its main program, the libraries it brings, its update) lists the functions
it takes from others. Each is one of:

    covered    Vita3K has its own version of it
    inside     one of the game's own libraries offers it
    lacking    it lives in a system library that only the console's own files have (Vita3K uses those;
               RecompArch doesn't have them and needs a version of its own)
    empty      Vita3K knows it but does nothing when it is called. Often harmless
    unknown    nobody has a name for it

system_functions.txt is the list this is judged by: number, library, state, name. The names, the numbers and
the state come from Vita3K (GPL-2.0-or-later, the Vita3K team), commit in the file's first lines.
"""
import argparse
import os
import re
import subprocess
import sys
from collections import Counter, namedtuple

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from container import READY, BadFile, Refused, find_games      # noqa: E402
from module import Module                                       # noqa: E402

TABLE = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'system_functions.txt')
STATES = ('covered', 'inside', 'lacking', 'empty', 'unknown')
Function = namedtuple('Function', 'library state name')

# Vita3K's names for the files it takes from the console -> its folders for their functions
_FROM_CONSOLE = {'libc': 'SceLibc', 'libSceFt2': 'SceLibft2', 'libpvf': 'ScePvf', 'libfiber': 'SceFiber', 'libhttp': 'SceHttp', 'libssl': 'SceSsl',
                 'libult': 'SceUlt', 'libsas': 'SceSas', 'libpgf': 'ScePgf', 'libfios2': 'SceFios2', 'libsystemgesture': 'SceSystemGesture',
                 'libSceXml': 'SceLibXml', 'libSceSqlite': 'SceSqlite', 'librudp': 'SceRudp', 'adhoc_matching': 'SceNetAdhocMatching',
                 'libscemp4': 'SceMp4', 'libatrac': 'SceAtrac', 'libface': 'SceFace', 'libsmart': 'SceSmart', 'libsceavplayer': 'SceAvPlayer',
                 'libSceJson': 'SceLibJson'}
# What a player would call it. A library not listed is named as it is
_PLAIN = {'ScePgf': 'fonts', 'ScePvf': 'fonts', 'SceFt2': 'fonts', 'SceAvPlayer': 'videos', 'SceMp4': 'videos', 'SceAtrac': 'some music',
          'SceSas': 'some sounds', 'SceHttp': 'internet', 'SceSsl': 'internet', 'SceLibRudp': 'internet', 'SceNetAdhocMatching': 'play with others nearby',
          'SceFace': 'the camera\'s face finder', 'SceSmart': 'the camera\'s picture finder', 'SceSystemGesture': 'touch gestures',
          'SceFiber': 'the game\'s own threads', 'SceUlt': 'the game\'s own threads', 'SceFios2': 'file access', 'SceFios2User': 'file access',
          'SceLibc': 'basic functions', 'SceLibXml': 'data files (XML)', 'SceLibJson': 'data files (JSON)', 'SceSqlite': 'data files (SQLite)'}


def load_table(path=TABLE):
    """{number: Function}"""
    out = {}
    with open(path, encoding='utf-8') as f:
        for line in f:
            if line[0] not in '#\n':
                nid, library, state, name = line.split()
                out[int(nid, 16)] = Function(library, state, name)
    return out


class Survey:
    """The imports of all of a game's programs, sorted by who can answer them"""

    def __init__(self, modules, table):
        offered = {(e.library_nid, e.nid) for m in modules for e in m.exports if e.library}
        self.found = {}                         # number -> (state, library, name)
        for m in modules:
            for i in m.imports:
                if (i.library_nid, i.nid) in offered:
                    entry = 'inside', i.library, ''
                else:
                    known = table.get(i.nid)
                    entry = (known.state, known.library, known.name) if known else ('unknown', i.library or f'{i.library_nid:#010x}', '')
                self.found[i.library_nid, i.nid] = entry

    def count(self):
        c = Counter(state for state, _, _ in self.found.values())
        return {s: c[s] for s in STATES}

    def lacks(self):
        """For the player: what the missing libraries are for, once each"""
        names = {_PLAIN.get(library, library) for state, library, _ in self.found.values() if state == 'lacking'}
        return sorted(names)

    def player_line(self):
        lacks = self.lacks()
        return 'lacks: ' + ', '.join(lacks) if lacks else 'nothing missing is known'

    def table(self):
        """For us: per library, how many of each state"""
        rows = {}
        for state, library, _ in self.found.values():
            rows.setdefault(library, Counter())[state] += 1
        out = [f'  {"library":28}' + ''.join(f'{s:>9}' for s in STATES)]
        for library in sorted(rows):
            out.append(f'  {library:28}' + ''.join(f'{rows[library][s] or "":>9}' for s in STATES))
        total = self.count()
        return out + [f'  {"all":28}' + ''.join(f'{total[s]:>9}' for s in STATES)]

    def missing(self):
        return [f'  {state:8} {library:28} {nid:#010x} {name}' for (_, nid), (state, library, name)
                in sorted(self.found.items(), key=lambda t: (t[1], t[0])) if state in ('lacking', 'empty', 'unknown')]


def survey_game(package, table):
    return Survey([Module(p) for p in (package.main, *package.libraries.values())], table)


# ------------------------------------------------------------------------------- homebrew sources

_SOURCES = ('.c', '.cpp', '.cc', '.h', '.hpp')


def called_in(folder):
    """The names of system functions that C sources call"""
    names = set()
    for top, _, files in os.walk(folder):
        for name in files:
            if name.lower().endswith(_SOURCES):
                with open(os.path.join(top, name), encoding='utf-8', errors='replace') as f:
                    names.update(re.findall(r'\b(sce[A-Z]\w+)\s*\(', f.read()))
    return names


def survey_sources(folders, table):
    """-> (lines, all known names, Counter of states)"""
    states = {f.name: f.state for f in table.values()}
    lines, everything = [], set()
    for folder in folders:
        known = {n for n in called_in(folder) if n in states}
        everything |= known
        c = Counter(states[n] for n in known)
        lines.append(f'{os.path.basename(os.path.normpath(folder))}: {len(known)} system functions, '
                     + ', '.join(f'{c[s]} {s}' for s in ('covered', 'lacking', 'empty')))
    return lines, everything, Counter(states[n] for n in everything)


# --------------------------------------------------------------------------------- Vita3K's source

def read_vita3k(root):
    """-> the lines of system_functions.txt. Reads names, numbers and which functions have a body."""
    base = os.path.join(root, 'vita3k')
    console = set(_FROM_CONSOLE.values())
    with open(os.path.join(base, 'module', 'src', 'load_module.cpp'), encoding='utf-8') as f:
        listed = re.search(r'auto_lle_module_names = \{(.*?)\}', f.read(), re.S)
    taken = set(re.findall(r'"([^"]+)"', listed[1])) if listed else set()
    if taken != set(_FROM_CONSOLE):
        raise SystemExit(f'Vita3K\'s list of files from the console has changed: {sorted(taken ^ set(_FROM_CONSOLE))}. Update _FROM_CONSOLE.')
    states = {}
    for folder in sorted(os.listdir(os.path.join(base, 'modules'))):
        path = os.path.join(base, 'modules', folder)
        for name in sorted(os.listdir(path)) if folder.startswith('Sce') and os.path.isdir(path) else ():
            if not name.endswith('.cpp'):
                continue
            with open(os.path.join(path, name), encoding='utf-8', errors='replace') as f:
                text = f.read()
            for m in re.finditer(r'^EXPORT\([^,]+,\s*(\w+)', text, re.M):
                body = text[m.end():].split('\nEXPORT(', 1)[0][:400]
                empty = 'return UNIMPLEMENTED()' in body and body.count(';') <= 2
                states[m[1]] = 'lacking' if folder in console else 'empty' if empty else 'covered'
    rows, library = {}, ''
    with open(os.path.join(base, 'nids', 'include', 'nids', 'nids.inc'), encoding='utf-8') as f:
        for line in f:
            m = re.match(r'// Library "(\w+)"', line)
            if m:
                library = m[1]
            m = re.match(r'(?:VAR_)?NID\((\w+), (0x[0-9A-Fa-f]+)\)', line)
            if m and not library.endswith(('ForDriver', 'ForKernel')) and m[1] in states:
                rows[int(m[2], 16)] = f'{int(m[2], 16):08X} {library} {states[m[1]]} {m[1]}'
    return [rows[n] for n in sorted(rows, key=lambda n: (rows[n].split()[1], rows[n].split()[3]))]


def write_table(root, path=TABLE):
    commit = subprocess.run(['git', '-C', root, 'rev-parse', '--short', 'HEAD'], capture_output=True, text=True).stdout.strip() or 'unknown'
    rows = read_vita3k(root)
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write('# SPDX-License-Identifier: GPL-3.0-or-later\n'
                '# System functions of the PlayStation Vita: number, library, state, name. Written by survey.py --from-vita3k;\n'
                f'# from Vita3K {commit} (GPL-2.0-or-later, Copyright the Vita3K team). The states are explained in survey.py.\n')
        f.write('\n'.join(rows) + '\n')
    return len(rows)


def main(argv=None):
    ap = argparse.ArgumentParser(description='What Vita games ask of the system, and what is missing.')
    ap.add_argument('game', nargs='*', help='.vpk, .zip, a game\'s folder or a folder of games')
    ap.add_argument('--functions', action='store_true', help='list every function that is missing or empty')
    ap.add_argument('--sources', nargs='+', metavar='FOLDER', help='count what C sources of homebrew call')
    ap.add_argument('--from-vita3k', metavar='FOLDER', help='write system_functions.txt from this copy of Vita3K\'s source')
    args = ap.parse_args(argv)
    if args.from_vita3k:
        print(f'{write_table(args.from_vita3k)} functions')
        return 0
    table = load_table()
    if args.sources:
        lines, names, c = survey_sources(args.sources, table)
        print('\n'.join(lines))
        print(f'together: {len(names)} system functions, ' + ', '.join(f'{c[s]} {s}' for s in ('covered', 'lacking', 'empty')))
        return 0
    if not args.game:
        ap.error('name a game')
    worst = 0
    for path in args.game:
        try:
            games = find_games(path)
        except (BadFile, Refused) as e:
            print(f'{path}: {e}', file=sys.stderr)
            worst = 1
            continue
        for game in games:
            game.check()
            title = os.path.basename(os.path.normpath(path)) + (f' {game.top.rstrip("/")}' if game.top else '')
            if game.state != READY:
                print(f'{title}: {game.state}. {game.problem}')
                worst = 1
                continue
            title = f'{game.package.info.get("TITLE", title)} [{game.package.title_id}]'
            try:
                survey = survey_game(game.package, table)
            except BadFile as e:
                print(f'{title}: damaged. {e}')
                worst = 1
                continue
            print(f'{title}: {survey.player_line()}')
            print('\n'.join(survey.table() + (survey.missing() if args.functions else [])))
        games[0].files.close()
    return worst


if __name__ == '__main__':
    sys.exit(main())
