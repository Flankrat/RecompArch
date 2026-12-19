# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/dol.py's search for a program stored inside a main.dol section
(embedded_dol: Rogue Squadron II keeps one as it is, Rogue Squadron III zlib-compressed), on
made-up DOLs.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import struct
import sys
import unittest
import zlib

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from dol import Dol, embedded_dol   # noqa: E402


def make_dol(sections, bss=(0, 0), entry=0):
    """A DOL with sections [(index, address, bytes)] (index 0-6 text, 7-17 data)."""
    offs, addrs, sizes = [0] * 18, [0] * 18, [0] * 18
    body = b''
    for i, addr, data in sections:
        offs[i] = 0x100 + len(body)
        addrs[i] = addr
        sizes[i] = len(data)
        body += data
    head = struct.pack('>18I18I18I3I', *offs, *addrs, *sizes, bss[0], bss[1], entry)
    return head + b'\0' * (0x100 - len(head)) + body


CODE = struct.pack('>4I', 0x7C0802A6, 0x9421FFF0, 0x38210010, 0x4E800020)   # a tiny function
INNER = make_dol([(0, 0x7FC00000, CODE * 8), (7, 0x7FD00000, b'\x11' * 64)], entry=0)


class EmbeddedDolTest(unittest.TestCase):
    def test_raw_in_text(self):
        # Rogue Squadron II: the program as it is, in main.dol's text section 2
        outer = make_dol([(0, 0x80003100, CODE * 4), (2, 0x80100000, INNER)], entry=0x80003100)
        d = Dol(outer)
        held = [s for s in d.sections if s.addr == 0x80100000][0]
        self.assertEqual(held.kind, 'data')
        self.assertTrue(held.container)
        inner_text = [s for s in d.text if s.embedded]
        self.assertEqual([(s.addr, s.size) for s in inner_text], [(0x7FC00000, len(CODE) * 8)])
        # stored as it is: its file offset is real (a patch can find its bytes)
        self.assertEqual(outer[inner_text[0].offset:inner_text[0].offset + 16], CODE)
        self.assertEqual(d.read32(0x7FD00000), 0x11111111)
        self.assertEqual([s.addr for s in d.text if not s.embedded], [0x80003100])

    def test_compressed_in_data(self):
        # Rogue Squadron III: compressed size, full size, zlib stream, in a data section
        z = zlib.compress(INNER)
        blob = struct.pack('>2I', len(z), len(INNER)) + z
        blob += b'\0' * (-len(blob) % 32)
        outer = make_dol([(1, 0x80004000, CODE * 4), (7, 0x80200000, blob)], entry=0x80004000)
        d = Dol(outer)
        inner_text = [s for s in d.text if s.embedded]
        self.assertEqual(len(inner_text), 1)
        self.assertEqual(inner_text[0].addr, 0x7FC00000)
        self.assertIsNone(inner_text[0].offset)   # compressed: no place in the file
        self.assertEqual(inner_text[0].data[:16], CODE)

    def test_code_is_not_a_program(self):
        # ordinary code and data never parse as a header with sections inside them
        self.assertIsNone(embedded_dol(CODE * 64))
        self.assertIsNone(embedded_dol(b'\0' * 0x400))
        # a DOL whose sections are in RAM (not virtual memory) isn't one the game runs that way
        self.assertIsNone(embedded_dol(make_dol([(0, 0x80003100, CODE * 8)])))

    def test_plain_dol_unchanged(self):
        d = Dol(make_dol([(0, 0x80003100, CODE * 4), (7, 0x80005000, b'\x22' * 32)], entry=0x80003100))
        self.assertFalse(any(s.embedded or s.container for s in d.sections))
        self.assertEqual(len(d.text), 1)


if __name__ == '__main__':
    unittest.main()
