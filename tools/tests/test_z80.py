# SPDX-License-Identifier: GPL-3.0-or-later
"""The Z80 front end (tools/z80, tools/cpu8): decoding, finding code, writing it out.

What the instructions DO is checked by recomparch_z80_test (tools/z80_test), which needs a
compiler. All programs here are made up."""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from z80 import emit_blocks, flow, gen_interp, isa  # noqa: E402


def program(base, data):
    return lambda addr: data[addr - base] if 0 <= addr - base < len(data) else None


class Decode(unittest.TestCase):
    def test_known_bytes(self):
        for data, text, length in (([0x00], "NOP", 1), ([0x21, 1, 2], "LD HL,nn", 3), ([0xDD, 0x21, 1, 2], "LD IX,nn", 4),
                                   ([0xDD, 0x36, 1, 2], "LD (IX+d),n", 4), ([0xFD, 0xCB, 5, 0x46], "BIT 0,(IY+d)", 4),
                                   ([0xDD, 0x66, 1], "LD H,(IX+d)", 3), ([0xED, 0xB0], "LDIR", 2), ([0xDD, 0x00], "NOP (DD)", 1),
                                   ([0xED, 0x43, 1, 2], "LD (nn),BC", 4), ([0xCB, 0x3F], "SRL A", 2), ([0xEB], "EX DE,HL", 1)):
            insn = isa.decode(program(0, data), 0)
            self.assertEqual((insn.text, insn.length), (text, length))

    def test_a_cut_off_instruction_is_none(self):
        for data in ([], [0x21, 1], [0xDD], [0xDD, 0xCB, 1], [0xED]):
            self.assertIsNone(isa.decode(program(0, data), 0))


class Flow(unittest.TestCase):
    # 100 call 109 / 103 djnz 100 / 105 jr nz,108 / 107 halt / 108 jp (hl) / 109 ret
    DATA = [0xCD, 0x09, 0x01, 0x10, 0xFB, 0x20, 0x01, 0x76, 0xE9, 0xC9]

    def test_follows_jumps_and_calls(self):
        code = flow.find_code(program(0x100, self.DATA), [0x100])
        self.assertEqual(sorted(code.insns), [0x100, 0x103, 0x105, 0x107, 0x108, 0x109])
        self.assertEqual(code.calls, {0x109})
        self.assertEqual(code.computed, [0x108])

    def test_relative_jumps_reach_128_back_and_127_ahead(self):
        for d, to in ((0x80, 0x1F82), (0x7F, 0x2081), (0xFE, 0x2000)):
            data = program(0x2000, [0x18, d])
            self.assertEqual(flow.known_target(data, 0x2000, isa.decode(data, 0x2000)), to)

    def test_a_block_instruction_starts_again(self):
        code = flow.find_code(program(0, [0xED, 0xB0, 0xC9]), [0])
        self.assertIn(0, code.leaders)
        self.assertEqual(sorted(code.insns), [0, 2])

    def found(self, *data):
        return sorted(flow.find_code(program(0x100, data), [0x100]).insns)

    def test_what_a_program_goes_on_behind(self):
        # a conditional return that isn't taken, an interrupt that ends a HALT; and nothing behind a jump
        # or a return
        for op in range(0xC0, 0x100, 8):
            self.assertEqual(self.found(op, 0xC9), [0x100, 0x101], hex(op))
        self.assertEqual(self.found(0x76, 0xC9), [0x100, 0x101])
        for data in ([0xE9], [0xDD, 0xE9], [0xFD, 0xE9], [0xC9], [0xED, 0x4D], [0xED, 0x45], [0x18, 0xFE], [0xC3, 0x00, 0x01]):
            self.assertEqual(self.found(*data, 0x00, 0xC9), [0x100], data)

    def test_rst_calls_one_of_eight_places(self):
        for op in range(0xC7, 0x100, 8):
            memory = [0xC9] * 0x100 + [op, 0xC9]
            code = flow.find_code(program(0, memory), [0x100])
            self.assertEqual((code.calls, sorted(code.insns)), ({op - 0xC7}, [op - 0xC7, 0x100, 0x101]))

    def test_code_ends_with_the_memory(self):
        # an instruction that would go on at 0000 is left to the interpreter; one that just fits is taken
        whole = program(0xFFFD, [0x21, 1, 2])
        self.assertEqual(sorted(flow.find_code(whole, [0xFFFD]).insns), [0xFFFD])
        memory = {0xFFFE: 0x21, 0xFFFF: 1, 0x10000: 2, 0: 2}
        self.assertEqual(flow.find_code(memory.get, [0xFFFE]).insns, {})


class Emit(unittest.TestCase):
    def test_jump_inside_is_a_goto(self):
        text, _ = emit_blocks.emit_code(program(0x100, Flow.DATA), [0x100], "t")
        self.assertIn("goto L_100;", text)
        self.assertIn("goto L_109;", text)
        self.assertRegex(text, r"\{0x100u, t_0100, 0x100u, 10, 0x[0-9A-F]{8}u\}")

    def test_everything_can_be_written_both_ways(self):
        for prefix in isa.PREFIXES:
            for op in range(256):
                self.assertTrue(gen_interp.handler(isa.describe(prefix, op)))
                head = [int(prefix[k:k + 2], 16) for k in range(0, len(prefix), 2)]
                data = head + ([1] if len(head) == 2 else []) + [op, 1, 2, 0xC9]
                emit_blocks.emit_code(program(0x4000, data), [0x4000], "t")


if __name__ == "__main__":
    unittest.main()
