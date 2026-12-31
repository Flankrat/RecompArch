# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of tools/lz.py (Nintendo LZ77 / LZ10) on hand-made streams.

  python -m unittest discover -s tools/tests -v
"""
import os
import random
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import lz  # noqa: E402
import yaz0  # noqa: E402


def stream(rng, kind, size):
    """(a random packed file of a kind, what it holds, worked out byte by byte)."""
    body, out = bytearray(), bytearray()
    while len(out) < size:
        flags = rng.choice((0, 255, rng.randrange(256)))
        body.append(flags)
        for bit in range(7, -1, -1):
            if (flags >> bit & 1) == (kind == 'yaz0') or not out:
                if (flags >> bit & 1) != (kind == 'yaz0'):      # (nothing to copy yet: a byte as it is)
                    flags ^= 1 << bit
                    body[-1 - (7 - bit)] = flags
                body.append(rng.randrange(256))
                out.append(body[-1])
                continue
            back = min(rng.choice((1, 2, 3, 17, 18, 100, 4096)), len(out))
            far = back - 1
            n = rng.choice({'yaz0': (3, 17, 18, 273), 'lz10': (3, 18), 'lz11': (3, 16, 17, 272, 273, 900)}[kind])
            if kind == 'yaz0':
                body += bytes([far >> 8, far & 255, n - 0x12]) if n > 17 else bytes([n - 2 << 4 | far >> 8, far & 255])
            elif kind == 'lz10' or n < 17:
                body += bytes([n - (3 if kind == 'lz10' else 1) << 4 | far >> 8, far & 255])
            else:
                v, long = (n - 0x111, True) if n > 272 else (n - 0x11, False)
                body += bytes([0x10 | v >> 12, v >> 4 & 255] if long else [v >> 4]) + bytes([(v & 15) << 4 | far >> 8, far & 255])
            for _ in range(n):
                out.append(out[-back])
    head = b'Yaz0' + struct.pack('>I', size) + bytes(8) if kind == 'yaz0' else bytes([int(kind[2:]) + 6]) + size.to_bytes(3, 'little')
    return head + bytes(body), bytes(out[:size])


class LzTest(unittest.TestCase):
    def test_literals_and_overlapping_copy(self):
        # a b c as literals, then copy 6 bytes from 3 back (overlapping itself), then X
        data = bytes([0x10, 10, 0, 0, 0b00010000, ord('a'), ord('b'), ord('c'), (6 - 3) << 4, 2, ord('X')])
        self.assertEqual(lz.decompress(data), b'abcabcabcX')

    def test_random_streams(self):
        for seed in range(150):
            rng = random.Random(seed)
            for kind, unpack in ('yaz0', yaz0.decompress), ('lz10', lz.decompress), ('lz11', lz.decompress):
                size = rng.choice((1, 7, 8, 9, 16, 700))
                packed, want = stream(rng, kind, size)
                self.assertEqual(unpack(packed), want, (seed, kind))
                if kind != 'yaz0':
                    self.assertEqual(lz.decompress(packed, 13), want[:13])
        with self.assertRaisesRegex(ValueError, r'cut off \(5 of 8 bytes\)'):
            yaz0.decompress(b'Yaz0' + struct.pack('>I', 8) + bytes(8) + b'\xffabcde')
        with self.assertRaises(IndexError):
            lz.decompress(b'\x10\x08\0\0\0abcde')

    def test_stops_at_size(self):
        data = bytes([0x10, 2, 0, 0, 0, ord('h'), ord('i'), ord('!')])
        self.assertEqual(lz.decompress(data), b'hi')

    def test_detection(self):
        self.assertTrue(lz.is_lz10(bytes([0x10, 10, 0, 0, 0])))
        self.assertFalse(lz.is_lz10(b'\x00\x00\x00\x01rel'))


if __name__ == '__main__':
    unittest.main()
