# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/fetch_cores.py, without the network: a patch file with CRLF line ends (an old checkout
or an editor made it so) hashes and applies the same as its LF form, and the file itself is
never rewritten."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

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


if __name__ == '__main__':
    unittest.main()
