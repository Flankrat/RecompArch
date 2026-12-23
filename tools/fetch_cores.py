#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Fetches the source of the toolkits the Xbox 360 and original Xbox cores build on, pinned by
commit, with RecompArch's patches applied, for the main build's cores (cmake/cores.cmake,
-DRECOMP_BUILD_CORES=ON):

  ReXGlue SDK  (Xbox 360 core, cores/x360)   https://github.com/rexglue/rexglue-sdk
               BSD-3-Clause (Xenia-derived); its submodules are pinned by its own commit
               + cores/x360/patches/rexglue/*.patch (BSD-3-Clause, ReXGlue's licence)
  xboxrecomp   (original Xbox core, cores/xbox) https://github.com/sp00nznet/xboxrecomp
               MIT; its APU is from xemu (LGPL-2.1-or-later)
               Only the files cores/xbox/toolkit-files.txt names: what the core is built from
               (the rest, its tests, samples and other tools, isn't downloaded)
               + cores/xbox/toolkit/ (RecompArch's own files in the place of the toolkit's)
               + cores/xbox/toolkit-edits.json (single comment lines, named by their hash)
               + cores/xbox/patches/*.patch (applied here; cores/xbox/CMakeLists.txt sees
               them as already applied and leaves the tree alone)

Only the official repositories are used, at the tag below; the clone must land exactly on the
pinned commit (a git commit id is a checksum of the whole tree, and of every submodule's
pinned commit), or the fetch stops. Each toolkit goes into its own folder of the cache, named
after the version and the patches (a change to any patch, or to the file list, makes a new
folder, so a tree is never patched twice and two checkouts with different patches never share one):

  <cache>/rexglue-sdk-0.15.0-<patches>/    <cache>/xboxrecomp-0.18.0-<patches>/

with a .recomparch-source file that records the commit, what was cut out and the SHA-256 of each
patch and list. ReXGlue's source writes out keys of the console: those tables are cut out before the
patches apply, so nothing here is built with them (CUTS; a patch can't do it, because the lines
it removes would stand in the patch), and the files that hold others, which it doesn't compile,
are removed. The cache
is $RECOMP_TOOLCHAIN_CACHE when set (the pinned LLVM's cache too), else build/toolchain-cache
in this checkout.

Usage:
  python tools/fetch_cores.py [--cache DIR] [rexglue] [xboxrecomp]    (default: both)
  python tools/fetch_cores.py --print-dir rexglue|xboxrecomp [--cache DIR]
  python tools/fetch_cores.py --check [rexglue] [xboxrecomp]   (exit 1 when not fetched)

Needs git (network the first time). The clones are shallow (the tag's commit only, and each
submodule's pinned commit only).
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# The pins. "commit" is what the tag pointed at when it was pinned; the fetch refuses any other.
# "release_sha256" records the official release package's digest (GitHub's asset digest) for
# the record only: the cores build from source.
#
# "cuts": pieces taken out of the source before the patches: (file, from this text, up to and
# including this text). Each must be found exactly once. "drops": files removed; nothing compiles them.
CUTS = {
    'rexglue': [
        ('src/filesystem/xex.cpp', 'constexpr std::array<Key, 4> kMasterKeys = {{\n', '\n}};\n\n'),
        ('tests/unit/base/xex_builder.h', 'inline constexpr std::array<Key, 4> kMasterKeys = {{\n', '\n}};\n'),
        ('src/kernel/xboxkrnl/xboxkrnl_crypt.cpp', '/** Retail key 0x19. */\nstatic const u8 kKey19[] = {', '};\n\n'),
    ],
}
DROPS = {
    'rexglue': ['thirdparty/excrypt/src/exkeys.cpp', 'thirdparty/excrypt/src/excrypt_bn_rsa.cpp'],
}

TOOLKITS = {
    'rexglue': {
        'name': 'rexglue-sdk',
        'version': '0.15.0',
        'url': 'https://github.com/rexglue/rexglue-sdk.git',
        'tag': 'v0.15.0',
        'commit': '0a5135fadf3befbf7782a7417cef68c730c5b443',   # "Release v0.15.0", Dec 13 2026
        'submodules': True,
        'patches': 'cores/x360/patches/rexglue',
        'release_sha256': {
            'rexglue-sdk-0.15.0-win-amd64.zip': '4e0677a3057a93f0f83dfd71ca0a084daa671329bef5b97e3e9d013215d277c0',
        },
    },
    'xboxrecomp': {
        'name': 'xboxrecomp',
        'version': '0.18.0',
        'url': 'https://github.com/sp00nznet/xboxrecomp.git',
        'tag': 'v0.18.0',
        'commit': '37b61d589168adee3680fabd51805ee81427bf07',
        'submodules': False,
        'patches': 'cores/xbox/patches',
        'files': 'cores/xbox/toolkit-files.txt',
        'overlay': 'cores/xbox/toolkit',
        'edits': 'cores/xbox/toolkit-edits.json',
        'release_sha256': {},
    },
}

STAMP = '.recomparch-source'


def default_cache():
    """$RECOMP_TOOLCHAIN_CACHE, else build/toolchain-cache in this checkout."""
    return os.environ.get('RECOMP_TOOLCHAIN_CACHE') or os.path.join(REPO, 'build', 'toolchain-cache')


def patch_files(kit):
    """The toolkit's patches in this checkout, in the order they apply (by file name)."""
    folder = os.path.join(REPO, *kit['patches'].split('/'))
    if not os.path.isdir(folder):
        return []
    return [os.path.join(folder, n) for n in sorted(os.listdir(folder)) if n.endswith('.patch')]


def wanted_files(kit):
    """The toolkit's files to fetch (its 'files' list: one path per line, # starts a comment), or
    None for a toolkit that is fetched whole."""
    if 'files' not in kit:
        return None
    with open(os.path.join(REPO, *kit['files'].split('/')), encoding='utf-8') as f:
        return [p for p in (line.split('#')[0].strip() for line in f) if p]


def overlay_files(kit):
    """RecompArch's own files that go into the toolkit's folder: (path there, path here)."""
    if 'overlay' not in kit:
        return []
    top = os.path.join(REPO, *kit['overlay'].split('/'))
    found = []
    for folder, dirs, names in os.walk(top):
        dirs[:] = [d for d in dirs if d != '__pycache__']
        found += [os.path.join(folder, n) for n in names]
    return sorted((os.path.relpath(p, top).replace('\\', '/'), p) for p in found)


def patch_bytes(path):
    """A patch file's bytes as git apply should see them: LF line ends.

    The repository keeps patches as LF (.gitattributes), but a working copy made by an old
    checkout or an editor can hold CRLF, and git apply then rejects the patch against the
    toolkit's LF files. Only these bytes are normalised (for hashing and for applying); the
    patch file in the checkout is never rewritten, so nothing in the repo changes."""
    with open(path, 'rb') as f:
        return f.read().replace(b'\r\n', b'\n')


def file_sha256(path):
    return hashlib.sha256(patch_bytes(path)).hexdigest()


def apply_patch(path, cwd):
    """git apply one patch, from an LF copy of it kept outside the toolkit's tree."""
    with tempfile.TemporaryDirectory() as folder:
        lf = os.path.join(folder, os.path.basename(path))
        with open(lf, 'wb') as f:
            f.write(patch_bytes(path))
        git('apply', '--whitespace=nowarn', lf, cwd=cwd)


def key_of(kit):
    return next(k for k, v in TOOLKITS.items() if v is kit)


def cut(root, name, start, end):
    """Takes the text from start up to and including end out of a toolkit's file."""
    path = os.path.join(root, *name.split('/'))
    with open(path, 'rb') as f:
        data = f.read()
    start, end = start.encode(), end.encode()
    at = data.find(start)
    stop = data.find(end, at + len(start)) if at >= 0 else -1
    if stop < 0 or data.count(start) != 1:
        # (never the text itself in the message)
        sys.exit(f'{name}: the piece to cut out was not found once; the source changed (CUTS in tools/fetch_cores.py)')
    with open(path, 'wb') as f:
        f.write(data[:at] + data[stop + len(end):])


def check_cut(key, root):
    """Stops the fetch when a file that was cut still holds a key the repository's own test knows by
    its hash (tools/tests/test_no_console_keys.py), or a dropped file is still there."""
    sys.path.insert(0, os.path.join(REPO, 'tools', 'tests'))
    import test_no_console_keys as keys
    for name in sorted({name for name, _, _ in CUTS.get(key, [])}):
        with open(os.path.join(root, *name.split('/')), 'rb') as f:
            if keys.find(f.read()):
                sys.exit(f'{name} still holds a console key after the cut (CUTS in tools/fetch_cores.py)')
    for name in DROPS.get(key, []):
        if os.path.exists(os.path.join(root, *name.split('/'))):
            sys.exit(f'{name} is still there (DROPS in tools/fetch_cores.py)')


def apply_edits(path, cwd):
    """Replaces single lines of the toolkit's files: [{"file", "line", "sha256", "text"}, ...]. The
    line is named by its number and the SHA-256 of what it holds, so the old text need not be
    repeated here; anything else in that place stops the fetch."""
    with open(path, encoding='utf-8') as f:
        edits = json.load(f)
    for e in edits:
        target = os.path.join(cwd, *e['file'].split('/'))
        with open(target, 'rb') as f:
            lines = f.read().split(b'\n')
        if hashlib.sha256(lines[e['line'] - 1]).hexdigest() != e['sha256']:
            sys.exit(f"{path}: line {e['line']} of {e['file']} isn't the one this edit is for")
        lines[e['line'] - 1] = e['text'].encode('utf-8')
        with open(target, 'wb') as f:
            f.write(b'\n'.join(lines))


def stamp_text(kit):
    """What the folder's stamp file holds: the pin, what is cut out, and the SHA-256 of every patch,
    list and own file."""
    lines = [f"{kit['name']} {kit['version']} {kit['url']} tag {kit['tag']} commit {kit['commit']}"]
    for name, start, end in CUTS.get(key_of(kit), []):
        lines.append(f'cut {name} {hashlib.sha256((start + chr(0) + end).encode()).hexdigest()[:16]}')
    lines += [f'dropped {name}' for name in DROPS.get(key_of(kit), [])]
    for key in ('files', 'edits'):
        if key in kit:
            lines.append(f"{key} {kit[key]} sha256 {file_sha256(os.path.join(REPO, *kit[key].split('/')))}")
    for rel, p in overlay_files(kit):
        lines.append(f'own {rel} sha256 {file_sha256(p)}')
    for p in patch_files(kit):
        lines.append(f'patch {os.path.basename(p)} sha256 {file_sha256(p)}')
    return '\n'.join(lines) + '\n'


def source_dir(kit, cache):
    """<cache>/<name>-<version>-<first 10 hex of the stamp's SHA-256> (or -nopatch)."""
    digest = hashlib.sha256(stamp_text(kit).encode()).hexdigest()[:10]
    return os.path.join(cache, f"{kit['name']}-{kit['version']}-{digest}")


def is_fetched(kit, cache):
    stamp = os.path.join(source_dir(kit, cache), STAMP)
    if not os.path.isfile(stamp):
        return False
    with open(stamp, encoding='utf-8') as f:
        return f.read() == stamp_text(kit)


def git(*args, cwd=None, text=None):
    # (core.autocrlf off: the patches are LF, and so must the files be that they apply to)
    cmd = ['git', '-c', 'core.autocrlf=false', '-c', 'advice.detachedHead=false', *args]
    print('>', ' '.join(cmd), flush=True)
    subprocess.run(cmd, cwd=cwd, check=True, input=text.encode('utf-8') if text else None)


def checkout_wanted(files, cwd):
    """Of a clone made without its files: checks out the listed ones only. The server sends just
    those (a partial clone, --filter=blob:none), so nothing else of the toolkit is ever here."""
    git('sparse-checkout', 'set', '--no-cone', '--stdin', cwd=cwd, text=''.join(f'/{p}\n' for p in files))
    git('checkout', '--quiet', 'HEAD', cwd=cwd)
    missing = [p for p in files if not os.path.isfile(os.path.join(cwd, *p.split('/')))]
    if missing:
        sys.exit(f"not in the toolkit at this commit: {', '.join(missing)}")


def fetch(key, cache):
    kit = TOOLKITS[key]
    out = source_dir(kit, cache)
    if is_fetched(kit, cache):
        print(f'{key}: {out} (already fetched)')
        return out
    if os.path.exists(out):
        # a fetch that stopped half way: start over in a fresh folder (the old one is moved
        # aside, never deleted)
        aside = out + '.incomplete'
        n = 1
        while os.path.exists(f'{aside}{n}'):
            n += 1
        os.rename(out, f'{aside}{n}')
        print(f'{key}: an unfinished fetch was moved to {aside}{n}')
    os.makedirs(cache, exist_ok=True)
    tmp = out + '.tmp'
    if os.path.exists(tmp):
        shutil.rmtree(tmp)   # (only ever this script's own half-made clone)
    clone = ['clone', '--depth', '1', '--branch', kit['tag']]
    if kit['submodules']:
        clone += ['--recurse-submodules', '--shallow-submodules']
    files = wanted_files(kit)
    if files is not None:
        clone += ['--filter=blob:none', '--no-checkout']
    git(*clone, kit['url'], tmp)
    head = subprocess.run(['git', 'rev-parse', 'HEAD'], cwd=tmp, check=True,
                          capture_output=True, text=True).stdout.strip()
    if head != kit['commit']:
        sys.exit(f"{key}: tag {kit['tag']} is commit {head}, not the pinned {kit['commit']}; "
                 'the tag moved upstream. Check the release and update the pin in tools/fetch_cores.py.')
    if files is not None:
        checkout_wanted(files, tmp)
    for piece in CUTS.get(key, []):
        cut(tmp, *piece)
    for name in DROPS.get(key, []):
        os.remove(os.path.join(tmp, *name.split('/')))
    check_cut(key, tmp)
    for rel, p in overlay_files(kit):
        dest = os.path.join(tmp, *rel.split('/'))
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        with open(dest, 'wb') as f:
            f.write(patch_bytes(p))   # (LF, whatever this checkout has)
    if 'edits' in kit:
        apply_edits(os.path.join(REPO, *kit['edits'].split('/')), tmp)
    for p in patch_files(kit):
        apply_patch(p, tmp)
    with open(os.path.join(tmp, STAMP), 'w', encoding='utf-8', newline='\n') as f:
        f.write(stamp_text(kit))
    os.rename(tmp, out)
    print(f'{key}: {out}')
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    ap.add_argument('kits', nargs='*', default=[], help='rexglue and/or xboxrecomp (default: both)')
    ap.add_argument('--cache', default=None,
                    help='cache folder (default: $RECOMP_TOOLCHAIN_CACHE, else build/toolchain-cache)')
    ap.add_argument('--print-dir', choices=list(TOOLKITS), help="print the toolkit's folder and exit")
    ap.add_argument('--check', action='store_true', help='exit 1 when a toolkit is not fetched')
    args = ap.parse_args()
    cache = os.path.abspath(args.cache or default_cache())
    if args.print_dir:
        print(source_dir(TOOLKITS[args.print_dir], cache))
        return 0
    keys = args.kits or list(TOOLKITS)
    unknown = [k for k in keys if k not in TOOLKITS]
    if unknown:
        ap.error(f"unknown toolkit {', '.join(unknown)} (known: {', '.join(TOOLKITS)})")
    if args.check:
        missing = [k for k in keys if not is_fetched(TOOLKITS[k], cache)]
        for k in missing:
            print(f'{k}: not fetched ({source_dir(TOOLKITS[k], cache)})')
        return 1 if missing else 0
    for k in keys:
        fetch(k, cache)
    return 0


if __name__ == '__main__':
    sys.exit(main())
