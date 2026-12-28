#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Fetches the parts of PPSSPP the PSP family is built on (families/psp; cmake/psp.cmake runs this).

  python tools/psp/fetch_ppsspp.py [--cache DIR]       fetches (network the first time) and prints the folder
  python tools/psp/fetch_ppsspp.py --print-dir         only the folder
  python tools/psp/fetch_ppsspp.py --check             exit code 1 when it isn't there

From the official repository, at one fixed commit (a git commit id is a checksum of the whole tree). The
files in ppsspp_cuts.LEFT_OUT are not only deleted afterwards: git asks the server for file contents one by
one, and theirs are never asked for. Then the pieces in ppsspp_cuts.CUTS are taken out of the rest, and the
git data goes, so that nothing can be fetched later by accident. The folder is named after the commit and
the cuts, so another set of cuts makes another folder. PPSSPP is GPL-2.0-or-later (its LICENSE.TXT stays with it).
"""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import ppsspp_cuts as cuts      # noqa: E402

URL = 'https://github.com/hrydgard/ppsspp.git'
# Aug 12 2026, on purpose not a newer one: from the next day on PPSSPP took the console's own system modules
# apart in earnest and wrote what it found into many files. Later fixes are taken one by one, after reading
# where each came from.
COMMIT = '06d5847da382336dc93a73b5e5adcd23de2f305d'
STAMP = '.recomparch-source'


def left_out():
    return [line for line in cuts.LEFT_OUT.split('\n') if line and not line.startswith('#')]


def sparse():
    """The patterns git gets."""
    return cuts.PATTERNS.strip() + '\n' + ''.join(f'!{line}\n' for line in left_out())


def stamp():
    text = '\0'.join([COMMIT, sparse(), *cuts.SUBMODULES, *('\0'.join(c) for c in cuts.CUTS), *(f'{k[0]}\0{k[1]}\0{v}' for k, v in sorted(cuts.PICK.items()))])
    return f'PPSSPP {COMMIT} {hashlib.sha256(text.encode()).hexdigest()}\n'


def folder(cache):
    return os.path.join(cache, f'ppsspp-{COMMIT[:8]}-{stamp().split()[2][:10]}')


def is_fetched(cache):
    path = os.path.join(folder(cache), STAMP)
    if not os.path.isfile(path):
        return False
    with open(path, encoding='utf-8') as f:
        return f.read() == stamp()


def cut(text, first, last, instead, name='', which=None):
    """The text without the lines from the one that starts with `first` to the next that starts with `last`.
    When both are the same text, or `last` is only the beginning of `first`, that one line goes.
    `which` ('COUNT:INDEX', e.g. '2:0') picks one of several lines that start the same way: there must be exactly
    COUNT of them, and the INDEX-th (from 0, counted from the top) is taken."""
    lines = text.splitlines(True)
    at = [i for i, line in enumerate(lines) if line.startswith(first)]
    if which is not None:
        count, _, index = which.partition(':')
        if len(at) != int(count):
            raise ValueError(f'{name}: a piece to take out is there {len(at)} times, not {count}: {first.strip()[:50]!r}')
        at = [at[int(index)]]
    if len(at) != 1:
        raise ValueError(f'{name}: a piece to take out is there {len(at)} times, not once: {first.strip()[:50]!r}')
    end = at[0]
    if not (last.strip() not in ('', '}') and first.startswith(last)):
        end = next((i for i in range(end + 1, len(lines)) if lines[i].startswith(last)), None)
        if end is None:
            raise ValueError(f'{name}: no end for the piece to take out: {first.strip()[:50]!r}')
    return ''.join(lines[:at[0]]) + instead + ''.join(lines[end + 1:])


def apply_cuts(root):
    texts = {}
    picked = set()
    for name, first, last, instead in cuts.CUTS:
        if name not in texts:
            with open(os.path.join(root, *name.split('/')), encoding='utf-8', newline='') as f:
                texts[name] = f.read().replace('\r\n', '\n')
        which = cuts.PICK.get((name, first)) if (name, first) not in picked else None   # (only the first cut with that start)
        picked.add((name, first))
        texts[name] = cut(texts[name], first, last, instead, name, which)
    for name, text in texts.items():
        with open(os.path.join(root, *name.split('/')), 'w', encoding='utf-8', newline='\n') as f:
            f.write(text)


def still_there(root):
    """Files of LEFT_OUT that are in the folder all the same."""
    import glob
    found = []
    for pattern in left_out():
        found += glob.glob(root + pattern.rstrip('/').replace('/', os.sep))
    return found


def leftovers(root):
    """What must not be in the fetched source after the cuts, wherever it stands: [(file, line number, why)].
    The cut list names places; this looks at the result, so a new pin can't bring back the shapes it knows unseen
    (a person still reads a new pin: a regular expression can't know every shape)."""
    found = []
    for folder_name in ('Common', 'Core', 'GPU'):
        for path, _folders, names in os.walk(os.path.join(root, folder_name)):
            for name in names:
                if not name.endswith(('.cpp', '.h', '.inc', '.c')):
                    continue
                full = os.path.join(path, name)
                short = os.path.relpath(full, root).replace(os.sep, '/')
                with open(full, encoding='utf-8', errors='replace') as f:
                    lines = f.read().split('\n')
                for number, line in enumerate(lines, 1):
                    for pattern, why in cuts.NEVER:
                        if re.search(pattern, line):
                            found.append((short, number, why))
                    if re.search(r'\w\.prx\b', line) and short not in cuts.NAMES_A_MODULE and 'flash0:' not in line:
                        found.append((short, number, 'names a module of the console, and is not in NAMES_A_MODULE'))
                found += bitrate_findings(short, lines)
    return found


def _code(line):
    """A line without its // comment."""
    return line.split('//', 1)[0]


def _formula(line):
    size, arithmetic = cuts.FORMULA
    code = _code(line)
    return re.search(size, code) and re.search(arithmetic, code)


def bitrate_findings(short, lines):
    """Places in one fetched file where a bit rate is worked out by anything but our recomp_atrac_bitrate (the shapes in
    ppsspp_cuts: a bit-rate function's body, a rate from the frame size, a formula going on to the next line, arithmetic
    with 44,100 in the ATRAC files, the OMA sample-rate table outside its one reader). [(file, line number, why)]"""
    found = []
    table, table_file, table_most = cuts.SAMPLE_RATE_TABLE
    table_lines = [n for n, line in enumerate(lines, 1) if re.search(table, _code(line))]
    if table_lines and (short != table_file or len(table_lines) > table_most):
        found += [(short, n, 'the OMA sample-rate table used outside its one reader') for n in table_lines]
    for number, line in enumerate(lines, 1):
        code = _code(line)
        if re.search(cuts.OURS, code):
            continue
        oma = short == table_file and re.search(table, code)       # (the OMA reader's own two lines)
        if re.search(cuts.RATE_FROM_FRAME, code) and not oma:
            found.append((short, number, 'a rate worked out from the frame size, not by our own function'))
        elif re.search(cuts.RATE_CONTINUED, code.rstrip()) and not oma:
            found.append((short, number, 'a bit rate whose formula goes on to the next line'))
        if re.search(cuts.ATRAC_FILES, short) and all(re.search(p, code) for p in cuts.RATE_CONSTANT) and not oma:
            found.append((short, number, 'arithmetic with 44100 in an ATRAC file (a rate under another name?)'))
        if re.search(cuts.BITRATE_FUNCTION, code.rstrip()):
            # the body: from this line's '{' (or the next line, if it starts with '{') until the braces close
            start = number - 1
            if '{' not in code:
                following = next((i for i in range(number, min(number + 3, len(lines))) if lines[i].strip()), None)
                if following is None or not lines[following].lstrip().startswith('{'):
                    continue                                     # (a declaration or a call, not a definition)
            depth, body = 0, []
            for i in range(start, min(start + 80, len(lines))):
                body.append(lines[i])
                depth += _code(lines[i]).count('{') - _code(lines[i]).count('}')
                if depth <= 0 and '{' in ''.join(map(_code, body)):
                    break
            inner = body[1:] if '{' in code else body
            if not any(re.search(cuts.OURS, _code(b)) for b in body) and any(_formula(b) for b in [code[code.find('{') + 1:] if '{' in code else ''] + inner):
                found.append((short, number, 'a bit-rate function that works it out itself'))
    return found


def git(*args, cwd):
    command = ['git', '-c', 'core.autocrlf=false', '-c', 'advice.detachedHead=false', *args]
    print('>', ' '.join(command), file=sys.stderr, flush=True)
    subprocess.run(command, cwd=cwd, check=True, stdout=sys.stderr)


def _remove(path):
    def writable(function, name, _error):       # (git's own files are read-only on Windows)
        os.chmod(name, 0o700)
        function(name)
    shutil.rmtree(path, onerror=writable)


def fetch(cache):
    out = folder(cache)
    if is_fetched(cache):
        return out
    work = out + '.tmp'
    for old in (work, out):         # (only ever this script's own unfinished folders)
        if os.path.exists(old):
            _remove(old)
    os.makedirs(work)
    git('init', '-q', cwd=work)
    git('remote', 'add', 'origin', URL, cwd=work)
    git('config', 'remote.origin.promisor', 'true', cwd=work)
    git('config', 'remote.origin.partialclonefilter', 'blob:none', cwd=work)
    git('sparse-checkout', 'init', '--no-cone', cwd=work)
    with open(os.path.join(work, '.git', 'info', 'sparse-checkout'), 'w', encoding='utf-8', newline='\n') as f:
        f.write(sparse())
    git('fetch', '-q', '--depth', '1', '--filter=blob:none', 'origin', COMMIT, cwd=work)
    git('checkout', '-q', COMMIT, cwd=work)
    git('submodule', 'update', '--init', '--depth', '1', *cuts.SUBMODULES, cwd=work)
    head = subprocess.run(['git', 'rev-parse', 'HEAD'], cwd=work, check=True, capture_output=True, text=True).stdout.strip()
    if head != COMMIT:
        sys.exit(f'PPSSPP: got commit {head}, not {COMMIT}')
    if still_there(work):
        sys.exit('PPSSPP: files that must not come along are there: ' + ', '.join(still_there(work)))
    apply_cuts(work)
    if leftovers(work):
        sys.exit('PPSSPP: after the cuts there is still:\n' + '\n'.join(f'  {name}:{line}: {why}' for name, line, why in leftovers(work)))
    _remove(os.path.join(work, '.git'))
    with open(os.path.join(work, STAMP), 'w', encoding='utf-8', newline='\n') as f:
        f.write(stamp())
    os.rename(work, out)
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--cache', help='cache folder (default: $RECOMP_TOOLCHAIN_CACHE, else build/toolchain-cache)')
    parser.add_argument('--print-dir', action='store_true')
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()
    cache = os.path.abspath(args.cache or os.environ.get('RECOMP_TOOLCHAIN_CACHE') or os.path.join(REPO, 'build', 'toolchain-cache'))
    if args.check:
        return 0 if is_fetched(cache) else 1
    print(folder(cache) if args.print_dir else fetch(cache))
    return 0


if __name__ == '__main__':
    sys.exit(main())
