# SPDX-License-Identifier: GPL-3.0-or-later
"""The files the hub's updater works from (runtime/ui/updater.h), made from a packaged
program folder (RecompArch/, as tools/package_all.ps1 -Publish -Hub or
tools/package_linux_hub.sh leave it):

  python tools/make_update_files.py --dir <dist>/RecompArch --version v0.1.1
      [--zip <out>.zip [--lzma]] [--manifest <out>-files.json]

  --dir       the program folder
  --version   the release's version (written into the manifest)
  --manifest  where the manifest goes as a release file (RecompArch-<v>-<platform>-files.json)
  --zip       a zip of the folder, every file stored on its own (deflate, or --lzma) under RecompArch/:
              the updater downloads only the changed files' parts of it. On Windows it is the
              release's download too; on Linux it sits beside the .tar.xz
              (RecompArch-<v>-linux-x86_64-update.zip).

The manifest lists every file of the folder with its size and SHA-256 (paths with /,
relative to the folder), and "exec": true for the ones Linux runs (programs, libraries). It is also written into the folder as update_files.json (made
before the zip, so the zip has it): an installed program's list of its own files, which
tells the next update what it can leave alone and which files a newer release no longer has.
"built" is the time it was made (seconds since 1970). The release's signed update file
(tools/sign_release.ps1, docs/signed-updates.md) carries this list's own SHA-256.
"""
import argparse
import hashlib
import json
import os
import sys
import time
import zipfile

OWN_NAME = 'update_files.json'


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def list_files(root):
    """Every file under root (sorted, / separated), the manifest itself left out."""
    out = []
    for d, dirs, files in os.walk(root):
        dirs.sort()
        for f in sorted(files):
            rel = os.path.relpath(os.path.join(d, f), root).replace('\\', '/')
            if rel != OWN_NAME:
                out.append(rel)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--dir', required=True)
    ap.add_argument('--version', required=True)
    ap.add_argument('--manifest')
    ap.add_argument('--zip')
    ap.add_argument('--lzma', action='store_true',
                    help='store the zip\'s files with LZMA (xz\'s compression) instead of deflate: about half the '
                         'size; the Linux update zip (Windows\' Explorer can\'t open such zips, so not for its download)')
    a = ap.parse_args()
    root = os.path.abspath(a.dir)
    if not os.path.isdir(root):
        sys.exit(f'{root} is not a folder')
    files = []
    for rel in list_files(root):
        p = os.path.join(root, rel)
        f = {'path': rel, 'size': os.path.getsize(p), 'sha256': sha256(p)}
        # a program or library on Linux: the updater gives it back its permission to run (the
        # zip's own permissions are only in its directory, not in the parts the updater reads)
        if os.name != 'nt' and os.stat(p).st_mode & 0o111:
            f['exec'] = True
        files.append(f)
    # built: when it was packaged. A release redone under its version has a later time, by which the
    # updater tells the two apart (runtime/update/check.h), whichever address it asks
    manifest = {'format': 1, 'version': a.version, 'built': int(time.time()), 'files': files}
    text = json.dumps(manifest, indent=1, ensure_ascii=False) + '\n'
    with open(os.path.join(root, OWN_NAME), 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)
    if a.manifest:
        with open(a.manifest, 'w', encoding='utf-8', newline='\n') as f:
            f.write(text)
        print(f'manifest: {a.manifest} ({len(files)} files)')
    if a.zip:
        top = os.path.basename(root)
        if os.path.exists(a.zip):
            os.remove(a.zip)
        # (a seekable file: zipfile puts each file's sizes in its local header, so the updater
        # can read one file's part of the zip on its own)
        method = zipfile.ZIP_LZMA if a.lzma else zipfile.ZIP_DEFLATED
        with zipfile.ZipFile(a.zip, 'w', method, compresslevel=None if a.lzma else 9) as z:
            for rel in list_files(root) + [OWN_NAME]:
                z.write(os.path.join(root, rel), f'{top}/{rel}')
        print(f'zip: {a.zip} ({os.path.getsize(a.zip) >> 20} MB)')


if __name__ == '__main__':
    main()
