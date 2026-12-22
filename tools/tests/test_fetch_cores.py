# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/fetch_cores.py, without the network: a patch file with CRLF line ends (an old checkout
or an editor made it so) hashes and applies the same as its LF form, and the file itself is
never rewritten. Also the pieces cut out of a toolkit's source before the patches (CUTS)."""
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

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


if __name__ == '__main__':
    unittest.main()
