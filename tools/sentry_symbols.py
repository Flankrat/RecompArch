#!/usr/bin/env python3
r"""Uploads a release's debug files to the project's Sentry, so the crash reports players send
show the program's own functions and source lines instead of bare addresses.

  python tools/sentry_symbols.py FILE... [--org joseph-maxwell] [--project recomparch] [--dry-run]
  python tools/sentry_symbols.py --help

--dry-run: lists what would be uploaded, with each file's debug ID (no token needed).

FILE: what each platform's build makes (the packaging scripts pass them after building):
  Windows  build/pub-hub/out/RecompArch.exe and RecompArch.pdb (the .pdb holds the symbols,
           the .exe the unwind tables Sentry needs to walk a minidump's stack)
  Linux    the RecompArch executable before it is stripped (tools/package_linux_hub.sh)
  Android  librecomparch.so before it is stripped (tools/package_android.sh)
A Linux or Android build made in WSL can also be uploaded from Windows, where the CLI may
already be signed in: pass its files as \\wsl.localhost\<distribution>\<path>.

How Sentry matches them: a Windows crash report carries a minidump, which lists every loaded
file with its CodeView ID (the PDB's GUID and age); a Linux or Android one carries stack.txt,
whose images have the GNU build ID (runtime/platform/modules.h; CMakeLists.txt links the
Linux program with --build-id). Sentry looks for an uploaded debug file with the same ID, so
each release's files must be uploaded once, from the very build that is published: a rebuild
gets new IDs. The game's own code (the library built on the player's PC) has no debug files
anywhere; reports name its functions themselves (stack.txt "game:" frames).

It needs Sentry's CLI: v4's "sentry" command or v3's "sentry-cli" (https://cli.sentry.dev/; on
the PATH, or SENTRY_CLI=<its path>; pip install sentry-cli installs both names, but v4's
sentry-cli only says it was renamed, so "sentry" is looked for first), and an auth token
allowed to upload (Sentry: Settings > Auth Tokens, an organization token) in SENTRY_AUTH_TOKEN,
in ~/.sentryclirc ([auth] token=...), or stored by "sentry auth login". Without the CLI or a
token it says so and does nothing, exit code 0: a release isn't held up by it (upload later by
running this with the same files).

https://docs.sentry.io/platforms/native/data-management/debug-files/upload/
"""
import argparse
import os
import shutil
import subprocess
import sys


def find_cli():
    """(path, version) of Sentry's CLI: SENTRY_CLI, else v4's "sentry", else v3's "sentry-cli" on
    the PATH; (None, None) if there is none."""
    env = os.environ.get('SENTRY_CLI')
    candidates = [env] if env and os.path.exists(env) else []
    candidates += [p for p in (shutil.which('sentry'), shutil.which('sentry-cli')) if p]
    for path in candidates:
        r = subprocess.run([path, '--version'], capture_output=True, text=True)
        out = (r.stdout + r.stderr).strip()
        if r.returncode == 0 and out:
            # "4.4.0" (v4) or "sentry-cli 2.58.0" (v3)
            return path, out.split()[-1]
    return None, None


def has_token(cli, major):
    """An auth token: SENTRY_AUTH_TOKEN, the CLI's config file, or (v4) a stored login."""
    if os.environ.get('SENTRY_AUTH_TOKEN'):
        return True
    rc = os.path.join(os.path.expanduser('~'), '.sentryclirc')
    if os.path.exists(rc) and 'token' in open(rc, encoding='utf-8', errors='replace').read():
        return True
    if major >= 4:
        return subprocess.run([cli, 'auth', 'status'], capture_output=True).returncode == 0
    return False


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('files', nargs='+', help='debug files: .pdb and .exe, or unstripped ELF files')
    ap.add_argument('--org', default='joseph-maxwell', help="the Sentry organization's slug")
    ap.add_argument('--project', default='recomparch', help="the Sentry project's slug")
    ap.add_argument('--dry-run', action='store_true', help='list what would be uploaded (no token needed)')
    a = ap.parse_args()
    cli, version = find_cli()
    if not cli:
        print('sentry_symbols: Sentry\'s CLI not found ("sentry" or "sentry-cli" on the PATH, or SENTRY_CLI): '
              'the debug files were not uploaded')
        return 0
    major = int(version.split('.')[0]) if version.split('.')[0].isdigit() else 3
    if not a.dry_run and not has_token(cli, major):
        print('sentry_symbols: no Sentry auth token (SENTRY_AUTH_TOKEN, ~/.sentryclirc or "sentry auth login"): '
              'the debug files were not uploaded')
        return 0
    files = [f for f in a.files if os.path.exists(f)]
    for f in a.files:
        if f not in files:
            print(f'sentry_symbols: {f} is missing (skipped)')
    if not files:
        return 1
    # the organization and project: v4 takes them from the environment (SENTRY_ORG,
    # SENTRY_PROJECT), v3 from flags
    env = dict(os.environ, SENTRY_ORG=a.org, SENTRY_PROJECT=a.project)
    args = [cli, 'debug-files', 'upload'] + (['--no-upload'] if a.dry_run else [])
    if major < 4:
        args += ['--org', a.org, '--project', a.project]
    args += files
    print(f'sentry_symbols: {os.path.basename(cli)} {version}: ' + ' '.join(args[1:]), flush=True)
    code = subprocess.run(args, env=env).returncode
    if code:
        print(f'sentry_symbols: the upload failed (exit code {code})')
    return code


if __name__ == '__main__':
    sys.exit(main())
