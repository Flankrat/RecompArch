# SPDX-License-Identifier: GPL-3.0-or-later
"""The packaging scripts give the build the release's version (RECOMP_VERSION, read by tools/version.cmake).

A release is packaged before its tag exists. When the build took its version from git describe
instead, v0.1.52 called itself v0.1.51-10-gb56f84e and its players were offered v0.1.52 again after
every update (Sentry RECOMPARCH-B). These checks read the scripts themselves (nothing is built):
  * package_all.ps1 -Release: the version is set in the cmd that runs cmake (both builds), and not in
    the PowerShell session's environment, where it would stay after a run in a developer's window.
  * package_linux_hub.sh -v: exported after the options are read and before the build; run for real
    (its first lines only) where bash is at hand.
  * package_android.sh -v: passed to the build's cmake --build.
  * docs/signed-updates.md gives the version to all three.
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
        # an assignment to $env:RECOMP_VERSION would outlive the script in the caller's window
        self.assertIsNone(re.search(r'\$env:RECOMP_VERSION\s*=', self.text, re.I))


class LinuxHubSh(unittest.TestCase):
    def setUp(self):
        self.lines = read('tools', 'package_linux_hub.sh').splitlines()

    def index(self, pred, what):
        for i, l in enumerate(self.lines):
            if pred(l.strip()):
                return i
        self.fail('package_linux_hub.sh: no ' + what)

    def test_exported_between_options_and_build(self):
        opts_done = self.index(lambda l: l == 'done', 'end of the options loop')
        export = self.index(lambda l: l == 'export RECOMP_VERSION=$version', 'export RECOMP_VERSION=$version')
        build = self.index(lambda l: l.startswith('cmake --build'), 'cmake --build')
        self.assertLess(opts_done, export)
        self.assertLess(export, build)

    @unittest.skipIf(os.name == 'nt' or not shutil.which('bash'), 'needs a POSIX bash')
    def test_v_option_reaches_the_environment(self):
        export = self.index(lambda l: l == 'export RECOMP_VERSION=$version', 'export RECOMP_VERSION=$version')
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
        self.assertIn('v) version=$OPTARG', text)
        self.assertRegex(text, r'RECOMP_VERSION="\$version" cmake --build ')


class SignedUpdatesDoc(unittest.TestCase):
    def test_all_three_get_the_version(self):
        text = read('docs', 'signed-updates.md')
        self.assertIn('tools/package_all.ps1 -Publish -Hub -Release <version>', text)
        self.assertIn('tools/package_linux_hub.sh -v <version>', text)
        self.assertIn('tools/package_android.sh -v <version without the v>', text)


if __name__ == '__main__':
    unittest.main()
