# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/sentry_symbols.py: finding a usable, signed-in Sentry CLI, and --require for releases.

v0.1.38 went out without its debug files: packaging ran in a shell opened before SENTRY_CLI was
set, found only a stub "sentry.exe" that says the command was renamed, took it for a CLI with
no sign-in, and skipped the upload with a note. These tests pin down each part of the fix.
"""
import os
import subprocess
import sys
import unittest
from unittest import mock

sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..'))
import sentry_symbols  # noqa: E402


def fake_run(outputs):
    """subprocess.run stand-in: `<cli> --version` prints outputs[cli]; `auth status` succeeds
    only for CLIs whose output starts with a digit (the real one)."""
    def run(args, capture_output=False, text=False, env=None):
        cli = args[0]
        out = outputs.get(cli, '')
        if args[1:] == ['--version']:
            return subprocess.CompletedProcess(args, 0, out, '')
        if args[1:] == ['auth', 'status']:
            return subprocess.CompletedProcess(args, 0 if out[:1].isdigit() else 1, '', '')
        return subprocess.CompletedProcess(args, 0, '', '')
    return run


class CliVersion(unittest.TestCase):
    def test_real_versions(self):
        with mock.patch('subprocess.run', fake_run({'v4': '4.4.0', 'v3': 'sentry-cli 2.58.0'})):
            self.assertEqual(sentry_symbols.cli_version('v4'), '4.4.0')
            self.assertEqual(sentry_symbols.cli_version('v3'), '2.58.0')

    def test_renamed_stub_is_not_a_cli(self):
        # what the stub prints ends in "...it." (no version number)
        with mock.patch('subprocess.run', fake_run({'stub': 'sentry-cli was renamed to sentry: use it.'})):
            self.assertIsNone(sentry_symbols.cli_version('stub'))


class FindClis(unittest.TestCase):
    def test_saved_user_setting_without_process_env(self):
        # a shell started before SENTRY_CLI was saved: the saved value is still found
        env = {k: v for k, v in os.environ.items() if k != 'SENTRY_CLI'}
        with mock.patch.dict(os.environ, env, clear=True), \
             mock.patch.object(sentry_symbols, 'saved_user_env', return_value='real'), \
             mock.patch('shutil.which', return_value=None), \
             mock.patch('os.path.exists', return_value=True), \
             mock.patch('subprocess.run', fake_run({'real': '4.4.0'})):
            self.assertEqual(sentry_symbols.find_clis(), [('real', '4.4.0')])

    def test_stub_on_path_is_skipped(self):
        with mock.patch.dict(os.environ, {'SENTRY_CLI': ''}), \
             mock.patch.object(sentry_symbols, 'saved_user_env', return_value='real'), \
             mock.patch('shutil.which', side_effect=lambda n: 'stub' if n == 'sentry' else None), \
             mock.patch('os.path.exists', return_value=True), \
             mock.patch('subprocess.run', fake_run({'real': '4.4.0', 'stub': 'renamed: use it.'})):
            self.assertEqual(sentry_symbols.find_clis(), [('real', '4.4.0')])


class Require(unittest.TestCase):
    def run_main(self, argv):
        with mock.patch.object(sys, 'argv', ['sentry_symbols.py'] + argv):
            return sentry_symbols.main()

    def test_no_cli_is_a_note_without_require(self):
        with mock.patch.object(sentry_symbols, 'find_clis', return_value=[]):
            self.assertEqual(self.run_main(['x.pdb']), 0)

    def test_no_cli_fails_with_require(self):
        with mock.patch.object(sentry_symbols, 'find_clis', return_value=[]):
            self.assertEqual(self.run_main(['x.pdb', '--require']), 2)

    def test_no_sign_in_fails_with_require(self):
        with mock.patch.object(sentry_symbols, 'find_clis', return_value=[('cli', '4.4.0')]), \
             mock.patch.object(sentry_symbols, 'has_token', return_value=False):
            self.assertEqual(self.run_main(['x.pdb', '--require']), 2)


class OnlyWhenAsked(unittest.TestCase):
    """A test package of Dec 22 2026 uploaded its debug files because a signed-in CLI was there."""

    def script(self, name):
        with open(os.path.join(os.path.dirname(__file__), '..', name), encoding='utf-8-sig') as f:
            return f.read().replace('\r\n', '\n')

    def test_the_windows_package(self):
        s = self.script('package_all.ps1')
        call, gate = s.index("'sentry_symbols.py')"), "($Release -or $UploadSymbols)) {"
        self.assertEqual(s.count("'sentry_symbols.py')"), 1)
        self.assertLess(s.index(gate), call)
        self.assertNotIn('\n    }\n', s[s.index(gate):call])   # still inside that block

    @unittest.skipUnless(os.name == 'posix', 'needs a POSIX shell')
    def test_the_linux_and_android_packages(self):
        for name in ('package_linux_hub.sh', 'package_android.sh'):
            s = self.script(name)
            i = s.index('if [ $upload = 1 ]; then')
            block = s[i:s.index('\nfi\n', i) + 4]
            self.assertEqual(s.count('/tools/sentry_symbols.py" "'), block.count('/tools/sentry_symbols.py" "'), name)
            self.assertIn(' upload=0', s)
            for upload in ('0', '1'):
                r = subprocess.run(['bash', '-c', 'python3() { echo CALLED; }; python=python3; root=x build=x out=x upload=' + upload + '\n' + block],
                                   capture_output=True, text=True)
                self.assertEqual('CALLED' in r.stdout, upload == '1', name)


if __name__ == '__main__':
    unittest.main()
