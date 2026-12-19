# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/gecko.py on a small made-up DOL (no game data needed).

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import gecko   # noqa: E402
from dol import Dol   # noqa: E402

TEXT = 0x80003100      # one .text section, 0x100 bytes of "nop"
DATA = 0x80004000      # one data section, 0x40 bytes of zero
NOP = 0x60000000


def make_dol():
    """A DOL with text0 at TEXT and data0 (section 7) at DATA; returns (path, bytes)."""
    text = struct.pack('>I', NOP) * 0x40
    data = bytes(0x40)
    offs, addrs, sizes = [0] * 18, [0] * 18, [0] * 18
    offs[0], addrs[0], sizes[0] = 0x100, TEXT, len(text)
    offs[7], addrs[7], sizes[7] = 0x100 + len(text), DATA, len(data)
    hdr = struct.pack('>18I', *offs) + struct.pack('>18I', *addrs) + struct.pack('>18I', *sizes)
    hdr += struct.pack('>3I', 0x80005000, 0x100, TEXT)
    raw = hdr.ljust(0x100, b'\0') + text + data
    fd, path = tempfile.mkstemp(suffix='.dol')
    with os.fdopen(fd, 'wb') as fp:
        fp.write(raw)
    return path, raw


def code(name, *lines):
    """A Code from 'XXXXXXXX YYYYYYYY' strings."""
    return gecko.Code(name, [gecko._hex_line(l) for l in lines])


class GeckoTest(unittest.TestCase):
    def setUp(self):
        self.path, self.raw = make_dol()
        self.dol = Dol(self.path)

    def tearDown(self):
        os.remove(self.path)

    def word(self, data, addr):
        """32-bit word at a .text address in DOL bytes."""
        return struct.unpack_from('>I', data, 0x100 + addr - TEXT)[0]

    def test_32bit_write_into_text_is_baked(self):
        res = gecko.classify([code('a', '04003104 38600001')], self.dol)
        self.assertEqual([(n, a) for n, a, _ in res.baked], [('a', 0x80003104)])
        out = gecko.apply(self.raw, self.dol, res.baked)
        self.assertEqual(self.word(out, 0x80003104), 0x38600001)
        self.assertEqual(self.word(out, 0x80003100), NOP)      # neighbours untouched

    def test_write_into_data_is_runtime(self):
        res = gecko.classify([code('d', '04004000 00000001')], self.dol)
        self.assertFalse(res.baked)
        self.assertIn('data memory', res.runtime[0][2])

    def test_write_outside_the_dol_is_runtime(self):
        # heap/BSS memory the DOL doesn't contain
        res = gecko.classify([code('h', '04400000 00000001')], self.dol)
        self.assertFalse(res.baked)
        self.assertEqual(len(res.runtime), 1)

    def test_write_crossing_the_end_of_text_is_runtime(self):
        # 16-bit fill of 4 halfwords starting 4 bytes before the end of text0
        res = gecko.classify([code('x', '020031FC 00034E80')], self.dol)
        self.assertFalse(res.baked)

    def test_fills(self):
        res = gecko.classify([code('f8', '00003110 000200AB'), code('f16', '02003120 00014E80')], self.dol)
        self.assertEqual([b for _, _, b in res.baked], [b'\xab' * 3, b'\x4e\x80' * 2])

    def test_address_bit_24(self):
        # 05 = 32-bit write with address bit 24 set: 0x81000000 + offset (not in this DOL)
        res = gecko.classify([code('hi', '05003104 00000001')], self.dol)
        self.assertFalse(res.baked)

    def test_string_write(self):
        res = gecko.classify([code('s', '06003130 00000006', '11223344 55667788')], self.dol)
        self.assertEqual(res.baked[0][1:], (0x80003130, bytes.fromhex('112233445566')))

    def test_if_block_makes_writes_runtime_until_endif(self):
        res = gecko.classify([code('c', '20004000 00000001',      # if [0x80004000] == 1
                                        '04003104 38600001',      #   write (runtime)
                                        'E2000001 00000000',      # endif
                                        '04003108 38600002')],    # write (baked)
                             self.dol)
        self.assertEqual([a for _, a, _ in res.baked], [0x80003108])
        self.assertIn('inside an if-block', [r for _, _, r in res.runtime])

    def test_full_terminator_closes_blocks(self):
        res = gecko.classify([code('c', '20004000 00000001', 'E0000000 80008000', '04003104 38600001')],
                             self.dol)
        self.assertEqual(len(res.baked), 1)

    def test_base_address_change_makes_later_writes_runtime(self):
        res = gecko.classify([code('ba', '42000000 90000000', '04003104 38600001'),
                              code('next', '04003108 38600002')], self.dol)
        self.assertFalse(res.baked)                       # state carries into the next code
        res = gecko.classify([code('ba', '42000000 90000000', 'E0000000 80008000', '04003104 38600001')],
                             self.dol)
        self.assertEqual(len(res.baked), 1)               # E0 80008000 restores it

    def test_pointer_write_is_runtime(self):
        res = gecko.classify([code('po', '14000010 00000001')], self.dol)
        self.assertIn('pointer', res.runtime[0][2])

    def test_branch_write(self):
        res = gecko.classify([code('b', 'C6003100 80003180')], self.dol)
        self.assertEqual(res.baked[0][2], struct.pack('>I', 0x48000080))   # b +0x80

    def test_insert_assembly_is_inserted_and_skipped_correctly(self):
        res = gecko.classify([code('asm', 'C2003104 00000001', '38600001 00000000', '04003108 38600002')],
                             self.dol)
        self.assertEqual(res.inserted, [('asm', 0x80003104, [0x38600001, 0], None)])
        self.assertEqual(res.unsupported, [])
        self.assertIsNone(res.to_json()['inserted'][0]['guard'])
        self.assertEqual([a for _, a, _ in res.baked], [0x80003108])   # line after the asm
        # the main.dol bytes are not changed by it (the recompiler puts it in place)
        self.assertEqual(gecko.apply(self.raw, self.dol, res.baked)[0x100 + 4:0x108], struct.pack('>I', NOP))

    def test_inserted_assembly_gets_its_own_cave(self):
        res = gecko.classify([code('a', 'C2003104 00000001', '38600001 00000000'),
                              code('b', 'C2003110 00000002', '38600001 38800002', '60000000 00000000')], self.dol)
        caves = [(n, a, c, len(w)) for n, a, c, w, _ in res.caves()]
        self.assertEqual(caves, [('a', 0x80003104, gecko.CAVE_BASE, 2), ('b', 0x80003110, gecko.CAVE_BASE + 8, 4)])
        self.assertEqual(res.to_json()['inserted'][1]['cave'], f'{gecko.CAVE_BASE + 8:08X}')

    def test_inserted_assembly_later_code_wins(self):
        res = gecko.classify([code('a', 'C2003104 00000001', '38600001 00000000'),
                              code('b', 'C2003104 00000001', '38600002 00000000')], self.dol)
        self.assertEqual([n for n, *_ in res.inserted], ['b'])
        self.assertIn('replaced', res.unsupported[0][1])

    def test_inserted_assembly_outside_code_is_unsupported(self):
        res = gecko.classify([code('data', 'C2004000 00000001', '38600001 00000000'),
                              code('short', 'C2003104 00000003', '38600001 00000000')], self.dol)
        self.assertEqual(res.inserted, [])
        self.assertEqual([n for n, _ in res.unsupported], ['data', 'short'])

    def test_inserted_assembly_at_a_run_time_address_runs_in_the_program(self):
        # at the pointer (D2), or after a base address change: the code engine inserts it in
        # memory while playing (nothing compiled in)
        res = gecko.classify([code('po', 'D2003104 00000001', '38600001 00000000'),
                              code('moved', '42000000 80000004', 'C2003104 00000001', '38600001 00000000')],
                             self.dol)
        self.assertEqual(res.inserted, [])
        self.assertFalse(res.unsupported)
        self.assertEqual([n for n, _, _ in res.runtime], ['po', 'moved', 'moved'])

    def test_inserted_assembly_in_an_if_block_is_guarded(self):
        res = gecko.classify([code('if', '20003100 60000000', 'C2003104 00000001', '38600001 00000000',
                                   'E2000001 00000000', '04003108 38600002')], self.dol)
        self.assertEqual(res.inserted, [('if', 0x80003104, [0x38600001, 0], 'hook')])
        # the switch key matches the runtime's Gecko_HookKey (tools/gecko_test checks the same value)
        self.assertEqual(res.to_json()['inserted'][0]['guard'], '3F92964B')
        self.assertEqual([a for _, a, _ in res.baked], [0x80003108])    # after the endif: baked again

    # ------------------------------------------------------------ game options

    def option_code(self, name, option, *lines):
        c = code(name, *lines)
        c.option = option
        return c

    def test_option_write_into_text_is_switched_not_baked(self):
        res = gecko.classify([self.option_code('o', 3, '04003104 38600001')], self.dol)
        self.assertEqual(res.baked, [])
        self.assertEqual(res.switched, [('o', 0x80003104, 0x38600001, 3)])
        self.assertEqual(res.to_json()['switched'], [{'code': 'o', 'addr': '80003104', 'word': '38600001', 'option': 3,
                                                      'guard': None}])

    def test_write_inside_if_into_text_is_switched_by_the_engine(self):
        # runs every frame (the engine), and compiled both ways with the write's key
        res = gecko.classify([code('if', '20003100 60000000', '04003104 38600001', 'E0000000 80008000')], self.dol)
        self.assertEqual(res.baked, [])
        self.assertTrue(any(r == 'inside an if-block' for _, _, r in res.runtime))
        key = gecko.write_key(0x80003104, struct.pack('>I', 0x38600001))
        self.assertEqual(res.switched, [('if', 0x80003104, 0x38600001, ('hook', key))])
        self.assertEqual(res.to_json()['switched'][0]['guard'], f'{key:08X}')
        # the same FNV-1a as an insert's key over (address, word)
        self.assertEqual(key, gecko.hook_key(0x80003104, [0x38600001]))

    def test_always_goto_jumps_over_data(self):
        # Project+: "goto always" over a table; the table isn't read as codes (0C... would be
        # an unknown code type) and the insert after it still has its static address
        res = gecko.classify([code('t', '66200002 00000000', '0CFFFFFF FF260000', '01020304 05060708',
                                   'C2003104 00000001', '38600001 00000000')], self.dol)
        self.assertEqual(res.unsupported, [])
        self.assertEqual([a for _, a, _, _ in res.inserted], [0x80003104])

    def test_word_write_is_aligned(self):
        # the handler ignores the low address bits of 32-bit writes (Project+ "0407935A ...")
        res = gecko.classify([code('w', '04003106 38600001')], self.dol)
        self.assertEqual([(a, b) for _, a, b in res.baked], [(0x80003104, struct.pack('>I', 0x38600001))])

    def test_option_byte_write_keeps_the_rest_of_the_instruction(self):
        # an 8-bit write at the third byte of a nop (60000000): only that byte changes
        res = gecko.classify([self.option_code('o', 0, '00003106 000000AB')], self.dol)
        self.assertEqual(res.switched, [('o', 0x80003104, 0x6000AB00, 0)])

    def test_option_branch_write_is_switched(self):
        res = gecko.classify([self.option_code('o', 1, 'C6003104 80003110')], self.dol)
        self.assertEqual(res.switched, [('o', 0x80003104, 0x4800000C, 1)])

    def test_option_data_write_runs_and_is_put_back(self):
        res = gecko.classify([self.option_code('o', 2, '04004010 12345678')], self.dol)
        self.assertEqual(len(res.runtime), 1)
        self.assertEqual(res.restores, [(2, 0x80004010, bytes(4))])    # main.dol's zeros
        # memory the DOL doesn't fill: nothing to put back
        res = gecko.classify([self.option_code('o', 2, '04100000 12345678')], self.dol)
        self.assertEqual(res.restores, [])

    def test_option_insert_is_guarded_by_its_option(self):
        res = gecko.classify([self.option_code('o', 5, 'C2003104 00000001', '38600001 00000000')], self.dol)
        self.assertEqual(res.inserted, [('o', 0x80003104, [0x38600001, 0], 5)])
        e = res.to_json()['inserted'][0]
        self.assertEqual((e['guard'], e['option']), (None, 5))

    def test_inserts_with_different_switches_at_one_address_stay(self):
        res = gecko.classify([code('always', 'C2003104 00000001', '38600001 00000000'),
                              self.option_code('o1', 0, 'C2003104 00000001', '38600002 00000000'),
                              self.option_code('o2', 1, 'C2003104 00000001', '38600003 00000000'),
                              self.option_code('o2b', 1, 'C2003104 00000001', '38600004 00000000')], self.dol)
        # the same switch: the later code wins; different switches: all kept
        self.assertEqual([(n, g) for n, _, _, g in res.inserted], [('always', None), ('o1', 0), ('o2b', 1)])
        self.assertEqual([n for n, _ in res.unsupported], ['o2'])

    def test_checksum_insert(self):
        # the DOL's code is all 60000000: XOR of 2 halfwords 6000 ^ 0000 = 6000
        ok = gecko.classify([code('ok', 'F2003104 02600001', '38600001 00000000')], self.dol)
        self.assertEqual([(n, a) for n, a, *_ in ok.inserted], [('ok', 0x80003104)])
        bad = gecko.classify([code('bad', 'F2003104 02123401', '38600001 00000000')], self.dol)
        self.assertEqual(bad.inserted, [])
        self.assertIn('checksum', bad.unsupported[0][1])
        back = gecko.classify([code('back', 'F2003110 FE600001', '38600001 00000000')], self.dol)
        self.assertEqual(len(back.inserted), 1)                      # YY < 0: the halfwords before

    def test_new_if_types_open_blocks(self):
        for first in ('A0003100 01000000', 'A8000010 00000005', 'CE000000 80008100', 'CC000000 00000000'):
            res = gecko.classify([code('x', first, '04003104 38600001')], self.dol)
            if first.startswith('CC'):
                self.assertEqual(len(res.baked), 1)                  # a switch is not an if
            else:
                self.assertEqual(res.baked, [], first)               # the write is inside the if
        # endif-then forms keep the depth: the write after "endif, then if" + endif is baked
        res = gecko.classify([code('x', '20003100 60000000', 'CE000001 80008100', 'E2000001 00000000',
                                   '04003104 38600001')], self.dol)
        self.assertEqual(len(res.baked), 1)
        # else (E2 T=1, VV=0) doesn't close the block
        res = gecko.classify([code('x', '20003100 60000000', 'E2100000 00000000', '04003104 38600001')], self.dol)
        self.assertEqual(res.baked, [])
        # a search code skips its data lines and opens a block
        res = gecko.classify([code('x', 'F6000001 80008100', '60000000 60000000', '04003104 38600001')], self.dol)
        self.assertEqual(res.baked, [])
        self.assertFalse(res.unsupported)

    def test_execute_assembly_runs_in_the_program_and_is_skipped_correctly(self):
        # a code file's C0: the program runs it (from a copy of the list in memory); its
        # assembly lines are skipped, so the write after it is still baked
        res = gecko.classify([code('c0', 'C0000000 00000001', '4E800020 00000000', '04003108 38600002')],
                             self.dol)
        self.assertFalse(res.unsupported)
        self.assertEqual(res.runtime[0][0], 'c0')
        self.assertEqual(len(res.runtime[0][1]), 2)   # the C0 line and its one assembly line
        self.assertEqual([a for _, a, _ in res.baked], [0x80003108])

    def test_unknown_type_stops_baking(self):
        res = gecko.classify([code('u', 'FA000001 00000000', '04003104 38600001'),
                              code('later', '04003108 38600002')], self.dol)
        self.assertFalse(res.baked)
        self.assertEqual([n for n, _ in res.unsupported], ['u', 'later'])

    def test_enabled_names_without_creator_and_values_to_fill_in(self):
        ini = ('[Gecko]\n$Health [Bob]\n04003104 38600001\n$Pick\n04003108 0000XXXX\n'
               '[Gecko_Enabled]\n$Health\n$Pick\n')
        codes = gecko.parse_text(ini)
        self.assertEqual([c.name for c in codes], ['Health [Bob]', 'Pick'])
        res = gecko.classify(codes, self.dol)
        self.assertEqual([a for _, a, _ in res.baked], [0x80003104])
        self.assertIn('fill in', res.unsupported[0][1])

    def test_dolphin_ini_uses_only_enabled_codes(self):
        ini = ('[Gecko]\n$On [me]\n04003104 38600001\n*a note\n$Off\n04003108 38600002\n'
               '[Gecko_Enabled]\n$On [me]\n[OnFrame]\n$x\n')
        codes = gecko.parse_text(ini)
        self.assertEqual([c.name for c in codes], ['On [me]'])
        self.assertEqual(codes[0].lines, [(0x04003104, 0x38600001)])

    def test_plain_list_uses_every_code(self):
        codes = gecko.parse_text('$A\n04003104 38600001\n$B\n04003108 38600002\n')
        self.assertEqual([c.name for c in codes], ['A', 'B'])

    def test_gct(self):
        data = gecko.GCT_MAGIC + bytes.fromhex('04003104 38600001 F0000000 00000000'.replace(' ', ''))
        codes = gecko.parse_gct(data, 'x.gct')
        self.assertEqual(codes[0].lines, [(0x04003104, 0x38600001)])
        with self.assertRaises(ValueError):
            gecko.parse_gct(b'nope', 'bad.gct')


if __name__ == '__main__':
    unittest.main()
