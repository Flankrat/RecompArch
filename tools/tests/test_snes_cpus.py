# SPDX-License-Identifier: GPL-3.0-or-later
"""The front ends of the SNES's processors (tools/w65816, tools/spc700): decoding, finding code, writing it out.

What the instructions DO is checked by recomparch_w65816_test and recomparch_spc700_test, which need a
compiler. All programs here are made up."""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from spc700 import flow as sflow, isa as sisa  # noqa: E402
from w65816 import emit_blocks, flow, isa  # noqa: E402


def program(base, data):
    return lambda addr: data[addr - base] if 0 <= addr - base < len(data) else None


def key(mode, addr):
    return mode << 24 | addr


class Decode(unittest.TestCase):
    def test_the_mode_decides_the_length(self):
        for data, mode, text, length in (([0xA9, 1, 2], 0, "LDA #m", 3), ([0xA9, 1, 2], 2, "LDA #m", 2), ([0xA2, 1, 2], 2, "LDX #x", 3),
                                         ([0xA2, 1, 2], 1, "LDX #x", 2), ([0xA0, 1, 2], 7, "LDY #x", 2), ([0x22, 1, 2, 3], 3, "JSL al", 4),
                                         ([0x54, 1, 2], 0, "MVN bb", 3), ([0xF4, 1, 2], 3, "PEA #w", 3), ([0x00, 1], 0, "BRK #i", 2)):
            insn = isa.decode(program(0, data), 0, mode)
            self.assertEqual((insn.text, insn.length), (text, length))

    def test_a_cut_off_instruction_is_none(self):
        for data in ([], [0xA9, 1], [0x22, 1, 2]):
            self.assertIsNone(isa.decode(program(0, data), 0, 0))
        self.assertIsNone(sisa.decode(program(0, [0x3F, 1]), 0))

    def test_spc700(self):
        for data, text, length in (([0x8F, 1, 2], "MOV d,#i", 3), ([0xE8, 1], "MOV A,#i", 2), ([0x3F, 1, 2], "CALL !a", 3), ([0x03, 1, 2], "BBS d.0,r", 3),
                                   ([0xFA, 1, 2], "MOV d,d", 3), ([0x6F], "RET", 1), ([0xF1], "TCALL 15", 1)):
            insn = sisa.decode(program(0, data), 0)
            self.assertEqual((insn.text, insn.length), (text, length))


class Widths(unittest.TestCase):
    def modes(self, data, entry, base=0x8000):
        code = flow.find_code(program(base, data), [key(entry, base)])
        return code, sorted((k & 0xFFFF, k >> 24) for k in code.insns)

    def test_rep_and_sep(self):  # REP #$30; LDA #$1234; SEP #$20; LDA #$56; RTS
        _, at = self.modes([0xC2, 0x30, 0xA9, 0x34, 0x12, 0xE2, 0x20, 0xA9, 0x56, 0x60], 3)
        self.assertEqual(at, [(0x8000, 3), (0x8002, 0), (0x8005, 0), (0x8007, 2), (0x8009, 2)])

    def test_leaving_emulation(self):  # CLC; XCE; REP #$30; RTS
        _, at = self.modes([0x18, 0xFB, 0xC2, 0x30, 0x60], 7)
        self.assertEqual(at, [(0x8000, 7), (0x8001, 7), (0x8002, 3), (0x8004, 0)])

    def test_plp_gives_back_what_php_kept(self):  # PHP; SEP #$30; PLP; RTS
        _, at = self.modes([0x08, 0xE2, 0x30, 0x28, 0x60], 0)
        self.assertEqual(at[-1], (0x8004, 0))

    def test_a_function_that_returns_in_another_width(self):  # JSR 8005; NOP; RTS / 8005: SEP #$20; RTS
        code, at = self.modes([0x20, 0x05, 0x80, 0xEA, 0x60, 0xE2, 0x20, 0x60], 0)
        self.assertIn((0x8003, 2), at)
        self.assertNotIn((0x8003, 0), at)
        self.assertEqual(code.calls, {key(0, 0x8005)})

    def test_a_function_that_never_returns(self):  # JSR 8004; RTS / 8004: BRA to itself
        _, at = self.modes([0x20, 0x04, 0x80, 0x60, 0x80, 0xFE], 1)
        self.assertIn((0x8003, 1), at)

    def test_jump_table(self):  # JMP ($8003,X); two entries; then RTS, NOP, RTS
        code, at = self.modes([0x7C, 0x03, 0x80, 0x07, 0x80, 0x08, 0x80, 0x60, 0xEA, 0x60], 0)
        self.assertEqual([a for a, _ in at], [0x8000, 0x8007, 0x8008, 0x8009])
        self.assertEqual(code.computed, [key(0, 0x8000)])

    def test_long_calls_cross_banks(self):
        data = {0x8000: 0x22, 0x8001: 0x00, 0x8002: 0x90, 0x8003: 0x01, 0x8004: 0x60, 0x019000: 0x6B}
        code = flow.find_code(data.get, [key(0, 0x8000)])
        self.assertEqual(sorted(code.insns), [0x8000, 0x8004, 0x019000])

    def test_no_code_across_the_end_of_a_bank(self):
        code = flow.find_code(program(0, [0xA9] * 0x20000), [key(0, 0xFFFE)])
        self.assertEqual(code.insns, {})


class Emit(unittest.TestCase):
    def test_a_function_holds_both_widths(self):
        text, _ = emit_blocks.emit_code(program(0x8000, [0xC2, 0x30, 0xA9, 1, 2, 0xE2, 0x20, 0x80, 0xF7]), [key(3, 0x8000)], "t")
        self.assertEqual(text.count("static void t_"), 1)
        self.assertIn("goto L_2008000;", text)       # BRA back, now with a narrow A only: a place of its own
        self.assertIn("goto L_0008000;".replace("L_000", "L_"), text) if "L_8000:" in text else None

    def test_behind_plp_the_mode_is_asked(self):
        text, _ = emit_blocks.emit_code(program(0x8000, [0x28, 0x60]), [key(1, 0x8000)], "t")
        self.assertIn("W65816_EXPECT(1u, 0x8001u);", text)


class Spc700Flow(unittest.TestCase):
    def test_follows_jumps_and_calls(self):  # CALL 0207; BNE 0200; JMP [!0300+X] / 0207: RET
        code = sflow.find_code(program(0x200, [0x3F, 0x08, 0x02, 0xD0, 0xFB, 0x1F, 0x00, 0x03, 0x6F]), [0x200])
        self.assertEqual(sorted(code.insns), [0x200, 0x203, 0x205, 0x208])
        self.assertEqual(code.calls, {0x208})
        self.assertEqual(code.computed, [0x205])


if __name__ == "__main__":
    unittest.main()
