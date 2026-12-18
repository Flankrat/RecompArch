# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests for tools/lzx.py (LZX decompression, for compressed Xbox 360 executables):
a CAB made by Windows' makecab (verbatim blocks, E8 translation) and hand-made uncompressed
blocks (padding, odd lengths, frames, the limit).

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import base64
import os
import shutil
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import lzx   # noqa: E402

# makecab /D CompressionType=LZX /D CompressionMemory=15 vec.bin vec.cab, where vec.bin is
# vec_input() (made on Windows 11, Dec 2026)
VEC_CAB = base64.b64decode(
    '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')


def vec_input():
    """The file in VEC_CAB: words from a fixed pseudo-random sequence, some of them x86 CALLs
    (E8 and 4 bytes), so the compressor turned on E8 translation."""
    x, out = 12345, bytearray()
    words = [b'mod', b'patch', b'icon', b'recomp', b'xex', b'\xe8\x10\x00\x00\x00',
             b'\xe8\xf0\xff\xff\xff', b' ', b'\n']
    for i in range(1400):
        x = (x * 1103515245 + 12345) & 0x7FFFFFFF
        out += words[(x >> 16) % len(words)]
        if i % 7 == 0:
            out += bytes([(x >> 8) & 255, x & 255])
    return bytes(out)


def stored(blocks, e8_size=None):
    """An LZX stream of uncompressed blocks: the header (E8 translation off, or on with a file
    size), then each block's type and length, 1-16 bits of padding to the next 16-bit word,
    R0-R2 and the bytes (plus a padding byte after an odd block)."""
    out = b''
    for k, data in enumerate(blocks):
        bits = ''
        if k == 0:
            bits = '0' if e8_size is None else '1' + format(e8_size, '032b')
        bits += '011' + format(len(data), '024b')
        bits += '0' * (16 - len(bits) % 16)            # 1-16 bits: a whole word when aligned
        out += b''.join(struct.pack('<H', int(bits[i:i + 16], 2)) for i in range(0, len(bits), 16))
        out += struct.pack('<III', 1, 1, 1) + data + (b'\0' if len(data) & 1 else b'')
    return out


class LzxTest(unittest.TestCase):
    def test_makecab_vector(self):
        folder = tempfile.mkdtemp()
        try:
            path = os.path.join(folder, 'vec.cab')
            with open(path, 'wb') as fp:
                fp.write(VEC_CAB)
            name, data = lzx.cab_first_file(path)
        finally:
            shutil.rmtree(folder)   # this test's own temporary folder
        self.assertEqual(name, 'vec.bin')
        self.assertEqual(data, vec_input())

    def test_uncompressed_blocks(self):
        # an odd block crossing the 32 KB frame end, then a second block after the pad byte
        a = bytes(range(256)) * 160 + b'odd'
        b = b'second'
        self.assertEqual(lzx.decompress(stored([a, b]), 16, len(a) + len(b)), a + b)
        # with the E8 header's 32 bits in front of the block header
        self.assertEqual(lzx.decompress(stored([b'xy'], e8_size=0x1000), 15, 2), b'xy')

    def test_limit(self):
        data = bytes(range(256)) * 300
        out = lzx.decompress(stored([data]), 17, len(data), limit=100)
        self.assertEqual(out, data[:100])

    def test_e8_translation(self):
        data = bytearray(64)
        data[0x10:0x15] = b'\xe8' + struct.pack('<i', -0x40)   # before the file's start: kept
        data[0x20:0x25] = b'\xe8' + struct.pack('<i', 0x100)   # 0x100 - 0x20 = 0xE0
        data[0x30:0x35] = b'\xe8' + struct.pack('<i', -0x20)   # negative: plus the file size
        out = lzx.decompress(stored([bytes(data)], e8_size=0x1000), 15, len(data))
        self.assertEqual(struct.unpack_from('<i', out, 0x11)[0], -0x40)
        self.assertEqual(struct.unpack_from('<i', out, 0x21)[0], 0xE0)
        self.assertEqual(struct.unpack_from('<i', out, 0x31)[0], -0x20 + 0x1000)

    def test_bad_input(self):
        with self.assertRaises(lzx.LzxError):
            lzx.decompress(b'\x00\x00\x00\x00', 14, 10)        # not an LZX window size
        with self.assertRaises(lzx.LzxError):
            lzx.decompress(stored([b'abc'])[:8], 15, 3)        # cut short


if __name__ == '__main__':
    unittest.main()
