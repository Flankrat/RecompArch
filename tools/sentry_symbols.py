#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
r"""Uploads a release's debug files to the project's Sentry, so the crash reports players send
show the program's own functions and source lines instead of bare addresses.

  python tools/sentry_symbols.py FILE... [--org joseph-maxwell] [--project recomparch] [--dry-run] [--require]

--require: no CLI or no sign-in is an error (exit code 2), not a note: release packaging
(package_all.ps1 -Release) uses it, as a release's debug files can only come from its own build.
  python tools/sentry_symbols.py --help

--dry-run: lists what would be uploaded, with each file's debug ID (no token needed).

FILE: what each platform's build makes (the packaging scripts pass them after building a release, or
when asked: package_all.ps1 -UploadSymbols, package_linux_hub.sh / package_android.sh -u):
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


def saved_user_env(name):
    """Windows: the value of a user environment variable as saved in the registry. A program
    started from a shell that was opened before the variable was set (or from another program
    that hands its old environment on) doesn't have it in os.environ; v0.1.38's packaging ran
    in such a shell, found another, signed-out CLI and skipped the upload."""
    if os.name != 'nt':
        return None
    try:
        import winreg
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, 'Environment') as k:
            return os.path.expandvars(winreg.QueryValueEx(k, name)[0])
    except OSError:
        return None


def cli_version(path):
    """The CLI's version ("4.4.0" from v4, "sentry-cli 2.58.0" from v3), or None if it won't run."""
    r = subprocess.run([path, '--version'], capture_output=True, text=True)
    out = (r.stdout + r.stderr).strip()
    version = out.split()[-1] if r.returncode == 0 and out else ''
    # only a real version number: pip's v4 package also installs a stub (sentry-cli.exe, and on
    # the user's PC a sentry.exe in ~/.local/bin) that runs fine and only says the command was
    # renamed; taken for a CLI, it was the one asked for a sign-in, and the upload was skipped
    return version if version[:1].isdigit() else None


def find_clis():
    """Every Sentry CLI there is, as (path, version), in order: SENTRY_CLI (this process's, else
    the user's saved one), then v4's "sentry" and v3's "sentry-cli" on the PATH."""
    candidates = [os.environ.get('SENTRY_CLI'), saved_user_env('SENTRY_CLI'),
                  shutil.which('sentry'), shutil.which('sentry-cli')]
    found, seen = [], set()
    for path in candidates:
        if not path or not os.path.exists(path) or os.path.normcase(path) in seen:
            continue
        seen.add(os.path.normcase(path))
        version = cli_version(path)
        if version:
            found.append((path, version))
    return found


def major_of(version):
    first = version.split('.')[0]
    return int(first) if first.isdigit() else 3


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
    ap.add_argument('--require', action='store_true',
                    help='fail (exit code 2) instead of skipping when there is no CLI or no sign-in: for releases, '
                         "whose crash reports can't be matched with debug files uploaded later from another build")
    a = ap.parse_args()
    # without --require a missing CLI or sign-in is a note and exit code 0 (a developer's
    # package isn't held up by it); with it, an error
    skipped = 2 if a.require else 0
    # a test package nobody will run but its maker (the toolbox's release check, a lane's player
    # test) has no crash reports to match: RECOMP_NO_SYMBOLS=1 leaves Sentry alone
    if os.environ.get('RECOMP_NO_SYMBOLS') == '1':
        print('sentry_symbols: RECOMP_NO_SYMBOLS=1: the debug files were not uploaded')
        return skipped
    clis = find_clis()
    if not clis:
        print('sentry_symbols: Sentry\'s CLI not found ("sentry" or "sentry-cli" on the PATH, or SENTRY_CLI): '
              'the debug files were not uploaded')
        return skipped
    # the first CLI that is signed in (several can be installed, only one signed in)
    cli, version = clis[0]
    if not a.dry_run:
        signed_in = [(p, v) for p, v in clis if has_token(p, major_of(v))]
        if not signed_in:
            print('sentry_symbols: no Sentry auth token (SENTRY_AUTH_TOKEN, ~/.sentryclirc or "sentry auth login") '
                  f'for {", ".join(p for p, _ in clis)}: the debug files were not uploaded')
            return skipped
        cli, version = signed_in[0]
    major = major_of(version)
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
