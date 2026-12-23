# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/fetch_cores.py, without the network: a patch file with CRLF line ends (an old checkout
or an editor made it so) hashes and applies the same as its LF form, and the file itself is
never rewritten. Also the pieces cut out of a toolkit's source before the patches (CUTS); a toolkit
with a file list gets the listed files only, with RecompArch's own files, line edits and patches
on; and the repository's list and patches fit together."""
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..'))
import fetch_cores as fc  # noqa: E402

PATCH = (b'diff --git a/a.txt b/a.txt\n'
         b'--- a/a.txt\n'
         b'+++ b/a.txt\n'
         b'@@ -1,2 +1,2 @@\n'
         b' one\n'
         b'-two\n'
         b'+2\n')


class FetchCoresPatchTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def write(self, name, data):
        path = os.path.join(self.dir, name)
        with open(path, 'wb') as f:
            f.write(data)
        return path

    def test_crlf_patch_hashes_like_lf(self):
        lf = self.write('lf.patch', PATCH)
        crlf = self.write('crlf.patch', PATCH.replace(b'\n', b'\r\n'))
        self.assertEqual(fc.file_sha256(lf), fc.file_sha256(crlf))

    def test_patch_file_is_not_rewritten(self):
        crlf_bytes = PATCH.replace(b'\n', b'\r\n')
        crlf = self.write('crlf.patch', crlf_bytes)
        fc.patch_bytes(crlf)
        with open(crlf, 'rb') as f:
            self.assertEqual(f.read(), crlf_bytes)

    @unittest.skipUnless(shutil.which('git'), 'git is needed')
    def test_crlf_patch_applies(self):
        repo = os.path.join(self.dir, 'repo')
        os.makedirs(repo)
        with open(os.path.join(repo, 'a.txt'), 'wb') as f:
            f.write(b'one\ntwo\n')
        subprocess.run(['git', 'init', '-q'], cwd=repo, check=True)
        crlf = self.write('crlf.patch', PATCH.replace(b'\n', b'\r\n'))
        fc.apply_patch(crlf, repo)
        with open(os.path.join(repo, 'a.txt'), 'rb') as f:
            self.assertEqual(f.read(), b'one\n2\n')


class CutTest(unittest.TestCase):
    def cut(self, text, start, end):
        with tempfile.TemporaryDirectory() as root:
            os.mkdir(os.path.join(root, 'src'))
            path = os.path.join(root, 'src', 'a.cpp')
            with open(path, 'wb') as f:
                f.write(text)
            fc.cut(root, 'src/a.cpp', start, end)
            with open(path, 'rb') as f:
                return f.read()

    def test_cut(self):
        text = b'before;\nint table[] = {\n  1, 2\n};\nafter;\n'
        self.assertEqual(self.cut(text, 'int table[] = {', '};\n'), b'before;\nafter;\n')

    def test_a_changed_source_stops_the_fetch(self):
        for text in (b'nothing here', b'int table[] = { 1, 2', b'int table[] = {};\nint table[] = {};\n'):
            with self.assertRaises(SystemExit) as e:
                self.cut(text, 'int table[] = {', '};\n')
            self.assertNotIn('int table', str(e.exception))   # the text itself is never shown

    def test_a_tree_that_was_not_cut_stops_the_fetch(self):
        import test_no_console_keys as keys
        made_up = bytes(range(40, 56))
        with tempfile.TemporaryDirectory() as root:
            for name in [n for n, _, _ in fc.CUTS['rexglue']]:
                path = os.path.join(root, *name.split('/'))
                os.makedirs(os.path.dirname(path), exist_ok=True)
                with open(path, 'w') as f:
                    f.write('nothing\n')
            fc.check_cut('rexglue', root)
            with open(os.path.join(root, 'src', 'filesystem', 'xex.cpp'), 'w') as f:
                f.write(', '.join(f'0x{b:02X}' for b in made_up))
            h = hashlib.sha256(made_up).hexdigest()
            keys.KEYS[h] = 'made up'
            try:
                self.assertRaises(SystemExit, fc.check_cut, 'rexglue', root)
            finally:
                del keys.KEYS[h]
            os.makedirs(os.path.join(root, 'thirdparty', 'excrypt', 'src'))
            open(os.path.join(root, *fc.DROPS['rexglue'][0].split('/')), 'w').close()
            self.assertRaises(SystemExit, fc.check_cut, 'rexglue', root)

    def test_the_stamp_names_what_was_cut(self):
        text = fc.stamp_text(fc.TOOLKITS['rexglue'])
        for name, _, _ in fc.CUTS['rexglue']:
            self.assertIn(f'cut {name} ', text)
        for name in fc.DROPS['rexglue']:
            self.assertIn(f'dropped {name}\n', text)
        self.assertNotIn('cut ', fc.stamp_text(fc.TOOLKITS['xboxrecomp']))


@unittest.skipUnless(shutil.which('git'), 'git is needed')
class ListedFilesTest(unittest.TestCase):
    """A made-up toolkit in a local repository, fetched the way xboxrecomp is."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(self.tmp.cleanup)
        self.repo = os.path.join(self.tmp.name, 'recomparch')
        self.up = os.path.join(self.tmp.name, 'upstream')
        self.cache = os.path.join(self.tmp.name, 'cache')
        self.write(self.up, 'src/a.txt', 'one\ntwo\n')
        self.write(self.up, 'src/b.txt', 'red\nblue\n')
        self.write(self.up, 'src/own.txt', 'theirs\n')
        self.write(self.up, 'tests/unwanted.txt', 'not to be downloaded\n')
        self.git('init', '-q')
        self.git('config', 'uploadpack.allowFilter', 'true')
        self.git('add', '-A')
        self.git('-c', 'user.name=t', '-c', 'user.email=t@example.invalid', '-c', 'commit.gpgsign=false', 'commit', '-qm', 'one')
        self.git('tag', 'v1')
        self.write(self.repo, 'list.txt', '# a comment\nsrc/a.txt   # why\n\nsrc/b.txt\n')
        self.write(self.repo, 'own/src/own.txt', 'ours\r\n')
        self.write(self.repo, 'patches/0001.patch', PATCH.decode().replace('a.txt', 'src/a.txt'))
        self.edits('red', 'green')
        self.kit = {'name': 'kit', 'version': '1', 'url': 'file://' + self.up.replace('\\', '/'), 'tag': 'v1',
                    'commit': self.git('rev-parse', 'HEAD').strip(), 'submodules': False,
                    'patches': 'patches', 'files': 'list.txt', 'overlay': 'own', 'edits': 'edits.json'}

    def write(self, root, rel, text):
        path = os.path.join(root, *rel.split('/'))
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, 'wb') as f:
            f.write(text.encode())

    def git(self, *args):
        return subprocess.run(['git', *args], cwd=self.up, check=True, capture_output=True, text=True).stdout

    def edits(self, old, new):
        self.write(self.repo, 'edits.json', json.dumps(
            [{'file': 'src/b.txt', 'line': 1, 'sha256': hashlib.sha256(old.encode()).hexdigest(), 'text': new}]))

    def fetch(self):
        with mock.patch.object(fc, 'REPO', self.repo), mock.patch.dict(fc.TOOLKITS, {'kit': self.kit}):
            return fc.fetch('kit', self.cache)

    def read(self, folder, rel):
        with open(os.path.join(folder, *rel.split('/')), 'rb') as f:
            return f.read()

    def test_only_the_listed_files_arrive(self):
        out = self.fetch()
        self.assertEqual(self.read(out, 'src/a.txt'), b'one\n2\n')        # patched
        self.assertEqual(self.read(out, 'src/b.txt'), b'green\nblue\n')   # edited
        self.assertEqual(self.read(out, 'src/own.txt'), b'ours\n')         # ours, LF
        self.assertFalse(os.path.exists(os.path.join(out, 'tests')))
        blob = self.git('rev-parse', 'HEAD:tests/unwanted.txt').strip()
        there = subprocess.run(['git', 'cat-file', '--batch-all-objects', '--batch-check=%(objectname)'], cwd=out,
                               capture_output=True, text=True, check=True).stdout.split()
        self.assertNotIn(blob, there)

    def test_a_change_to_the_list_makes_a_new_folder(self):
        first = self.fetch()
        self.write(self.repo, 'list.txt', 'src/a.txt\nsrc/b.txt\nsrc/own.txt\n')
        self.assertNotEqual(self.fetch(), first)

    def test_an_edit_for_another_line_stops_the_fetch(self):
        self.edits('yellow', 'green')
        with self.assertRaises(SystemExit):
            self.fetch()

    def test_a_listed_file_the_toolkit_lacks_stops_the_fetch(self):
        self.write(self.repo, 'list.txt', 'src/a.txt\nsrc/b.txt\nsrc/gone.txt\n')
        with self.assertRaises(SystemExit):
            self.fetch()


class XboxToolkitListTest(unittest.TestCase):
    """cores/xbox/toolkit-files.txt as committed."""

    def test_every_patched_file_is_listed_or_made_by_a_patch(self):
        kit = fc.TOOLKITS['xboxrecomp']
        have = set(fc.wanted_files(kit)) | {rel for rel, _ in fc.overlay_files(kit)}
        for p in fc.patch_files(kit):
            text = fc.patch_bytes(p).decode('utf-8')
            for old, new in re.findall(r'^--- (\S+)\n\+\+\+ (\S+)', text, re.M):
                if old == '/dev/null':
                    have.add(new[2:])
                self.assertIn((old if new == '/dev/null' else new)[2:], have, os.path.basename(p))

    def test_the_overlay_goes_with_its_condition(self):
        # Without the call, "if (!fb_pinned)" would guard the next line: the one that shows the picture.
        path, = (p for p in fc.patch_files(fc.TOOLKITS['xboxrecomp']) if os.path.basename(p).startswith('0030-'))
        text = fc.patch_bytes(path).decode('utf-8')
        self.assertEqual(len(re.findall(r'^-\s+fb_overlay\(\);$', text, re.M)), 2)
        self.assertEqual(len(re.findall(r'^-\s+if \(!fb_pinned\)\n-\s+fb_overlay\(\);$', text, re.M)), 2)
        self.assertNotRegex(text, r'(?m)^[ +].*fb_pinned')

    def test_what_no_build_would_miss_is_listed(self):
        # The licences go into a release "if they are there", and manual_scan.py is loaded only while a game
        # is translated: without this, nobody would notice one missing before a player does.
        files = fc.wanted_files(fc.TOOLKITS['xboxrecomp'])
        for p in ('LICENSE', 'LICENSES/LGPL-2.1.txt', 'NOTICE', 'CONTRIBUTORS.md', 'tools/recomp/manual_scan.py'):
            self.assertIn(p, files)

    def test_no_tests_samples_or_documents(self):
        files = fc.wanted_files(fc.TOOLKITS['xboxrecomp'])
        self.assertEqual(len(files), len(set(files)))
        for p in files:
            self.assertNotRegex(p, r'(^|/)(tests?|docs|cases)/|(^|/)test_')


if __name__ == '__main__':
    unittest.main()
