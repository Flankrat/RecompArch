# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of tools/rel_link.py on a made-up .rel (no game data): section placement, the .bss,
and each relocation kind against the module itself and against main.dol (module 0).

  python -m unittest discover -s tools/tests -v
"""
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import rel_link  # noqa: E402

BASE, BSS = 0x80800000, 0x80900000


def rel_entry(off, typ, sec, addend):
    return struct.pack('>HBBI', off, typ, sec, addend)


def make_rel():
    """Module 5: section 1 = 0x20 bytes of code at file offset 0x100, section 2 = 0x40 bss."""
    text = bytearray(0x20)
    struct.pack_into('>I', text, 0x00, 0x3C600000)   # lis r3, 0       (HA of bss+0x10)
    struct.pack_into('>I', text, 0x04, 0x38630000)   # addi r3, r3, 0  (LO of bss+0x10)
    struct.pack_into('>I', text, 0x08, 0x48000001)   # bl 0            (to main.dol 0x80001000)
    struct.pack_into('>I', text, 0x0C, 0x00000000)   # .long 0         (main.dol 0x80002000)
    struct.pack_into('>I', text, 0x10, 0x48000001)   # bl 0            (to its own +0x1C)
    struct.pack_into('>I', text, 0x14, 0x00000000)   # .long 0         (own section 1 + 4)
    self_relocs = (rel_entry(0, rel_link.R_DOLPHIN_SECTION, 1, 0) +
                   rel_entry(2, rel_link.R_PPC_ADDR16_HA, 2, 0x10) +
                   rel_entry(4, rel_link.R_PPC_ADDR16_LO, 2, 0x10) +
                   rel_entry(0x0A, rel_link.R_PPC_REL24, 1, 0x1C) +
                   rel_entry(4, rel_link.R_PPC_ADDR32, 1, 4) +
                   rel_entry(0, rel_link.R_DOLPHIN_END, 0, 0))
    main_relocs = (rel_entry(0, rel_link.R_DOLPHIN_SECTION, 1, 0) +
                   rel_entry(8, rel_link.R_PPC_REL24, 0, 0x80001000) +
                   rel_entry(4, rel_link.R_PPC_ADDR32, 0, 0x80002000) +
                   rel_entry(0, rel_link.R_DOLPHIN_END, 0, 0))
    secoff, impoff, reloff, textoff = 0x40, 0x58, 0x68, 0x100
    out = bytearray(textoff + len(text))
    # id, next, prev, numSections, sectionInfoOffset, name, nameSize, version, bssSize,
    # relOffset, impOffset, impSize
    struct.pack_into('>12I', out, 0, 5, 0, 0, 3, secoff, 0, 0, 1, 0x40, reloff, impoff, 16)
    struct.pack_into('>6I', out, secoff, 0, 0, textoff | 1, len(text), 0, 0x40)
    struct.pack_into('>4I', out, impoff, 5, reloff, 0, reloff + len(self_relocs))
    out[reloff:reloff + len(self_relocs) + len(main_relocs)] = self_relocs + main_relocs
    out[textoff:] = text
    return bytes(out)


class RelLinkTest(unittest.TestCase):
    def setUp(self):
        self.m = rel_link.link(make_rel(), BASE, BSS)
        _, self.addr, _, _, self.code = self.m.sections[1]

    def word(self, off):
        return struct.unpack_from('>I', self.code, off)[0]

    def test_sections(self):
        self.assertEqual(self.addr, BASE + 0x100)
        self.assertEqual(self.m.sections[2][1], BSS)      # the .bss goes where OSLink is told
        self.assertIsNone(self.m.sections[2][4])
        begin, end, img = self.m.code_range()
        self.assertEqual((begin, end, len(img)), (BASE + 0x100, BASE + 0x120, 0x20))

    def test_ha_lo_against_own_bss(self):
        target = BSS + 0x10
        self.assertEqual(self.word(0), 0x3C600000 | ((target >> 16) + (1 if target & 0x8000 else 0)))
        self.assertEqual(self.word(4), 0x38630000 | (target & 0xFFFF))

    def test_main_dol_relocations(self):
        p = self.addr + 8
        self.assertEqual(self.word(8), 0x48000001 | ((0x80001000 - p) & 0x03FFFFFC))   # bl keeps its link bit
        self.assertEqual(self.word(0x0C), 0x80002000)

    def test_own_relocations(self):
        self.assertEqual(self.word(0x10), 0x48000001 | (0x0C & 0x03FFFFFC))            # +0x10 -> +0x1C
        self.assertEqual(self.word(0x14), self.addr + 4)

    def test_every_type(self):
        S, P, high, low = 0x8123C678, 0x80004000, 0x48000003, 0x40820003
        for types, before, after in (
                ((1,), 0, S), ((2,), high, 0x4923C67B), ((10,), high, high | S - P & 0x03FFFFFC), ((7, 8, 9), low, 0x4082C67B),
                ((11, 12, 13), low, 0x40828000 | S - P & 0x7FFC | 3), ((201,), low, low)):
            for kind in types:
                data = bytearray(struct.pack('>2I', 1, before))
                rel_link.apply_reloc([0, 8, True, data], 4, kind, S, P)
                self.assertEqual(data.hex(), struct.pack('>2I', 1, after).hex(), kind)
        for kind, target, half in ((3, S, 0xC678), (4, S, 0xC678), (5, S, 0x8123), (6, S, 0x8124), (6, S - 0x8000, 0x8123)):
            data = bytearray(4)
            rel_link.apply_reloc([0, 4, True, data], 2, kind, target, P)
            self.assertEqual(data, struct.pack('>2H', 0, half), kind)
        for kind, pos in ((1, 5), (1, -1), (4, 7), (10, 6), (14, 0), (0, 0)):
            with self.assertRaises(ValueError):
                rel_link.apply_reloc([0, 8, True, bytearray(8)], pos, kind, S, P)
        with self.assertRaises(ValueError):
            rel_link.apply_reloc([0, 8, False, None], 0, 1, S, P)

    def test_other_module_refused(self):
        rel = bytearray(make_rel())
        struct.pack_into('>I', rel, 0x58, 7)   # import from module 7, which isn't loaded
        with self.assertRaises(ValueError):
            rel_link.link(bytes(rel), BASE, BSS)


if __name__ == '__main__':
    unittest.main()
