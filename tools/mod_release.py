# SPDX-License-Identifier: GPL-3.0-or-later
"""Sets up a mod release that runs on top of another release's disc, like Project+ (the USA
Brawl disc plus Project+'s SD card files).

  RECOMP_GAME=<game> python tools/mod_release.py <release ID> <mod files: .zip or folder> [--base <install folder>]
  python tools/mod_release.py --help

What the launcher's "Set up Project+" runs (runtime/cpu/game_build.cpp GameBuild_SetUpMod),
with the Python shipped next to the program:
  python tools/mod_release.py <release ID> <zip> --game <recipe folder> --base <install folder>
      --into <folder for installs> [--progress <file>] [--status <file>]
--game: the game (instead of RECOMP_GAME). --into: where the release's folder goes (default:
the game's folder in the hub, else game/). --progress / --status: as tools/build_game_code.py
("1 1 <done> <total> <text>" while it copies the mod's files; "ok <message>" or
"failed <message>" at the end).

Example: RECOMP_GAME=brawl python tools/mod_release.py RSBEPP "Project+.v3.2.1.Wii.zip"

The recipe's release entry says which disc ("base": a game ID) and where the mod's files
go ("launcher": the paths under the install, e.g. sd/Project+/RSBE01.GCT). This makes
game/<release ID>/:
  - the base release's installed disc files (game/<base>/ unless --base), as hard links
    (no second copy on disk) where the drive allows, copies otherwise;
  - sd/: the mod's SD card files (from the .zip or folder: the folder that holds the
    launcher's code list, e.g. the one with Project+/RSBE01.GCT, becomes sd/);
  - recomparch_release.txt with the release ID (runtime/install/releases.cpp: the folder is
    that release, not the disc's own).
Then tools/build_generated.py builds it like any release (the SD card image sd.raw is made
from sd/ by tools/sd_image.py). Running it again replaces sd/ with the given files (an
update of the mod) and keeps the rest.
"""
import argparse
import os
import shutil
import sys
import zipfile

if __name__ == '__main__' and (len(sys.argv) < 3 or '-h' in sys.argv or '--help' in sys.argv):
    print(__doc__)
    sys.exit(0)
# --game picks the game like RECOMP_GAME does; game_config reads it when imported
if __name__ == '__main__' and '--game' in sys.argv[:-1]:
    os.environ['RECOMP_GAME'] = sys.argv[sys.argv.index('--game') + 1]
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from build_game_code import replace_text  # noqa: E402
from regions import by_id, new_install_root  # noqa: E402


MAX_SD_BYTES = 32 << 30   # the biggest SDHC card; the mods set up here take a few GB


def link_tree(src, dst):
    """dst gets src's files as hard links (copies when the drive can't link)."""
    n = 0
    for folder, _, names in os.walk(src):
        rel = os.path.relpath(folder, src)
        out = os.path.join(dst, rel) if rel != '.' else dst
        os.makedirs(out, exist_ok=True)
        for name in names:
            s, d = os.path.join(folder, name), os.path.join(out, name)
            # the program's notes about that install aren't the disc's (and a link would share them)
            if os.path.exists(d) or name.startswith('recomp_discovered') or name == 'recomparch_release.txt':
                continue
            try:
                os.link(s, d)
            except OSError:
                shutil.copy2(s, d)
            n += 1
    return n


def sd_root_in(names, marker):
    """The path prefix in a list of zip/folder paths under which marker (e.g.
    Project+/RSBE01.GCT) is: that folder is the SD card's root."""
    marker = marker.lower()
    for n in names:
        p = n.replace('\\', '/')
        if p.lower().endswith('/' + marker) or p.lower() == marker:
            return p[:len(p) - len(marker)]
    return None


class SetupError(Exception):
    """Why the setup can't be done (the launcher shows the message)."""


def zip_entries(z, marker, src, mod):
    """The zip's files under the SD card's root (the folder holding marker), as (info, path
    relative to that root)."""
    prefix = sd_root_in(z.namelist(), marker)
    if prefix is None:
        raise SetupError(f"{os.path.basename(src)} isn't {mod}'s Wii download (no {marker} inside)")
    out, total = [], 0
    for info in z.infolist():
        name = info.filename.replace('\\', '/')
        if name.startswith(prefix) and not name.endswith('/'):
            rel = name[len(prefix):]
            # (every part one plain name, so the file lands on the SD card's folder; a drive or
            # stream name has a ':')
            if any(p in ('.', '..') or ':' in p for p in rel.split('/')):
                raise SetupError(f"{os.path.basename(src)} has a file name that can't be on an SD card: {rel}")
            out.append((info, rel))
            total += info.file_size
    if total > MAX_SD_BYTES:
        raise SetupError(f'{os.path.basename(src)} unpacks to more than {MAX_SD_BYTES >> 30} GB')
    return out


def set_up(rid, src, base_dir=None, into=None, progress=lambda done, total: None):
    """Makes <into>/<rid>/ (see above); returns a message for the player."""
    region = by_id(rid)
    if not region.base or not region.launcher:
        raise SetupError(f'{rid} is not a mod release in the recipe (no "base" and "launcher")')
    # the base disc's install (the hub's game folder or game/), and the mod release next to it
    into = into or new_install_root()
    base_dir = base_dir or by_id(region.base).data_dir() or os.path.join(into, region.base)
    if not os.path.exists(os.path.join(base_dir, 'sys', 'main.dol')):
        raise SetupError(f'{base_dir}: no installed disc of {region.base} (install it first)')
    # the launcher's code list, relative to the SD card (paths in the recipe start with sd/)
    marker = region.launcher['codes'].split('/', 1)[1]
    # the mod's files are checked first, so a wrong file leaves an earlier setup as it was
    z = None
    if zipfile.is_zipfile(src):
        z = zipfile.ZipFile(src)
        entries = zip_entries(z, marker, src, region.name)
    elif os.path.isdir(src):
        files = [os.path.relpath(os.path.join(d, f), src) for d, _, fs in os.walk(src) for f in fs]
        prefix = sd_root_in(files, marker)
        if prefix is None:
            raise SetupError(f'{src}: no {marker} inside')
    else:
        raise SetupError(f"{os.path.basename(src)} isn't a .zip file")
    dest = os.path.join(into, rid)
    n = link_tree(base_dir, dest)
    print(f'{dest}: {n} disc files from {base_dir}')
    sd = os.path.join(dest, 'sd')
    if os.path.isdir(sd):
        # an update: the old files go (the image is remade from the new ones)
        old = sd + '.old'
        shutil.rmtree(old, ignore_errors=True)
        os.replace(sd, old)
    if z:
        with z:
            for count, (info, rel) in enumerate(entries, 1):
                out = os.path.join(sd, *rel.split('/'))
                os.makedirs(os.path.dirname(out), exist_ok=True)
                with z.open(info) as fi, open(out, 'wb') as fo:
                    shutil.copyfileobj(fi, fo, 1 << 20)
                if count % 50 == 0 or count == len(entries):
                    progress(count, len(entries))
            count = len(entries)
    else:
        count = link_tree(os.path.join(src, prefix) if prefix else src, sd)
    print(f'{sd}: {count} SD card files')
    with open(os.path.join(dest, 'recomparch_release.txt'), 'w') as fp:
        fp.write(rid + '\n')
    if os.path.isdir(sd + '.old'):
        print(f'the previous SD card files are in {sd}.old (delete it when the new ones work)')
    return f'{region.name} is set up in {dest}'


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('release')
    ap.add_argument('mod_files')
    ap.add_argument('--base')
    ap.add_argument('--game')        # read before the imports (above)
    ap.add_argument('--into')
    ap.add_argument('--progress')
    ap.add_argument('--status')
    a = ap.parse_args(argv)

    def progress(done, total):
        replace_text(a.progress, f'1 1 {done} {total} Copying the mod\'s files\n')

    progress(0, 0)
    try:
        message = set_up(a.release, a.mod_files, a.base, a.into, progress)
    except (SetupError, OSError, zipfile.BadZipFile) as e:
        print(e)
        replace_text(a.status, f'failed {e}\n')
        return 1
    print(f"done: pick {a.release}'s install in the launcher and build the game's code there "
          '(or tools/build_game_code.py --game <game> --out <library>)')
    replace_text(a.status, f'ok {message}\n')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
