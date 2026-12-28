# SPDX-License-Identifier: GPL-3.0-or-later
"""cmake/fetch_together.cmake with a repository made here: exactly the files it is told come, as they are in that commit, and nothing
stops the configure when they can't. And the lists that use it: with every file at hand from git, none is downloaded by itself.

  python -m unittest discover -s tools/tests -p test_fetch_together.py -v
"""
import os
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CMAKE, GIT = shutil.which('cmake'), shutil.which('git')
FILES = {'one.c': b'int one;\n', 'in_a_folder/two.h': b'int two;\r\nint three;\n', 'never.bin': b'nobody may fetch this'}


def slashes(path):
    return path.replace('\\', '/')


@unittest.skipUnless(CMAKE and GIT, 'needs cmake and git')
class FetchTogetherTest(unittest.TestCase):
    def setUp(self):
        d = tempfile.TemporaryDirectory(prefix='fetch-together-', ignore_cleanup_errors=True)
        self.addCleanup(d.cleanup)
        self.dir = d.name
        self.repository = os.path.join(self.dir, 'repository')
        os.mkdir(self.repository)
        self.git('init', '-q')
        # (as GitHub does: any commit may be asked for, and a list of files without their contents)
        for name in ('uploadpack.allowFilter', 'uploadpack.allowAnySHA1InWant'):
            self.git('config', name, 'true')
        self.git('config', 'core.autocrlf', 'false')
        self.commit = self.commits(FILES)
        self.commits({'one.c': b'int another;\n'})       # (the newest commit isn't the one that is asked for)

    def git(self, *arguments):
        return subprocess.run([GIT, '-C', self.repository, '-c', 'user.name=t', '-c', 'user.email=t@example.com', *arguments], check=True, capture_output=True, text=True).stdout.strip()

    def commits(self, files):
        for name, content in files.items():
            path = os.path.join(self.repository, name)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, 'wb') as f:
                f.write(content)
        self.git('add', '-A')
        self.git('commit', '-q', '-m', 'x')
        return self.git('rev-parse', 'HEAD')

    def fetch(self, repository, *names):
        """-> what is in the folder afterwards, what CMake said"""
        script = os.path.join(self.dir, 'try.cmake')
        with open(script, 'w', encoding='utf-8') as f:
            f.write(f'include("{slashes(ROOT)}/cmake/fetch_together.cmake")\n'
                    f'recomp_fetch_together("{repository}" {self.commit} "{slashes(self.dir)}/out" {" ".join(names)})\n')
        done = subprocess.run([CMAKE, '-P', script], cwd=self.dir, capture_output=True, text=True, errors='replace')
        self.assertEqual(done.returncode, 0, done.stderr)
        there = {}
        for folder, _, files in os.walk(os.path.join(self.dir, 'out')):
            for name in files:
                with open(os.path.join(folder, name), 'rb') as f:
                    there[slashes(os.path.relpath(os.path.join(folder, name), os.path.join(self.dir, 'out')))] = f.read()
        self.assertFalse(os.path.exists(os.path.join(self.dir, 'fetch-git')))
        return there, done.stdout + done.stderr

    def test_only_what_is_asked_for(self):
        wanted = [name for name in FILES if name != 'never.bin']
        there, said = self.fetch('file:///' + slashes(self.repository).lstrip('/'), *wanted)
        self.assertEqual(there, {name: FILES[name] for name in wanted}, said)
        self.assertNotIn('one by one', said)

    def test_no_repository_there(self):
        there, said = self.fetch('file:///' + slashes(self.dir).lstrip('/') + '/none', 'one.c')
        self.assertEqual(there, {})
        self.assertIn('one by one', said)

    def test_the_lists_use_it(self):
        for name in ('sameboy', 'blastem', 'mesen', 'mesen_fetch'):
            with open(os.path.join(ROOT, 'cmake', name + '.cmake'), encoding='utf-8') as f:
                text = f.read()
            together, alone = text.find('recomp_fetch_together('), text.find('file(DOWNLOAD')
            self.assertTrue(0 < together < alone, name)
            # each file is checked after that, however it came
            self.assertRegex(text[together:], re.compile(r'file\(SHA256 .*?FATAL_ERROR', re.S), name)


if __name__ == '__main__':
    unittest.main()
