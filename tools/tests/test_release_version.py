# SPDX-License-Identifier: GPL-3.0-or-later
"""The packaging scripts give the build the release's version (RECOMP_VERSION, read by tools/version.cmake).

A release is packaged before its tag exists. When the build took its version from git describe
instead, v0.1.52 called itself v0.1.51-10-gb56f84e and its players were offered v0.1.52 again after
every update (Sentry RECOMPARCH-B). These checks read the scripts themselves (nothing is built):
  * package_all.ps1 -Release: the version is set in the cmd that runs cmake (both builds), and not in
    the PowerShell session's environment ($env:, [Environment]::SetEnvironmentVariable or the env:
    drive), where it would stay after a run in a developer's window.
  * package_linux_hub.sh -v: a getopts option with a value, exported after the options are read and
    before the build; run for real (its first lines only) where bash is at hand.
  * package_android.sh -v: a getopts option with a value, passed to the build's cmake --build.
  * docs/signed-updates.md gives the version to all three.
Run: python -m unittest tools/tests/test_release_version.py (from the repository's root).
"""
import os
import re
import shutil
import subprocess
import tempfile
import unittest

TOOLS = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
ROOT = os.path.join(TOOLS, '..')


def read(*parts):
    with open(os.path.join(ROOT, *parts), encoding='utf-8') as f:
        return f.read()


class PackageAllPs1(unittest.TestCase):
    def setUp(self):
        self.text = read('tools', 'package_all.ps1')

    def test_release_sets_version_for_cmd_only(self):
        # $versionEnv is made from -Release inside its if, and is empty otherwise
        m = re.search(r"\$versionEnv = ''\s*\nif \(\$Release\) \{(.*?)\n\}", self.text, re.S)
        self.assertIsNotNone(m, "package_all.ps1: no `$versionEnv = ''` followed by `if ($Release) {`")
        self.assertIn('$versionEnv = "set `"RECOMP_VERSION=$Release`" && "', m.group(1))

    def test_every_cmake_build_gets_it(self):
        calls = [l for l in self.text.splitlines() if 'cmd /d /c' in l and 'cmake -S' in l]
        self.assertGreaterEqual(len(calls), 2)   # the games' and the hub's
        for line in calls:
            self.assertIn('cmd /d /c "$versionEnv cmake -S', line)
            # one cmd for configure and build: the build step (where version.cmake runs) sees it too
            self.assertIn('&& cmake --build', line)

    def test_session_environment_untouched(self):
        # setting RECOMP_VERSION in the PowerShell session would outlive the script in the caller's window,
        # whichever way it is written: $env:X = ... or ${env:X} = ... (also +=), [Environment]::SetEnvironmentVariable('X', ...),
        # or the env: drive (Set-Item / New-Item / Set-Content and their short names)
        ways = [
            r'\$\{?env:RECOMP_VERSION\}?\s*[+]?=',
            r'\[(System\.)?Environment\]::SetEnvironmentVariable\(\s*[\'"]RECOMP_VERSION[\'"]',
            r'\b(Set-Item|New-Item|Set-Content|si|ni|sc)\b[^\n]*env:[\\/]?RECOMP_VERSION\b',
        ]
        for way in ways:
            self.assertIsNone(re.search(way, self.text, re.I), 'package_all.ps1 sets RECOMP_VERSION in the session: ' + way)

    def test_session_check_catches_every_way(self):
        # the check above, run on lines that each set it in the session (each must be caught)
        planted = ['$env:RECOMP_VERSION = $Release', '$Env:recomp_version="v1"',
                   '${env:RECOMP_VERSION} = $Release', '$env:RECOMP_VERSION += "-rc"',
                   "[Environment]::SetEnvironmentVariable('RECOMP_VERSION', $Release)",
                   '[System.Environment]::SetEnvironmentVariable( "RECOMP_VERSION", $Release, "Process")',
                   'Set-Item -Path env:RECOMP_VERSION -Value $Release', 'Set-Item Env:\\RECOMP_VERSION $Release',
                   'New-Item -Path Env:/RECOMP_VERSION -Value $Release']
        for line in planted:
            saved = self.text
            self.text = saved + '\n' + line + '\n'
            try:
                with self.assertRaises(AssertionError, msg='not caught: ' + line):
                    self.test_session_environment_untouched()
            finally:
                self.text = saved


class LinuxHubSh(unittest.TestCase):
    def setUp(self):
        self.lines = read('tools', 'package_linux_hub.sh').splitlines()

    def index(self, pred, what):
        for i, l in enumerate(self.lines):
            if pred(l.strip()):
                return i
        self.fail('package_linux_hub.sh: no ' + what)

    def export_line(self):
        # export RECOMP_VERSION=$version, quoted or not, braces or not, any spacing
        return self.index(lambda l: EXPORT.fullmatch(l) is not None, 'export RECOMP_VERSION=$version')

    def test_v_is_an_option(self):
        self.assertIsNotNone(getopts_takes_v('\n'.join(self.lines)), 'package_linux_hub.sh: getopts has no "v:"')
        self.assertTrue(any(VERSION_ARG.search(l) for l in self.lines), 'package_linux_hub.sh: no v) version=$OPTARG')

    def test_exported_between_options_and_build(self):
        opts_done = self.index(lambda l: re.fullmatch(r'done\b.*', l) is not None, 'end of the options loop')
        export = self.export_line()
        build = self.index(lambda l: re.match(r'cmake\s+--build\b', l) is not None, 'cmake --build')
        self.assertLess(opts_done, export)
        self.assertLess(export, build)

    def test_export_forms_accepted(self):
        for line in ['export RECOMP_VERSION=$version', 'export RECOMP_VERSION="$version"',
                     'export  RECOMP_VERSION="${version}"', 'export RECOMP_VERSION=$version   # for version.cmake']:
            self.assertIsNotNone(EXPORT.fullmatch(line.strip()), line)
        for line in ['export RECOMP_VERSION=', 'export RECOMP_VERSION=dev', '# export RECOMP_VERSION=$version',
                     'RECOMP_VERSION=$version']:
            self.assertIsNone(EXPORT.fullmatch(line.strip()), line)

    @unittest.skipIf(os.name == 'nt' or not shutil.which('bash'), 'needs a POSIX bash')
    def test_v_option_reaches_the_environment(self):
        export = self.export_line()
        # the script up to its export, then what a child process (cmake) would see
        head = '\n'.join(self.lines[:export + 1]) + '\nbash -c \'printf %s "$RECOMP_VERSION"\'\n'
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, 'head.sh')
            with open(path, 'w', encoding='utf-8') as f:
                f.write(head)
            env = {k: v for k, v in os.environ.items() if k != 'RECOMP_VERSION'}
            out = subprocess.run(['bash', path, '-v', 'v9.8.7'], capture_output=True, text=True, env=env)
            self.assertEqual(out.returncode, 0, out.stderr)
            self.assertEqual(out.stdout, 'v9.8.7')


class AndroidSh(unittest.TestCase):
    def test_version_passed_to_build(self):
        text = read('tools', 'package_android.sh')
        # -v must be one of getopts' letters (with its ':'), or `v)` is never reached
        self.assertIsNotNone(getopts_takes_v(text), 'package_android.sh: getopts has no "v:"')
        self.assertRegex(text, VERSION_ARG)
        self.assertRegex(text, r'RECOMP_VERSION=("\$\{?version\}?"|\$\{?version\}?)\s+cmake\s+--build\s')

    def test_getopts_check(self):
        self.assertIsNotNone(getopts_takes_v('while getopts "v:n:k:t:o:suxh" o; do'))
        self.assertIsNotNone(getopts_takes_v("while getopts 'n:v:h' o; do"))
        self.assertIsNone(getopts_takes_v('while getopts "n:k:t:o:suxh" o; do'))   # v dropped
        self.assertIsNone(getopts_takes_v('while getopts "vn:k:" o; do'))           # v without its value
        self.assertIsNone(getopts_takes_v('while getopts "n:k:" o; do # v: version'))


# export RECOMP_VERSION=$version (quotes, braces, spacing and a trailing comment allowed)
EXPORT = re.compile(r'export\s+RECOMP_VERSION=("\$\{?version\}?"|\$\{?version\}?)\s*(#.*)?')
# the getopts case that keeps -v's value
VERSION_ARG = re.compile(r'\bv\)\s*version="?\$\{?OPTARG\}?"?\s*;;')


def getopts_takes_v(text):
    """The getopts option string, when it has a 'v' followed by ':' (v takes a value); else None."""
    m = re.search(r'\bgetopts\s+(["\']?)([A-Za-z:]+)\1\s', text)
    if not m:
        return None
    letters = m.group(2)
    return letters if re.search(r'v:', letters) else None


class SignedUpdatesDoc(unittest.TestCase):
    def test_all_three_get_the_version(self):
        text = read('docs', 'signed-updates.md')
        self.assertIn('tools/package_all.ps1 -Publish -Hub -Release <version>', text)
        self.assertIn('tools/package_linux_hub.sh -v <version>', text)
        self.assertIn('tools/package_android.sh -v <version without the v>', text)


if __name__ == '__main__':
    unittest.main()
