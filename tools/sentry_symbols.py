#!/usr/bin/env python3
"""Uploads a release's debug files to the project's Sentry, so the crash reports players send
show the program's own functions and source lines instead of bare addresses.

  python tools/sentry_symbols.py FILE... [--org joseph-maxwell] [--project recomparch]
  python tools/sentry_symbols.py --help

FILE: what each platform's build makes (the packaging scripts pass them after building):
  Windows  build/pub-hub/out/RecompArch.exe and RecompArch.pdb (the .pdb holds the symbols,
           the .exe the unwind tables Sentry needs to walk a minidump's stack)
  Linux    the RecompArch executable before it is stripped (tools/package_linux_hub.sh)
  Android  librecomparch.so before it is stripped (tools/package_android.sh)

How Sentry matches them: a Windows crash report carries a minidump, which lists every loaded
file with its CodeView ID (the PDB's GUID and age); a Linux or Android one carries stack.txt,
whose images have the GNU build ID (runtime/platform/modules.h; CMakeLists.txt links the
Linux program with --build-id). Sentry looks for an uploaded debug file with the same ID, so
each release's files must be uploaded once, from the very build that is published: a rebuild
gets new IDs. The game's own code (the library built on the player's PC) has no debug files
anywhere; reports name its functions themselves (stack.txt "game:" frames).

It needs sentry-cli (https://docs.sentry.io/cli/; on the PATH, or SENTRY_CLI=<its path>) and an
auth token allowed to upload (Sentry: Settings > Auth Tokens, an organization token), in
SENTRY_AUTH_TOKEN or sentry-cli's own config (~/.sentryclirc, "sentry-cli login"). Without
either it says so and does nothing, exit code 0: a release isn't held up by it (upload later by
running this with the same files).

https://docs.sentry.io/platforms/native/data-management/debug-files/upload/
"""
import argparse
import os
import shutil
import subprocess
import sys


def find_cli():
    """sentry-cli: SENTRY_CLI, else the PATH; None if there is none."""
    env = os.environ.get('SENTRY_CLI')
    if env and os.path.exists(env):
        return env
    return shutil.which('sentry-cli')


def has_token():
    """An auth token: SENTRY_AUTH_TOKEN, or sentry-cli's config file in the home folder."""
    if os.environ.get('SENTRY_AUTH_TOKEN'):
        return True
    rc = os.path.join(os.path.expanduser('~'), '.sentryclirc')
    return os.path.exists(rc) and 'token' in open(rc, encoding='utf-8', errors='replace').read()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('files', nargs='+', help='debug files: .pdb and .exe, or unstripped ELF files')
    ap.add_argument('--org', default='joseph-maxwell', help="the Sentry organization's slug")
    ap.add_argument('--project', default='recomparch', help="the Sentry project's slug")
    a = ap.parse_args()
    cli = find_cli()
    if not cli:
        print('sentry_symbols: sentry-cli not found (PATH or SENTRY_CLI): the debug files were not uploaded')
        return 0
    if not has_token():
        print('sentry_symbols: no Sentry auth token (SENTRY_AUTH_TOKEN or ~/.sentryclirc): the debug files were '
              'not uploaded')
        return 0
    files = [f for f in a.files if os.path.exists(f)]
    for f in a.files:
        if f not in files:
            print(f'sentry_symbols: {f} is missing (skipped)')
    if not files:
        return 1
    args = [cli, 'debug-files', 'upload', '--org', a.org, '--project', a.project] + files
    print('sentry_symbols: ' + ' '.join(os.path.basename(x) if i == 0 else x for i, x in enumerate(args)), flush=True)
    code = subprocess.run(args).returncode
    if code:
        print(f'sentry_symbols: sentry-cli failed (exit code {code})')
    return code


if __name__ == '__main__':
    sys.exit(main())
