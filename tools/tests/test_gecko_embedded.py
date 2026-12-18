# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests for tools/gecko.py's handling of a code list built into a disc's main.dol (a
Gecko-patched disc) and of codes into code modules (ModulePlace), on made-up data.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import gecko   # noqa: E402
from dol import Dol   # noqa: E402

GAME = 0x80004000      # the game's code: 0x40 bytes, a blr at +0x10
HANDLER = 0x80001800   # a stand-in code handler (text1)
GCT = 0x80570000       # the code list (data0)
BLR, NOP = 0x4E800020, 0x60000000


def branch(frm, to, link=False):
    return 0x48000000 | ((to - frm) & 0x03FFFFFC) | (1 if link else 0)


def make_dol(gct_lines):
    """A modded-disc DOL: game code with its blr at GAME+0x10 replaced by a branch to the
    handler, the handler, and the .gct in a data section."""
    game = [NOP] * 0x10
    game[4] = branch(GAME + 0x10, HANDLER)          # the hook (was a blr)
    game_b = b''.join(struct.pack('>I', w) for w in game)
    handler = struct.pack('>I', BLR) * 4
    gct = gecko.GCT_MAGIC + b''.join(struct.pack('>II', h, l) for h, l in gct_lines) + struct.pack('>II', 0xF0000000, 0)
    offs, addrs, sizes = [0] * 18, [0] * 18, [0] * 18
    pos = 0x100
    for i, (a, d) in {0: (GAME, game_b), 1: (HANDLER, handler), 7: (GCT, gct)}.items():
        offs[i], addrs[i], sizes[i] = pos, a, len(d)
        pos += len(d)
    hdr = struct.pack('>18I', *offs) + struct.pack('>18I', *addrs) + struct.pack('>18I', *sizes)
    hdr += struct.pack('>3I', 0x80600000, 0x100, GAME)
    return hdr.ljust(0x100, b'\0') + game_b + handler + gct


class EmbeddedTest(unittest.TestCase):
    def setUp(self):
        self.lines = [(0x04004004, 0x38600001),                        # write into the game's code
                      (0xC2004008, 0x00000001), (0x38800002, 0x00000000)]   # insert at GAME+8
        self.raw = make_dol(self.lines)

    def test_found_with_its_hook(self):
        e = gecko.find_embedded(self.raw)
        self.assertEqual(e['gct_addr'], GCT)
        self.assertEqual(e['codes'][0].lines, self.lines)
        self.assertEqual(e['hooks'], [(GAME + 0x10, branch(GAME + 0x10, HANDLER), BLR)])

    def test_unhook_puts_the_blr_back(self):
        e = gecko.find_embedded(self.raw)
        out = gecko.unhook(self.raw, e['hooks'])
        d = Dol(out)
        self.assertEqual(d.read32(GAME + 0x10), BLR)
        self.assertEqual(d.read32(GAME), NOP)

    def test_plain_dol_has_none(self):
        raw = bytearray(self.raw)
        o = raw.find(gecko.GCT_MAGIC)
        raw[o:o + 8] = bytes(8)
        self.assertIsNone(gecko.find_embedded(bytes(raw)))

    def test_insert_runs_from_the_list_in_memory(self):
        e = gecko.find_embedded(self.raw)
        res = gecko.classify(e['codes'], Dol(gecko.unhook(self.raw, e['hooks'])))
        caves = res.caves()
        self.assertEqual(len(caves), 1)
        # its assembly is the third line of the list: GCT + 8 (header) + 2 lines
        self.assertEqual(caves[0][2], GCT + 8 + 8 * 2)


class ModulePlaceTest(unittest.TestCase):
    """Codes written for a module where the game normally puts it (0x80800000)."""

    def setUp(self):
        self.img = struct.pack('>I', NOP) * 0x40
        self.place = gecko.ModulePlace('mod', 0x80800000, 0x81000100, self.img)
        raw = make_dol([])
        self.dol = Dol(raw)

    def code(self, *lines):
        c = gecko.Code('m', list(lines))
        c.gct_addr = GCT
        return [c]

    def test_write_goes_into_the_module(self):
        res = gecko.classify(self.code((0x04800008, 0x38600001)), self.dol, [self.place])
        self.assertEqual(res.module_baked, [('m', 'mod', 0x81000108, struct.pack('>I', 0x38600001))])
        self.assertFalse(res.runtime)

    def test_branch_out_of_the_module_keeps_its_target(self):
        # "bl 0x80004000" written at 0x80800010: from the stand-in address it must still reach it
        word = branch(0x80800010, GAME, link=True)
        res = gecko.classify(self.code((0x04800010, word)), self.dol, [self.place])
        new = struct.unpack('>I', res.module_baked[0][3])[0]
        self.assertEqual(new, branch(0x81000110, GAME, link=True))

    def test_branch_inside_the_module_is_unchanged(self):
        word = branch(0x80800010, 0x80800020)
        res = gecko.classify(self.code((0x04800010, word)), self.dol, [self.place])
        self.assertEqual(struct.unpack('>I', res.module_baked[0][3])[0], word)

    def test_insert_goes_into_the_module(self):
        res = gecko.classify(self.code((0xC280000C, 1), (0x38800002, 0)), self.dol, [self.place])
        (name, mod, addr, words, guard, cave, orig), = res.module_inserted
        self.assertEqual((mod, addr, guard, orig), ('mod', 0x8100010C, None, 0x8080000C))
        self.assertEqual(cave, GCT + 8 + 8)

    def test_insert_from_a_code_file_goes_into_the_module(self):
        # a player's code file (no list in memory): the cave is in the code handler's area,
        # after main.dol's inserted codes (whose words the program writes there too)
        c = gecko.Code('m', [(0xC280000C, 1), (0x38800002, 0)])
        res = gecko.classify([c], self.dol, [self.place])
        (name, mod, addr, words, guard, cave, orig), = res.module_inserted
        self.assertIsNone(cave)
        self.assertEqual((mod, addr, orig), ('mod', 0x8100010C, 0x8080000C))
        (_, _, _, _, _, cave, _), = res.module_caves()
        self.assertEqual(cave, gecko.CAVE_BASE)
        self.assertEqual(res.to_json()['module_inserted'][0]['cave'], f'{gecko.CAVE_BASE:08X}')

    def test_module_caves_follow_main_dols(self):
        # a main.dol insert (2 lines = 4 words) from a code file takes the area first
        main = gecko.Code('a', [(0xC2000000 | (GAME + 4) & 0x01FFFFFF, 2), (0x38600001, 0x38600002), (0x60000000, 0)])
        mod = gecko.Code('b', [(0xC280000C, 1), (0x38800002, 0)])
        res = gecko.classify([main, mod], self.dol, [self.place])
        self.assertEqual(len(res.inserted), 1)
        (_, _, _, _, _, cave, _), = res.module_caves()
        self.assertEqual(cave, gecko.CAVE_BASE + 16)

    def test_gecko_register_codes_keep_addresses_static(self):
        # "set gr0" (80) doesn't touch the base address: the write after it is still baked
        res = gecko.classify(self.code((0x80000000, 0x80455458), (0x04800008, 0x38600001)), self.dol, [self.place])
        self.assertEqual(len(res.module_baked), 1)

    def test_write_inside_if_into_the_module_is_switched(self):
        # a code list writing sora_melee's code inside an if-block: compiled both ways
        res = gecko.classify(self.code((0x20003100, 0x60000000), (0x04800008, 0x38600001), (0xE0000000, 0x80008000)),
                             self.dol, [self.place])
        self.assertFalse(res.module_baked)
        key = gecko.write_key(0x80800008, struct.pack('>I', 0x38600001))
        self.assertEqual(res.module_switched, [('m', 'mod', 0x81000108, struct.pack('>I', 0x38600001), key)])

    def test_outside_any_module_is_unchanged(self):
        res = gecko.classify(self.code((0x04900000, 1)), self.dol, [self.place])
        self.assertFalse(res.module_baked)
        self.assertEqual(len(res.runtime), 1)


if __name__ == '__main__':
    unittest.main()
