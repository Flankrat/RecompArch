# SPDX-License-Identifier: GPL-3.0-or-later
"""The files git tracks, for the tests that look through the whole repository (test_no_console_keys.py,
test_no_game_code.py, test_update_keys.py).

They guard against keys and game code in the repository, so "git gave no answer" must never read as "nothing found": in
a checkout (there is a .git) the test fails then. Only a tree without any .git (the build kit) is skipped.
"""
import os
import subprocess
import unittest


def repo_files(root):
    """The tracked files' names ('/' separated)."""
    if not os.path.lexists(os.path.join(root, '.git')):
        raise unittest.SkipTest('not a git checkout')
    try:
        r = subprocess.run(['git', '-C', root, 'ls-files', '-z'], capture_output=True)
        why = r.stderr.decode('utf-8', 'replace').strip()
        names = [os.fsdecode(n) for n in r.stdout.split(b'\0') if n] if r.returncode == 0 else []
    except OSError as e:
        names, why = [], str(e)
    if not names:
        raise AssertionError(f"git can't list the files of this checkout, so NOTHING WAS CHECKED: {why or 'it lists no files'}\n"
                             "(A worktree made by git for Windows can't be read in WSL, nor the other way round: test in a "
                             'clone or worktree made there, or set GIT_DIR and GIT_WORK_TREE.)')
    return names
