# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests of tools/rso_link.py on a made-up .rso (no game data): internal relocations against
the .bss, imports found by name, and branches to imports going through the jump stubs.

  python -m unittest discover -s tools/tests -v
"""
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import rso_link  # noqa: E402
from rel_link import R_PPC_ADDR32, R_PPC_ADDR16_HA, R_PPC_ADDR16_LO, R_PPC_REL24  # noqa: E402

BASE, BSS, STUBS = 0x90002000, 0x91000000, 0x90000800
EXPORTS = {'bar': (0x80001000, 0), 'foo': (0x80345678, 1)}   # name: (address, index in the .sel)


def make_rso():
    """Section 1 = 0x10 bytes of code at file offset 0x80, section 2 = 0x20 bytes of .bss;
    imports foo."""
    out = bytearray(0xD0)
    struct.pack_into('>II', out, 8, 3, 0x58)               # 3 sections, table at 0x58
    out[0x20] = 1                                          # prolog (code) section
    struct.pack_into('>IIII', out, 0x30, 0x90, 12, 0x9C, 36)   # internal / external relocations
    struct.pack_into('>III', out, 0x4C, 0xC0, 12, 0xCC)    # imports, their names
    struct.pack_into('>6I', out, 0x58, 0, 0, 0x80, 0x10, 0, 0x20)
    struct.pack_into('>4I', out, 0x80, 0, 0x48000001, 0x3C600000, 0x38630000)   # .long; bl; lis; addi
    struct.pack_into('>III', out, 0x90, 0x80, 2 << 8 | R_PPC_ADDR32, 4)        # .long -> bss + 4
    struct.pack_into('>III', out, 0x9C, 0x84, 0 << 8 | R_PPC_REL24, 0)         # bl foo
    struct.pack_into('>III', out, 0xA8, 0x8A, 0 << 8 | R_PPC_ADDR16_HA, 0)     # lis r3, foo@ha
    struct.pack_into('>III', out, 0xB4, 0x8E, 0 << 8 | R_PPC_ADDR16_LO, 0)     # addi r3, foo@l
    struct.pack_into('>III', out, 0xC0, 0, 0, 0)           # import 0: name at +0
    out[0xCC:0xD0] = b'foo\0'
    return bytes(out)


class RsoLinkTest(unittest.TestCase):
    def setUp(self):
        self.m = rso_link.link(make_rso(), BASE, BSS, EXPORTS, STUBS)
        _, self.addr, _, _, self.code = self.m.sections[1]

    def word(self, off):
        return struct.unpack_from('>I', self.code, off)[0]

    def test_sections(self):
        self.assertEqual(self.addr, BASE + 0x80)
        self.assertEqual(self.m.sections[2][1], BSS)
        self.assertEqual(self.m.code_range()[:2], (BASE + 0x80, BASE + 0x90))

    def test_internal_against_bss(self):
        self.assertEqual(self.word(0), BSS + 4)

    def test_branch_goes_through_stub(self):
        stub = STUBS + rso_link.STUB_SIZE * 1   # foo is export 1
        self.assertEqual(self.word(4), 0x48000001 | ((stub - (self.addr + 4)) & 0x03FFFFFC))

    def test_address_uses_real_symbol(self):
        foo = EXPORTS['foo'][0]
        self.assertEqual(self.word(8) & 0xFFFF, (foo >> 16) + (1 if foo & 0x8000 else 0))
        self.assertEqual(self.word(12) & 0xFFFF, foo & 0xFFFF)

    def test_unknown_import_refused(self):
        with self.assertRaises(ValueError):
            rso_link.link(make_rso(), BASE, BSS, {'bar': (0x80001000, 0)}, STUBS)


if __name__ == '__main__':
    unittest.main()
