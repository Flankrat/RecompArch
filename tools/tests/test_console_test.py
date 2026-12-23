# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/console_test/make_test_disc.py: the test program's .dol, disc header and file table
(nothing is compiled here; run_test.py does the whole way)."""
import os
import struct
import sys
import unittest

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, TOOLS)
sys.path.insert(0, os.path.join(TOOLS, 'console_test'))
import make_test_disc as d  # noqa: E402


def elf(sections, entry):
    """A 32-bit big-endian ELF with only what make_dol reads: (address, contents or a size, runnable)."""
    body, headers = b'', [bytes(40)]
    for addr, contents, runnable in sections:
        zero = isinstance(contents, int)
        size = contents if zero else len(contents)
        headers.append(struct.pack('>IIIIII', 0, 8 if zero else 1, 6 if runnable else 3, addr, 0x34 + len(body), size) + bytes(16))
        body += b'' if zero else contents
    head = bytearray(0x34)
    head[:6] = b'\x7fELF\x01\x02'
    struct.pack_into('>III', head, 0x18, entry, 0, 0x34 + len(body))
    struct.pack_into('>HH', head, 0x2E, 40, len(headers))
    return bytes(head) + body + b''.join(headers)


class ConsoleTestDisc(unittest.TestCase):
    def test_dol(self):
        dol = d.make_dol(elf([(0x80003100, b'\x60\0\0\0' * 3, True), (0x80004000, b'data', False),
                              (0x80005000, 0x40, False), (0x80005100, 0x20, False)], 0x80003104))
        word = lambda at: struct.unpack_from('>I', dol, at)[0]   # noqa: E731
        # one code section (slot 0) and one data section (slot 7), each padded to 32 bytes
        self.assertEqual((word(0), word(0x48), word(0x90)), (0x100, 0x80003100, 32))
        self.assertEqual((word(28), word(0x48 + 28), word(0x90 + 28)), (0x120, 0x80004000, 32))
        self.assertEqual(dol[0x120:0x124], b'data')
        # the zeroed area spans both, and the entry point is the program's
        self.assertEqual((word(0xD8), word(0xDC), word(0xE0)), (0x80005000, 0x120, 0x80003104))

    def test_not_an_elf(self):
        with self.assertRaises(ValueError):
            d.make_dol(b'\x7fELF\x02\x01' + bytes(0x40))

    def test_file_table_and_header(self):
        fst = d.make_fst([('a.txt', b'x' * 5), ('b.txt', b'y')], 0x1000)
        self.assertEqual(struct.unpack_from('>III', fst, 0), (0x01000000, 0, 3))
        self.assertEqual(struct.unpack_from('>III', fst, 12), (0, 0x1000, 5))
        self.assertEqual(struct.unpack_from('>III', fst, 24), (6, 0x1020, 1))
        self.assertEqual(fst[36:], b'a.txt\0b.txt\0')
        boot = d.make_boot(0x2460, 0x4000, len(fst))
        self.assertEqual(len(boot), 0x440)
        self.assertEqual(boot[:6].decode(), d.GAME_ID)
        self.assertEqual(struct.unpack_from('>IIII', boot, 0x420), (0x2460, 0x4000, len(fst), len(fst)))

    def test_no_real_game_has_its_id(self):
        with open(os.path.join(os.path.dirname(TOOLS), 'data', 'titles', 'wiitdb-en.txt'), encoding='utf-8') as f:
            self.assertFalse([ln for ln in f if ln.startswith(d.GAME_ID[:4])])


if __name__ == '__main__':
    unittest.main()
