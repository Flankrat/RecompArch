# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/sd_image.py: an image made from a folder reads back the same (made-up
files: long and short names, empty and multi-cluster files, nested folders).

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import shutil
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import sd_image   # noqa: E402


class SdImageTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        src = os.path.join(self.dir, 'sd')
        files = {
            'Project+/RSBE01.GCT': b'\x00\xd0\xc0\xde' * 3,
            'Project+/pf/fighter/mario/FitMario00.pac': bytes(range(256)) * 40,   # 10 KiB: 3 clusters
            'Project+/pf/sound/strm/Long music name (Remix).brstm': b'x' * 5000,
            'Project+/empty.txt': b'',
            'README': b'hi',
            'a.b.c': b'dots',
        }
        for p, d in files.items():
            full = os.path.join(src, *p.split('/'))
            os.makedirs(os.path.dirname(full), exist_ok=True)
            with open(full, 'wb') as fp:
                fp.write(d)
        # many files in one folder: its entries take more than one cluster
        for i in range(150):
            with open(os.path.join(src, 'Project+', f'costume number {i:03}.pac'), 'wb') as fp:
                fp.write(bytes([i]))
            files[f'Project+/costume number {i:03}.pac'] = bytes([i])
        self.src, self.files = src, files
        self.image = os.path.join(self.dir, 'sd.raw')

    def test_reads_back(self):
        sd_image.ensure(self.src, self.image, free_mib=1, log=lambda s: None)
        got = {p: d for p, _, d in sd_image.read_tree(self.image)}
        self.assertEqual(got, self.files)

    def test_boot_sector_is_fat32(self):
        sd_image.ensure(self.src, self.image, free_mib=1, log=lambda s: None)
        with open(self.image, 'rb') as fp:
            bs = fp.read(512)
        self.assertEqual(bs[510:512], b'\x55\xaa')
        self.assertEqual(bs[82:90], b'FAT32   ')
        # FAT32 needs at least 65525 clusters
        total = struct.unpack_from('<I', bs, 32)[0]
        self.assertGreaterEqual(total // 8, 65525)

    def test_rebuilt_only_when_the_folder_changes(self):
        log = []
        sd_image.ensure(self.src, self.image, free_mib=1, log=log.append)
        self.assertFalse(sd_image.ensure(self.src, self.image, free_mib=1, log=log.append))
        with open(os.path.join(self.src, 'README'), 'wb') as fp:
            fp.write(b'changed!')
        self.assertTrue(sd_image.ensure(self.src, self.image, free_mib=1, log=log.append))


if __name__ == '__main__':
    unittest.main()
