# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of the Game Boy recompiler (tools/gameboy): decoding, following the code across ROM banks,
grouping it into functions. What the compiled code does is checked by recomparch_gb_test.

  python -m unittest discover -s tools/tests -v
"""
import importlib.util
import os
import sys
import tempfile
import unittest

TOOLS = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
sys.path.insert(0, os.path.join(TOOLS, 'gameboy'))
import gb_recomp  # noqa: E402
import sm83  # noqa: E402

# (loaded from its file under a name of its own: other processors' tests have a make_tests.py too, and
# in one run of all tests the second "import make_tests" would get the first one's)
_spec = importlib.util.spec_from_file_location('gb_make_tests', os.path.join(TOOLS, 'gb_test', 'make_tests.py'))
make_tests = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(make_tests)


def rom_with(*parts, banks=4):
    rom = bytearray(0x4000 * banks)
    for off, data in parts:
        rom[off:off + len(data)] = data
    return bytes(rom)


class Sm83Test(unittest.TestCase):
    def test_every_opcode_has_a_meaning_or_is_handed_over(self):
        for op in range(256):
            code = bytes([op, 0x12, 0x34])[:sm83.length(op)]
            text = sm83.emit(code, sm83.Fixed(code, 0x150, lambda t: f'goto L{t:04X};'))
            self.assertEqual(text is None, op in sm83.HANDED_OVER, hex(op))
            if text:
                self.assertEqual(text.count('IMM('), len(code) - 1, hex(op))

    def test_lengths(self):
        self.assertEqual(sum(sm83.length(op) for op in range(256)), 256 + 26 + 2 * 17)

    def test_flow(self):
        self.assertEqual(sm83.flow(b'\x18\xfe', 0x200), ('jump', 0x200))
        self.assertEqual(sm83.flow(b'\x20\x10', 0x200), ('branch', 0x212))
        self.assertEqual(sm83.flow(b'\xcd\x34\x12', 0), ('call', 0x1234))
        self.assertEqual(sm83.flow(b'\xea\x34\x12', 0), ('next', None))     # ld (nn),a isn't a jump
        self.assertEqual(sm83.flow(b'\xfa\x34\x12', 0), ('next', None))
        self.assertEqual(sm83.flow(b'\xff', 0), ('call', 0x38))
        self.assertEqual(sm83.flow(b'\xe9', 0), ('computed', None))
        self.assertEqual(sm83.flow(b'\x76', 0), ('stop', None))


class FindTest(unittest.TestCase):
    def test_follows_the_bank_written_just_before_a_call(self):
        # ld a,2; ld (2000),a; call 4000; ld a,3; ld (2000),a; call 4010; jr -2
        main = bytes([0x3E, 2, 0xEA, 0, 0x20, 0xCD, 0, 0x40, 0x3E, 3, 0xEA, 0, 0x20, 0xCD, 0x10, 0x40, 0x18, 0xFE])
        p = gb_recomp.Program(rom_with((0x100, main), (2 * 0x4000, b'\x04\xc9'), (3 * 0x4000 + 0x10, b'\x0c\xc9')))
        p.find([(0x100, None)])
        self.assertIn(2 * 0x4000, p.code)
        self.assertIn(3 * 0x4000 + 0x10, p.code)
        self.assertNotIn(0x4000, p.code)
        self.assertFalse(p.unresolved)

    def test_a_bank_it_cannot_know_is_reported_not_guessed(self):
        p = gb_recomp.Program(rom_with((0x100, b'\xcd\x00\x40\x18\xfe')))
        p.find([(0x100, None)])
        self.assertEqual(p.unresolved, {0x100})
        self.assertFalse([o for o in p.code if o >= 0x4000])

    def test_an_instruction_over_the_end_of_a_bank_is_left_alone(self):
        p = gb_recomp.Program(rom_with((0x3FFD, b'\x00\xc3\x00')))
        p.find([(0x3FFD, None)])
        self.assertEqual(sorted(p.code), [0x3FFD])

    def test_functions_hold_what_jumps_to_each_other(self):
        p = gb_recomp.Program(rom_with((0x100, b'\x04\x20\xfd\xc9'), (0x200, b'\x0c\xc9')))
        p.find([(0x100, None), (0x200, None)])
        self.assertEqual(p.functions(100), [[0x100, 0x101, 0x103], [0x200, 0x201]])
        self.assertEqual(p.functions(2), [[0x100, 0x101], [0x103], [0x200, 0x201]])


class RamTest(unittest.TestCase):
    NOTE = 'sm83 ram ff88 0 ff80 ' + '00' * 8 + '3e283d20fdc9' + '55' * 4

    def test_missed_list(self):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, 'm.txt')
            with open(p, 'w', encoding='utf-8') as f:
                f.write('# comment\nsm83 rom 4a7f 0\nz80 rom 12 0\nsm83 rom xyz 0\nsm83 ram c000 0 c001 00\n' + self.NOTE + '\n')
            places, ram = gb_recomp.read_missed(p)
            self.assertEqual(places, [0x4A7F])
            self.assertEqual([(a, f) for a, f, _ in ram], [(0xFF88, 0xFF80)])
            self.assertEqual(gb_recomp.read_missed(os.path.join(d, 'none')), ([], []))

    def test_only_the_code_counts_in_a_piece(self):
        data = bytes(8) + bytes.fromhex('3e283d20fdc9') + b'\x55' * 4
        pieces = gb_recomp.ram_pieces([(0xFF88, 0xFF80, data), (0xFF88, 0xFF80, b'\x01' + data[1:])], 1500)
        self.assertEqual(len(pieces), 1)                      # what lies around it doesn't matter
        lo, body, used, offs, _ = pieces[0]
        self.assertEqual((lo, body, used), (0xFF88, bytes.fromhex('3e283d20fdc9'), b'\x01' * 6))
        self.assertEqual(offs, [0xFF88, 0xFF8A, 0xFF8B, 0xFF8D])
        # entered in its middle (back from an interrupt): the same routine, not a second piece
        self.assertEqual(len(gb_recomp.ram_pieces([(0xFF8D, 0xFF80, data), (0xFF88, 0xFF80, data)], 1500)), 1)


class OutputTest(unittest.TestCase):
    def test_same_rom_same_files_untouched(self):
        rom = make_tests.make_rom(1, 20)
        with tempfile.TemporaryDirectory() as d:
            files = gb_recomp.recompile(rom, 'a', d)[0]
            for f in files:
                os.utime(f, (1000, 1000))
            self.assertEqual(gb_recomp.recompile(rom, 'a', d)[0], files)
            self.assertEqual({os.path.getmtime(f) for f in files}, {1000})

    def test_the_test_programs_repeat_and_hold_no_logo(self):
        a = make_tests.make_rom(3, 30)
        self.assertEqual(a, make_tests.make_rom(3, 30))
        self.assertFalse(any(a[0x104:0x134]))


if __name__ == '__main__':
    unittest.main()
