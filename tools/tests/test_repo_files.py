# SPDX-License-Identifier: GPL-3.0-or-later
"""The tests that look through the repository for keys and game code fail when git can't tell them the files, and are
skipped only in a tree without .git (repo_files.py).

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import repo_files  # noqa: E402
import test_no_console_keys  # noqa: E402
import test_no_game_code  # noqa: E402
import test_update_keys  # noqa: E402

GUARDS = [(test_no_console_keys, test_no_console_keys.NoConsoleKeysTest('test_repository_holds_no_key')),
          (test_no_game_code, test_no_game_code.NoGameCodeTest('test_repository')),
          (test_update_keys, test_update_keys.UpdateKeys('test_no_private_key'))]


class RepoFilesTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = folder.name
        # (GIT_DIR would answer for the made-up trees here)
        env = mock.patch.dict(os.environ)
        env.start()
        self.addCleanup(env.stop)
        for name in ('GIT_DIR', 'GIT_WORK_TREE'):
            os.environ.pop(name, None)

    def broken_worktree(self):
        # as git in WSL sees a worktree made by git for Windows: a .git file with a path that isn't there
        with open(os.path.join(self.root, '.git'), 'w', encoding='utf-8') as f:
            f.write('gitdir: C:/not/there/.git/worktrees/made-up\n')

    @unittest.skipUnless(shutil.which('git'), 'git is needed')
    def test_a_worktree_git_cannot_read_fails(self):
        self.broken_worktree()
        with self.assertRaisesRegex(AssertionError, r'NOTHING WAS CHECKED: (?!it lists no files)\w'):
            repo_files.repo_files(self.root)

    def test_a_checkout_without_the_git_program_fails(self):
        self.broken_worktree()
        with mock.patch.object(subprocess, 'run', side_effect=FileNotFoundError('no git here')):
            with self.assertRaisesRegex(AssertionError, 'NOTHING WAS CHECKED: no git here'):
                repo_files.repo_files(self.root)

    @unittest.skipUnless(shutil.which('git'), 'git is needed')
    def test_a_checkout_without_files_fails(self):
        subprocess.run(['git', 'init', '-q', self.root], check=True, capture_output=True)
        with self.assertRaisesRegex(AssertionError, 'NOTHING WAS CHECKED: it lists no files'):
            repo_files.repo_files(self.root)

    def test_every_guard_fails_in_a_checkout_and_skips_without_one(self):
        for module, guard in GUARDS:
            with self.subTest(guard=guard.id()), mock.patch.object(module, 'ROOT', self.root):
                result = unittest.TestResult()
                guard.run(result)
                self.assertEqual((len(result.skipped), len(result.failures), len(result.errors)), (1, 0, 0))
        self.broken_worktree()
        for module, guard in GUARDS:
            with self.subTest(guard=guard.id()), mock.patch.object(module, 'ROOT', self.root):
                result = unittest.TestResult()
                guard.run(result)
                self.assertEqual((len(result.skipped), len(result.failures), len(result.errors)), (0, 1, 0))
                self.assertIn('NOTHING WAS CHECKED', result.failures[0][1])


if __name__ == '__main__':
    unittest.main()
