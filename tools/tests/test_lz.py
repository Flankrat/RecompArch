# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of tools/lz.py (Nintendo LZ77 / LZ10) on hand-made streams.

  python -m unittest discover -s tools/tests -v
"""
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import lz  # noqa: E402


class LzTest(unittest.TestCase):
    def test_literals_and_overlapping_copy(self):
        # a b c as literals, then copy 6 bytes from 3 back (overlapping itself), then X
        data = bytes([0x10, 10, 0, 0, 0b00010000, ord('a'), ord('b'), ord('c'), (6 - 3) << 4, 2, ord('X')])
        self.assertEqual(lz.decompress(data), b'abcabcabcX')

    def test_stops_at_size(self):
        data = bytes([0x10, 2, 0, 0, 0, ord('h'), ord('i'), ord('!')])
        self.assertEqual(lz.decompress(data), b'hi')

    def test_detection(self):
        self.assertTrue(lz.is_lz10(bytes([0x10, 10, 0, 0, 0])))
        self.assertFalse(lz.is_lz10(b'\x00\x00\x00\x01rel'))


if __name__ == '__main__':
    unittest.main()
