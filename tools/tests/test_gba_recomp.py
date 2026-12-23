# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of the Game Boy Advance recompiler (tools/gameboy/gba_recomp.py, tools/arm/emit_blocks.py): finding
and grouping code, the list of missed code, what is left to the interpreter. What the compiled code
does is checked by recomparch_gba_test.

  python -m unittest discover -s tools/tests -v
"""
import os
import struct
import sys
import tempfile
import unittest

TOOLS = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
sys.path.insert(0, TOOLS)
from arm import emit_blocks, isa  # noqa: E402
from gameboy import gba_recomp  # noqa: E402
from gba_test.make_tests import Maker  # noqa: E402

ROM = gba_recomp.ROM


def arm(*words):
    return struct.pack(f'<{len(words)}I', *words)


def thumb(*halves):
    return struct.pack(f'<{len(halves)}H', *halves)


def code_of(rom, places):
    code = emit_blocks.Code(lambda a: read(rom, a, 2), lambda a: read(rom, a, 4), isa.V4T)
    code.follow((ROM + at, state) for at, state in places)
    return code


def read(rom, address, size):
    at = address - ROM
    return int.from_bytes(rom[at:at + size], 'little') if 0 <= at <= len(rom) - size else None


class CodeTest(unittest.TestCase):
    def test_follows_branches_and_calls(self):
        # b +8 (over a word that is never run); bl to the last instruction; bx lr
        rom = arm(0xEA000000, 0xE1A00000, 0xEBFFFFFF, 0xE12FFF1E)
        code = code_of(rom, [(0, False)])
        self.assertEqual(sorted(code.insns[False]), [ROM, ROM + 8, ROM + 12])

    def test_condition_goes_both_ways(self):
        rom = arm(0x012FFF1E, 0xE12FFF1E)               # bxeq lr; bx lr
        self.assertEqual(len(code_of(rom, [(0, False)])), 2)

    def test_thumb_call_is_two_instructions(self):
        rom = thumb(0xF000, 0xF801, 0x4770, 0x46C0, 0x4770)     # bl +2 (to 8 - 2): both halves can be entered
        code = code_of(rom, [(0, True)])
        self.assertIn(ROM + 2, code.insns[True])
        self.assertEqual(code.target(ROM + 2, True), (ROM + 6, True))
        self.assertIsNone(code_of(rom, [(2, True)]).target(ROM + 2, True), 'the first half was never seen')

    def test_odd_and_outside_places_are_skipped(self):
        rom = arm(0xE12FFF1E)
        self.assertEqual(len(code_of(rom, [(2, False), (1, True), (4, False), (0x1000, True)])), 0)

    def test_groups_hold_everything_once(self):
        rom = Maker(5, 120).program()
        code = gba_recomp.find_code(rom)
        for limit in (7, 1500):
            groups = code.groups(limit)
            places = [(t, a) for t, g in groups for a in g]
            self.assertEqual(len(places), len(set(places)))
            self.assertEqual(len(places), len(code))
            self.assertLessEqual(max(len(g) for _, g in groups), limit)

    def test_left_to_the_interpreter(self):
        for word, left in ((0xE321F01F, True),          # msr cpsr_c
                           (0xEF060000, True),          # swi
                           (0xE1010092, True),          # swp
                           (0xE14F0000, True),          # mrs r0, spsr
                           (0xE10F0000, False),         # mrs r0, cpsr
                           (0xE8FD8000, True),          # ldm sp!, {pc}^: back from an interrupt
                           (0xE0000291, False),         # mul
                           (0xE5910000, False)):        # ldr
            insn = isa.decode(word, False, isa.V4T)
            self.assertTrue(insn is not None or left, hex(word))
            if insn is not None:
                self.assertEqual(bool(emit_blocks.needs_interpreter(insn)), left, hex(word))


class RecompileTest(unittest.TestCase):
    def test_missed_list(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, 'missed.txt')
            with open(path, 'w') as f:
                f.write('# a comment\narm7 rom 1c0 1\narm7 rom 200 0\nsm83 rom 10 0\narm7 rom zz 0\narm7 ram 10 0\narm7 rom 1\n')
            self.assertEqual(gba_recomp.read_missed(path), [(0x1C0, True), (0x200, False)])
            self.assertEqual(gba_recomp.read_missed(path + '.none'), [])

    def test_missed_code_is_compiled(self):
        rom = arm(0xE12FFF1E) + bytes(0x3C) + thumb(0x2001, 0x4770)
        self.assertEqual(len(gba_recomp.find_code(rom, [(0x40, True)])) - len(gba_recomp.find_code(rom)), 2)

    def test_code_in_ram(self):
        # mov r0, #1; b +8 (over a word that isn't code); bx lr
        copy, at = arm(0xE3A00001, 0xEA000000, 0xFFFFFFFF, 0xE12FFF1E, 0), 0x03001000
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, 'missed.txt')
            with open(path, 'w') as f:
                for address, first in ((at, at), (at + 4, at), (at, 0x08000000), (at + 64, at)):    # (the last two: not in RAM, not in the copy)
                    f.write(f'arm7 ram {address:x} 0 {first:x} {copy.hex()}\n')
            missed = gba_recomp.read_missed(path)
            self.assertEqual([n[0] for n in missed.ram], [at, at + 4])
            (first, data, used, _, group), = gba_recomp.ram_pieces(missed.ram, 1500)     # (the second is part of the first)
            self.assertEqual((first, group), (at, (False, [at, at + 4, at + 12])))
            self.assertEqual(data, copy[:8] + bytes(4) + copy[12:16])
            self.assertEqual(used, b'\1' * 8 + bytes(4) + b'\1' * 4)
            files, _, _ = gba_recomp.recompile(arm(0xE12FFF1E), 'x', d, missed)
            self.assertIn(os.path.join(d, 'x_ram.c'), files)

    def test_same_input_same_files(self):
        rom = Maker(3, 60).program()
        with tempfile.TemporaryDirectory() as d:
            files, _, _ = gba_recomp.recompile(rom, 'x', d)
            first = {f: os.stat(f).st_mtime_ns for f in files}
            files, _, _ = gba_recomp.recompile(rom, 'x', d)
            self.assertEqual(first, {f: os.stat(f).st_mtime_ns for f in files}, 'nothing may be written again')
            self.assertGreater(len(files), 1)

    def test_our_programs_hold_no_picture(self):
        self.assertEqual(Maker(1, 20).program()[4:0xA0], bytes(0x9C))


if __name__ == '__main__':
    unittest.main()
