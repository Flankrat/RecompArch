# SPDX-License-Identifier: GPL-3.0-or-later
"""The 68000 front end (tools/m68k): decoding, finding code, writing it out.

What the instructions DO is checked by recomparch_m68k_test (tools/m68k_test), which needs a
compiler. All programs here are made up."""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from m68k import emit_blocks, flow, gen_interp, isa  # noqa: E402


def program(base, words):
    def read_word(addr):
        k = addr - base
        return words[k // 2] if 0 <= k < 2 * len(words) and not k & 1 else None
    return read_word


class Decode(unittest.TestCase):
    def test_how_many_opcodes_exist(self):
        found = [isa.decode(op) for op in range(65536)]
        # 45,815 real instructions (a second, independent decoder counts the same)
        self.assertEqual(sum(1 for i in found if i and i.name not in ("LINE_A", "LINE_F")), 45815)

    def test_known_words(self):
        for op, text in ((0x4E71, "NOP"), (0x4E75, "RTS"), (0x7E1F, "MOVEQ.l #31"), (0x2F3C, "MOVE.l #, -(A7)"),
                         (0x48E7, "MOVEM.l -(A7)"), (0x51CF, "DBf.w"), (0xC141, "EXG.l"), (0x4AFC, None),
                         (0x4AFA, None), (0x083A, "BTST.b d16(PC)")):
            insn = isa.decode(op)
            self.assertEqual(insn and insn.text, text, "%04X" % op)

    def test_no_byte_access_to_address_registers(self):
        for op in range(65536):
            i = isa.decode(op)
            if i and i.size == 1:
                self.assertNotIn(isa.AN, (i.src and i.src.mode, i.dst and i.dst.mode), "%04X" % op)

    def test_extension_words(self):
        for op, n in ((0x4E71, 0), (0x203C, 2), (0x303C, 1), (0x103C, 1), (0x33FC, 3), (0x23FC, 4), (0x6000, 1),
                      (0x6002, 0), (0x51C8, 1), (0x4CDF, 1), (0x0839, 3), (0x0179, 2)):
            self.assertEqual(isa.extension_words(isa.decode(op)), n, "%04X" % op)


class Flow(unittest.TestCase):
    # 1000 bsr.s 1008 / 1002 dbra d7,1000 / 1006 bra.s 100C / 1008 rts / 100A (data) / 100C jmp (a0) / nop
    WORDS = [0x6106, 0x51CF, 0xFFFC, 0x6004, 0x4E75, 0x4AFC, 0x4ED0, 0x4E71]

    def test_follows_branches_and_calls(self):
        code = flow.find_code(program(0x1000, self.WORDS), [0x1000])
        self.assertEqual(sorted(code.insns), [0x1000, 0x1002, 0x1006, 0x1008, 0x100C])
        self.assertEqual(code.calls, {0x1008})
        self.assertEqual(code.computed, [(0x100C, "jump")])
        self.assertIn(0x1002, code.leaders)  # where the call comes back

    def test_stops_at_the_end_of_the_program(self):
        code = flow.find_code(program(0, [0x4E71, 0x4E71, 0x4E71]), [0])
        self.assertEqual(sorted(code.insns), [0, 2])  # the last one's read-ahead word doesn't exist

    def test_absolute_and_relative_targets(self):
        for words, to in (([0x4EF9, 0x0012, 0x3456, 0], 0x123456), ([0x4EF8, 0x8000, 0], 0xFFFF8000),
                          ([0x4EFA, 0x0010, 0], 0x2012), ([0x6000, 0xFFF0, 0], 0x1FF2), ([0x4EF0, 0, 0], None)):
            insn = isa.decode(words[0])
            self.assertEqual(flow.known_target(0x2000, insn, words[1:]), to)

    def test_a_short_branch_can_go_back_128(self):
        self.assertEqual(flow.known_target(0x2000, isa.decode(0x6080), [0]), 0x1F82)
        self.assertEqual(flow.known_target(0x2000, isa.decode(0x607E), [0]), 0x2080)

    def test_goes_on_behind_instructions_that_may_trap(self):
        for op in (0x4E40, 0x4E76, 0x4181, 0x80C1, 0x81C1):  # trap #0, trapv, chk d1,d0, divu, divs d1,d0
            code = flow.find_code(program(0x1000, [op, 0x4E75, 0x4E71]), [0x1000])
            self.assertIn(0x1002, code.insns, "%04X" % op)
            self.assertIn(0x1002, code.leaders, "%04X" % op)  # the handler comes back there

    def test_follows_an_address_loaded_before(self):
        # lea 100C(pc),a2 / moveq #1,d0 / jsr (a2) / jsr (a2) / rts / nop / rts
        words = [0x45FA, 0x000A, 0x7001, 0x4E92, 0x4E75, 0x4E71, 0x4E75, 0x4E71]
        code = flow.find_code(program(0x1000, words), [0x1000])
        self.assertIn(0x100C, code.calls)
        self.assertEqual(code.computed, [])
        # movea.l (a0)+,a2 in between: not known any more
        words = [0x45FA, 0x000A, 0x2458, 0x4E92, 0x4E75, 0x4E71, 0x4E75, 0x4E71]
        code = flow.find_code(program(0x1000, words), [0x1000])
        self.assertEqual(code.computed, [(0x1006, "call")])

    def tables(self, words):
        code = flow.find_code(program(0x1000, words), [0x1000])
        self.assertEqual(code.computed, [])
        return code

    def test_table_of_distances(self):
        # move.w 1008(pc,d0.w),d0 / jmp 1008(pc,d0.w) / dc.w 6, 8, 10 / rts, rts, rts (each with a nop behind)
        code = self.tables([0x303B, 0x0006, 0x4EFB, 0x0002, 6, 8, 10, 0x4E75, 0x4E75, 0x4E75, 0x4E71])
        self.assertEqual(code.tables, [(0x1004, 0x1008, 3)])
        self.assertTrue({0x100E, 0x1010, 0x1012} <= set(code.insns))

    def test_table_of_addresses(self):
        # lea 100A(pc),a0 / movea.l 0(a0,d0.w),a0 / jmp (a0) / dc.l 1012, 1014 / rts / rts / nop
        code = self.tables([0x41FA, 0x0008, 0x2070, 0x0000, 0x4ED0, 0, 0x1012, 0, 0x1014, 0x4E75, 0x4E75, 0x4E71])
        self.assertEqual(code.tables, [(0x1008, 0x100A, 2)])

    def test_table_of_branches(self):
        # jmp 1004(pc,d0.w) / bra.w 100C / bra.w 100E / rts / rts / nop
        code = self.tables([0x4EFB, 0x0002, 0x6000, 0x0006, 0x6000, 0x0004, 0x4E75, 0x4E75, 0x4E71])
        self.assertEqual(code.tables, [(0x1000, 0x1004, 2)])
        self.assertTrue({0x100C, 0x100E} <= set(code.insns))


class Emit(unittest.TestCase):
    def test_jump_inside_is_a_goto_and_outside_leaves(self):
        text, _ = emit_blocks.emit_code(program(0x1000, Flow.WORDS), [0x1000], "t")
        self.assertIn("goto L_1000;", text)
        self.assertIn("goto L_1008;", text)
        self.assertIn("m68k_jump(c, ", text)
        self.assertNotIn("(op >>", text)  # registers are written in

    def test_numbers_are_folded(self):
        text, _ = emit_blocks.emit_code(program(0x2000, [0x4EBA, 0x0010, 0x4E75, 0x4E71]), [0x2000], "t")
        self.assertIn("0x2012u", text)

    def test_every_entry_names_its_bytes(self):
        text, _ = emit_blocks.emit_code(program(0x1000, Flow.WORDS), [0x1000], "t")
        self.assertRegex(text, r"\{0x1000u, t_001000, 0x1000u, 12, 0x[0-9A-F]{8}u\}")

    def test_every_form_can_be_written_both_ways(self):
        seen = set()
        for op in range(65536):
            insn = isa.decode(op)
            if insn is None or insn.form in seen:
                continue
            seen.add(insn.form)
            self.assertTrue(gen_interp.handler(insn))
            words = [op] + [0x0010] * (isa.extension_words(insn) + 1) + [0x4E71, 0x4E71]
            emit_blocks.emit_code(program(0x4000, words), [0x4000], "t")
        self.assertEqual(len(seen), 1527)


if __name__ == "__main__":
    unittest.main()
