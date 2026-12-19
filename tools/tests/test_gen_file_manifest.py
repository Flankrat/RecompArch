# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/gen_file_manifest.py on a made-up install folder: only the disc/ folder is
left out (a root file whose name starts with "disc" is listed), a file larger than the 1 MiB
read size gets the right size and SHA-1, and the written lines' exact form and order.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import contextlib
import hashlib
import io
import os
import shutil
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault('RECOMP_GAME', 'brawl')   # game_config needs a game to import
import gen_file_manifest   # noqa: E402

BIG = bytes((k * 7 + (k >> 12)) & 0xFF for k in range((1 << 20) * 3 // 2 + 13))   # 1.5 MiB + 13


class ManifestTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.root = os.path.join(self.dir, 'DATA')
        self.files = {
            'sys/boot.bin': b'RXXE01' + b'\0' * 26,
            'disc.txt': b'listed: a root file, not the disc/ folder\n',
            'discord/notes': b'listed too',
            'disc/header.bin': b'written by the installer',
            'disc/sub/more.bin': b'skipped as well',
            'files/big.bin': BIG,
            'files/empty': b'',
            'files/.hidden': b'h',
        }
        for rel, data in self.files.items():
            path = os.path.join(self.root, *rel.split('/'))
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, 'wb') as fp:
                fp.write(data)

    def expected(self):
        return sorted((rel, len(data), hashlib.sha1(data).hexdigest())
                      for rel, data in self.files.items() if not rel.startswith('disc/'))

    def test_collect(self):
        got = gen_file_manifest.collect(self.root)
        self.assertEqual(got, self.expected())
        paths = [p for p, _, _ in got]
        self.assertIn('disc.txt', paths)
        self.assertIn('discord/notes', paths)
        self.assertFalse(any(p.startswith('disc/') for p in paths))

    def test_collect_order_does_not_depend_on_the_listing(self):
        # NTFS lists names already sorted, so force the opposite order: folders and files reversed
        real_walk = os.walk

        def reversed_walk(top, *args, **kwargs):
            for dirpath, dirs, files in real_walk(top, *args, **kwargs):
                dirs.sort(reverse=True)
                yield dirpath, dirs, sorted(files, reverse=True)

        with mock.patch.object(gen_file_manifest.os, 'walk', reversed_walk):
            got = gen_file_manifest.collect(self.root)
        self.assertEqual(got, self.expected())

    def test_big_file(self):
        self.assertGreater(len(BIG), gen_file_manifest.CHUNK)
        size, sha1 = gen_file_manifest.hash_file(os.path.join(self.root, 'files', 'big.bin'))
        self.assertEqual(size, len(BIG))
        self.assertEqual(sha1, hashlib.sha1(BIG).hexdigest())

    def test_written_file(self):
        out_dir = os.path.join(self.dir, 'recipe')
        os.makedirs(out_dir)
        with mock.patch.object(gen_file_manifest, 'game_file', lambda name: os.path.join(out_dir, name)), \
                contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(gen_file_manifest.main([self.root]), 0)
        with open(os.path.join(out_dir, 'files_rxxe01.inc'), 'rb') as fp:
            text = fp.read().decode('utf-8')
        self.assertNotIn('\r', text)
        lines = text.split('\n')
        self.assertTrue(lines[0].startswith('//'))
        self.assertIn('RXXE01', lines[0])
        self.assertEqual(lines[-1], '')
        self.assertEqual(lines[1:-1], [f'{{ "{p}", {n}ull, "{h}" }},' for p, n, h in self.expected()])
        self.assertIn(f'{{ "files/big.bin", {len(BIG)}ull, "{hashlib.sha1(BIG).hexdigest()}" }},', lines)


if __name__ == '__main__':
    unittest.main()
