# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/brawl_arc.py (Brawl .pac archives) and the archive paths in
tools/rel_modules.py ("<archive>:<index>"), on a made-up archive.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import shutil
import struct
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault('RECOMP_GAME', 'brawl')   # game_config needs a game to import
import brawl_arc     # noqa: E402
import rel_modules   # noqa: E402


def rel(mid, filler=b''):
    """A REL header (version 3, 14 sections, section table at 0x4C) and some bytes."""
    return struct.pack('>8I', mid, 0, 0, 14, 0x4C, 0, 0, 3) + bytes(0x40) + filler


def arc(*items):
    """An uncompressed ARC with (index, data) entries."""
    out = bytearray(b'ARC\0' + struct.pack('>HH', 0x0101, len(items)) + bytes(0x38))
    for index, data in items:
        out += struct.pack('>HHI', 1, index, len(data)) + bytes(0x18)
        out += data + bytes(-len(data) & 0x1F)
    return bytes(out)


class BrawlArcTest(unittest.TestCase):
    def test_entries_and_read(self):
        a = arc((5, b'hello'), (18, rel(224)))
        self.assertEqual([(i, len(d)) for i, _, d in brawl_arc.entries(a)], [(5, 5), (18, len(rel(224)))])
        self.assertEqual(brawl_arc.read(a, 5), b'hello')
        self.assertRaises(KeyError, brawl_arc.read, a, 7)
        self.assertEqual(brawl_arc.entries(b'not an archive'), [])

    def test_rel_id(self):
        self.assertEqual(brawl_arc.rel_id(rel(224)), 224)
        self.assertIsNone(brawl_arc.rel_id(b'RFNT' + bytes(0x60)))   # a font, not a module
        self.assertIsNone(brawl_arc.rel_id(b'short'))


class ArchivedModulesTest(unittest.TestCase):
    def setUp(self):
        self.root = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.root)
        os.makedirs(os.path.join(self.root, 'sys'))
        os.makedirs(os.path.join(self.root, 'module'))
        # a loose module that the archive also has (left out), the archive's own, a non-module
        self.loose = rel(27, b'melee')
        open(os.path.join(self.root, 'module', 'sora_melee.rel'), 'wb').write(self.loose)
        open(os.path.join(self.root, 'sys', 'common2.pac'), 'wb').write(
            arc((11, self.loose), (17, b'RFNT' + bytes(0x60)), (18, rel(224, b'core'))))

    def test_archive_paths(self):
        with mock.patch.dict(rel_modules.__dict__):
            from game_config import CONFIG
            with mock.patch.dict(CONFIG, {'module_archives': ['sys/common2.pac', 'sys/missing.pac']}):
                found = rel_modules.archived_files(self.root, ['module/sora_melee.rel'])
        self.assertEqual(found, ['sys/common2.pac:18'])
        self.assertEqual(rel_modules.read_file(self.root, found[0]), rel(224, b'core'))
        self.assertEqual(rel_modules.read_file(self.root, 'module/sora_melee.rel'), self.loose)
        self.assertEqual(rel_modules.cname(found[0]), 'common2_18')
        self.assertEqual(rel_modules.long_name(found[0]), 'sys_common2_18')
        self.assertEqual(rel_modules.cname('module/sora_melee.rel'), 'sora_melee')


if __name__ == '__main__':
    unittest.main()
