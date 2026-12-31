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
from unittest import mock

TOOLS = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
sys.path.insert(0, TOOLS)
import blood_gba  # noqa: E402
import blood_run  # noqa: E402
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


class LargeCartridgeTest(unittest.TestCase):
    """find_code reads every place as code only near code (a large cartridge is mostly pictures and sound)"""
    PUSH_POP = thumb(0xB510, 0x2001, 0xBC10, 0xBC02, 0x4708)     # push {r4, lr}; movs r0, #1; pop {r4}; pop {r1}; bx r1

    def rom(self):
        rom = bytearray(0x200000)
        rom[0:12] = arm(0xEB00003E, 0xEAFFFFFE, 0)               # bl 0x100; b .
        rom[0x100:0x108] = arm(0xE3A00001, 0xE12FFF1E)           # mov r0, #1; bx lr
        return rom

    def found(self, rom):
        code = gba_recomp.find_code(bytes(rom))
        return {a - ROM for a in code.insns[False]}, {a - ROM for a in code.insns[True]}

    def test_a_function_only_a_table_names(self):
        rom = self.rom()
        rom[0x150000:0x15000A] = self.PUSH_POP
        rom[0x160000:0x160008] = arm(0xE92D4010, 0xE8BD8010)     # stmdb sp!, {r4, lr}; ldmia sp!, {r4, pc}
        rom[0x1F0000:0x1F0008] = struct.pack('<II', ROM + 0x150001, ROM + 0x160000)
        a, t = self.found(rom)
        self.assertLessEqual({0, 0x100, 0x104, 0x160000, 0x160004}, a)
        self.assertLessEqual(set(range(0x150000, 0x15000A, 2)), t)

    def test_neighbours_of_such_a_function_and_nothing_far_away(self):
        rom = self.rom()
        rom[0x150000:0x15000A] = rom[0x15000C:0x150016] = self.PUSH_POP      # (nobody names the second)
        rom[0x1F0000:0x1F0004] = struct.pack('<I', ROM + 0x150001)
        rom[0x1A0000:0x1A000A] = self.PUSH_POP                               # (nor this one, among the pictures)
        _, t = self.found(rom)
        self.assertIn(0x15000C, t)
        self.assertNotIn(0x1A0000, t)

    def test_words_that_are_no_functions(self):
        rom = self.rom()
        # into the middle of nothing, behind the end, before the start, odd but no PUSH, a PUSH without LR
        rom[0x1B0000:0x1B0002] = thumb(0xB410)
        rom[0x1F0000:0x1F0018] = struct.pack('<6I', ROM + 0x180001, ROM + 0x200001, ROM - 3, ROM + 0x1FFFFF, ROM + 0x1B0001, ROM + 0x1FFFFC)
        self.assertEqual(gba_recomp._pointed_to(bytes(rom)), set())
        a, t = self.found(rom)
        self.assertEqual((a, t), ({0, 4, 0x100, 0x104}, set()))

    def rounds(self, rom):
        """How often the finder is asked, and what is found"""
        asked, real = [], gba_recomp.flow.discover

        def counted(image, *a, **k):
            asked.append(sum(len(s.data) for s in image.segments))
            return real(image, *a, **k)
        with mock.patch.object(gba_recomp.flow, 'discover', counted):
            return asked, self.found(rom)

    def test_addresses_out_of_what_lies_between_functions(self):
        far = 0x1A0000
        caller = thumb(0xB500, 0x4801, 0x46C0, 0xBD00) + arm(ROM + far + 1)     # push {lr}; ldr r0, =far + 1; nop; pop {pc} (nobody names it)
        for target, there in ((self.PUSH_POP, True), (thumb(0x2001, 0x4770), False)):
            rom = self.rom()
            rom[0x150000:0x15000A], rom[0x15000C:0x15000C + len(caller)] = self.PUSH_POP, caller
            rom[0x1F0000:0x1F0004] = struct.pack('<I', ROM + 0x150001)
            rom[far:far + len(target)] = target
            asked, (_, t) = self.rounds(rom)
            self.assertIn(0x15000E, t)
            self.assertEqual(far in t, there, 'a function that begins like one is followed, anything else may be a picture')
            self.assertEqual(max(asked), asked[0], 'the parts that are searched stay as they are')

    def test_a_jump_into_megabytes_of_zeros(self):
        rom = self.rom() + bytes(0x200000)
        rom[0x100:0x104] = arm(0xEA000000 | (0x200000 - 0x108) // 4)        # b 0x200000 (a zero is an instruction, too)
        asked, (a, _) = self.rounds(rom)
        self.assertLessEqual({0, 4, 0x100}, a)
        self.assertLess(len(asked), 4)
        self.assertLessEqual(max(asked), 8 * gba_recomp.AROUND)
        asked, _ = self.rounds(bytearray(0x400000))
        self.assertLess(len(asked), 4)

    def test_a_long_chain_of_far_calls_ends(self):
        rom, step = self.rom() + bytes(0x200000), 0x18000
        for at in range(0x100, 0x3E0000, step):
            rom[at:at + 8] = arm(0xEB000000 | (step - 8) // 4, 0xE12FFF1E)      # bl to the next one; bx lr
        with mock.patch.object(gba_recomp, 'MOST_ROUNDS', 4):
            asked, (a, _) = self.rounds(rom)
        self.assertLessEqual({0x100 + step * i for i in range(4)}, a)
        self.assertLessEqual(len(asked), 8)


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
                           (0xE15FF000, True),          # cmpp pc, r0: the saved status back
                           (0xE1500001, False),         # cmp r0, r1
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

    def test_same_input_same_files(self):
        rom = Maker(3, 60).program()
        with tempfile.TemporaryDirectory() as d:
            files, _, _ = gba_recomp.recompile(rom, 'x', d)
            first = {f: os.stat(f).st_mtime_ns for f in files}
            files, _, _ = gba_recomp.recompile(rom, 'x', d)
            self.assertEqual(first, {f: os.stat(f).st_mtime_ns for f in files}, 'nothing may be written again')
            self.assertGreater(len(files), 1)

    def test_a_result_without_its_files_is_not_believed(self):
        # (the Blood program always writes the header and the table at least)
        text = lambda t: struct.pack('<I', len(t)) + t.ljust(-(-len(t) // 4) * 4, b'\0')
        for files in range(4):
            result = b'ARH1' + struct.pack('<3I', 0, 0, files) + (text(b'a.h') + text(b'// a\n')) * files + struct.pack('<I', 0)
            self.assertEqual(blood_run.read_result(result, blood_gba._read) is None, files < 2, files)

    def test_our_programs_hold_no_picture(self):
        self.assertEqual(Maker(1, 20).program()[4:0xA0], bytes(0x9C))


if __name__ == '__main__':
    unittest.main()
