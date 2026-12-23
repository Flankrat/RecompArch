# SPDX-License-Identifier: GPL-3.0-or-later
"""The V30MZ front end (tools/v30mz): decoding, finding code, writing it out.

What the instructions DO is checked by recomparch_v30mz_test (tools/v30mz_test), which needs a
compiler. All programs here are made up."""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from v30mz import emit_blocks, flow, gen_interp, isa  # noqa: E402

SEG = 0x2000


def program(data, offset=0, segment=SEG):
    base = (segment << 4) + offset
    return lambda addr: data[addr - base] if 0 <= addr - base < len(data) else None


def find(data, *entries, offset=0):
    return flow.find_code(program(bytes(data), offset), [(SEG, e) for e in entries or (offset,)])


def offsets(places):
    return sorted(o for s, o in places if s == SEG)


class Decode(unittest.TestCase):
    def test_lengths(self):
        for text, size in (("90", 1), ("B8 34 12", 3), ("B0 12", 2), ("8B 07", 2), ("8B 47 01", 3), ("8B 87 01 02", 4), ("8B 06 01 02", 4),
                           ("8B C1", 2), ("C7 06 01 02 03 04", 6), ("26 F3 A5", 3), ("F6 C0 01", 3), ("F6 D0", 2), ("F7 C0 01 02", 4),
                           ("C8 01 02 03", 4), ("9A 01 02 03 04", 5), ("69 C0 01 02", 4), ("6B C0 01", 3), ("D8 C0", 2), ("0F", 1), ("A0 01 02", 3)):
            data = bytes.fromhex(text)
            insn = isa.decode(program(data + bytes(8), 0, 0), 0)
            self.assertEqual((insn.size, insn.data), (size, data), text)

    def test_prefixes(self):
        insn = isa.decode(program(bytes.fromhex("26 F2 3E F3 A4"), 0, 0), 0)  # the last of each kind counts
        self.assertEqual((insn.over, insn.rep, insn.prefixes, insn.op, insn.string), (isa.DS, 2, 4, 0xA4, True))
        self.assertIsNone(isa.decode(program(b"\x26" * 40, 0, 0), 0))

    def test_a_cut_off_instruction_is_none(self):
        for text in ("", "B8 01", "26", "8B 47", "9A 01 02 03"):
            self.assertIsNone(isa.decode(program(bytes.fromhex(text), 0, 0), 0))


class Flow(unittest.TestCase):
    def test_follows_branches_and_calls(self):
        # 0 call 8 / 3 jz 0 / 5 jmp 5 / 7 (nothing gets here) / 8 ret
        code = find([0xE8, 5, 0, 0x74, 0xFB, 0xEB, 0xFE, 0x90, 0xC3])
        self.assertEqual((offsets(code.insns), offsets(code.calls), code.computed), ([0, 3, 5, 8], [8], []))

    def test_far_jump_changes_the_segment(self):
        code = flow.find_code(program(bytes([0xEA, 0x15, 0x00, 0xFF, 0x1F, 0xC3])), [(SEG, 0)])  # 1FFF:0015 is 2000:0005
        self.assertIn((0x1FFF, 0x15), code.insns)
        self.assertNotIn((SEG, 5), code.insns)

    def test_switch(self):
        # jmp cs:[bx+5] / table of two / their code / a word behind them that would pass for a third
        code = find([0x2E, 0xFF, 0xA7, 5, 0, 9, 0, 10, 0, 0xC3, 0xC3, 9, 0])
        self.assertEqual((code.tables, code.computed), ({(SEG, 5): [9, 10]}, []))
        self.assertLessEqual({(SEG, 9), (SEG, 10)}, code.leaders)

    def test_one_pointer_is_no_table(self):
        code = find([0x2E, 0xFF, 0x26, 5, 0, 9, 0, 10, 0, 0xC3, 0xC3])  # jmp cs:[5]
        self.assertEqual(code.tables, {(SEG, 5): [9]})
        self.assertNotIn((SEG, 10), code.insns)

    def test_unknown_jumps_are_reported(self):
        for data in ([0xFF, 0xE3], [0xFF, 0xA7, 5, 0, 9, 0], [0xFF, 0x1F], [0x2E, 0xFF, 0xAF, 5, 0, 9, 0]):  # a register, DS, far
            self.assertEqual(find(data).computed, [(SEG, 0)], data)

    def test_where_the_program_comes_back_to(self):
        for data in ([0xCD, 0x10], [0xF4], [0xF3, 0xA4], [0x8E, 0xC8], [0xFF, 0xD3], [0x9A, 0, 0, 0, 0]):
            self.assertIn((SEG, len(data)), find(data + [0xC3]).leaders, data)
        self.assertNotIn((SEG, 1), find([0xA4, 0xC3]).leaders)  # without REP it just goes on

    def test_the_edge_of_a_segment(self):
        code = find([0x90, 0x90, 0xB8], offset=0xFFFD)  # the last one would lie across the edge
        self.assertEqual(offsets(code.insns), [0xFFFD, 0xFFFE])
        self.assertIn((SEG, 0xFFF0), flow.find_code(program(bytes([0xEB, 0xEE] + [0xC3] * 0xFFFE)), [(SEG, 0)]).leaders)


class Emit(unittest.TestCase):
    def emit(self, data, offset=0, **more):
        return emit_blocks.emit_code(program(bytes(data), offset), [(SEG, offset)], "t", **more)[0]

    def test_jump_inside_is_a_goto_and_outside_leaves(self):
        self.assertIn("goto L_0;", self.emit([0xEB, 0xFE]))
        text = self.emit([0xEB, 0x10])
        self.assertIn("c->ip = (uint16_t)(0x12u);", text)
        self.assertNotIn("goto L_12", text)

    def test_every_entry_names_its_bytes(self):
        self.assertRegex(self.emit([0x90, 0xC3], 5), r"\{0x20005u, 0x5u, t_2000_0005, 0x20005u, 2, 0x[0-9A-F]{8}u\}")

    def test_long_code_is_split(self):
        text = self.emit(([0x90] * 8 + [0x75, 0xF6]) * 4 + [0xC3], max_insns=9)  # four loops of nine, then RET
        self.assertEqual(text.count("static void t_"), 5)
        self.assertIn("    c->ip = 0xAu;\n}", text)
        # cut where nothing arrives (tools/cpu8/blocks.py): the rest is a function that can be entered at its start
        text = self.emit([0x90] * 10 + [0xC3], max_insns=4)
        self.assertEqual(text.count("static void t_"), 3)
        self.assertIn("    c->ip = 0x4u;\n}", text)
        self.assertIn("case 0x4u: goto L_4;", text)
        self.assertRegex(text, r"\{0x20004u, 0x4u, t_2000_0004, ")

    def test_code_that_overlaps_itself(self):
        # jz 3 lands inside mov ax, 0C3C3h: both readings are written, each with its own bytes
        text = self.emit([0x74, 0x01, 0xB8, 0xC3, 0xC3, 0xC3])
        self.assertIn("(b8 c3 c3)", text)
        self.assertIn("case 0x3u: goto L_3;", text)

    def test_everything_can_be_written_both_ways(self):
        for op in range(256):
            if op in isa.PREFIXES:
                continue
            for field in range(8) if isa.has_modrm(op) else (0,):
                self.assertIn("V30_CHECK(0x0u);", self.emit([op, 0x40 | field << 3, 1, 2, 3, 4, 5]))
        self.assertEqual(gen_interp.generate().count("static void v30_i"), 249)


if __name__ == "__main__":
    unittest.main()
