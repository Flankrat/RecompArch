# SPDX-License-Identifier: GPL-3.0-or-later
"""Write the installed-file manifest (files_<game id>.inc) for the selected game.

Usage:
    RECOMP_GAME=<recipe folder name> python tools/gen_file_manifest.py [INSTALL_FOLDER]

INSTALL_FOLDER is an extracted disc folder (it must contain sys/boot.bin). It defaults
to <ROOT>/game/extracted/DATA. The game ID is read from the first 6 bytes of
sys/boot.bin. Every file below the folder (except those under disc/, which the
installer writes itself) is listed with its size and SHA-1, sorted by path, into
files_<id>.inc in the selected game's recipe folder. The launcher's integrity check
compiles that file in. Run with --help (or -h) to show this text.
"""
import hashlib
import os
import sys

# Make the sibling modules importable no matter where the script is started from.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from game_config import ROOT, game_file   # noqa: E402

CHUNK = 1 << 20   # read files 1 MiB at a time so large files are never loaded whole


def hash_file(path):
    """Return (size in bytes, lower-case hex SHA-1) of one file."""
    h = hashlib.sha1()
    size = 0
    with open(path, 'rb') as f:
        while True:
            block = f.read(CHUNK)
            if not block:
                break
            size += len(block)
            h.update(block)
    return size, h.hexdigest()


def collect(folder):
    """List (relative path, size, sha1) for every file under folder, skipping disc/."""
    entries = []
    for dirpath, _dirs, files in os.walk(folder):
        for name in files:
            full = os.path.join(dirpath, name)
            rel = os.path.relpath(full, folder).replace(os.sep, '/')
            if rel.startswith('disc/'):
                continue
            size, digest = hash_file(full)
            entries.append((rel, size, digest))
    entries.sort()
    return entries


def main(argv):
    if any(a in ('-h', '--help') for a in argv):
        print(__doc__)
        return 0
    if len(argv) > 1:
        print(__doc__, file=sys.stderr)
        return 2
    folder = argv[0] if argv else os.path.join(ROOT, 'game', 'extracted', 'DATA')

    # The first 6 bytes of boot.bin are the game ID (ASCII, e.g. RSBE01).
    with open(os.path.join(folder, 'sys', 'boot.bin'), 'rb') as f:
        game_id = f.read(6).decode('ascii')

    entries = collect(folder)

    out_path = game_file('files_' + game_id.lower() + '.inc')
    # newline='\n' keeps the same line ends on every platform.
    with open(out_path, 'w', encoding='utf-8', newline='\n') as out:
        out.write(f'// File list for the {game_id} install: one entry per file as path, size, SHA-1. Written by tools/gen_file_manifest.py.\n')
        for rel, size, digest in entries:
            out.write(f'{{ "{rel}", {size}ull, "{digest}" }},\n')

    print(f'{len(entries)} files -> {out_path}')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
