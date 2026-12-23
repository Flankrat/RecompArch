# SPDX-License-Identifier: GPL-3.0-or-later
"""The front ends of the SNES's processors (tools/w65816, tools/spc700): decoding, finding code, writing it out.

What the instructions DO is checked by recomparch_w65816_test and recomparch_spc700_test, which need a
compiler. All programs here are made up."""

import random
import sys
import tracemalloc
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

    def test_a_loop_back_into_a_function_returns_with_it(self):
        # 8000: JSR 8006; NOP; BRA 8000 / 8006: SEP #$20; BRA 800B; NOP / 800B: BNE 8006; RTS. RTS is found last.
        code, at = self.modes([0x20, 0x06, 0x80, 0xEA, 0x80, 0xFA, 0xE2, 0x20, 0x80, 0x01, 0xEA, 0xD0, 0xF9, 0x60], 0)
        self.assertIn((0x8003, 2), at)
        self.assertNotIn((0x8003, 0), at)

    def test_two_functions_share_an_end(self):
        # 8000: JSR 8008; NOP; JSR 800C; RTS / 8008: SEP #$20; BRA 800D / 800C: NOP / 800D: RTS
        code, at = self.modes([0x20, 0x08, 0x80, 0xEA, 0x20, 0x0C, 0x80, 0x60, 0xE2, 0x20, 0x80, 0x01, 0xEA, 0x60], 0)
        self.assertIn((0x8003, 2), at)       # the first comes back with a narrow A
        self.assertEqual([m for a, m in at if a == 0x8007], [2])       # and the second as it was called


def one_function_at_a_time(read_byte, entries):
    """What find_code finds, the slow way: every function walks all its code itself. None if the program holds what this
    doesn't know (a jump into the middle of an instruction can lead to anything)."""
    found, leaders, todo, seen, exits, waiting = set(), set(), [], set(), {}, {}

    def arrive(func, k):
        if read_byte(k & 0xFFFFFF) is not None:
            leaders.add(k)
            if (func, k) not in seen:
                todo.append((func, k))

    for e in entries:
        arrive(e, e)
    while todo:
        while todo:
            func, k = todo.pop()
            while (func, k) not in seen:
                seen.add((func, k))
                insn = isa.decode(read_byte, k & 0xFFFFFF, k >> 24)
                if insn is None:
                    break
                found.add(k)
                mode, behind = k >> 24, (k & 0xFFFFFF) + insn.length
                to = flow.known_target(read_byte, k & 0xFFFFFF, insn)
                if insn.name in ("PHP", "XCE", "RTL", "WAI") or insn.flow in ("computed", "block") or insn.flow == "call" and to is None:
                    return None
                if insn.flow == "call":
                    arrive(key(mode, to), key(mode, to))
                    waiting.setdefault(key(mode, to), set()).add((func, behind))
                    for m in exits.get(key(mode, to), ()):
                        arrive(func, key(m, behind))
                elif to is not None:
                    arrive(func, key(mode, to))
                if insn.name == "RTS" and mode not in exits.setdefault(func, set()):
                    exits[func].add(mode)
                    for caller, at in waiting.get(func, ()):
                        arrive(caller, key(mode, at))
                if insn.flow not in ("next", "branch"):
                    break
                value = read_byte((k & 0xFFFFFF) + 1) or 0
                k = key({"REP": mode & ~(value >> 4 & 3), "SEP": mode | value >> 4 & 3, "PLP": func >> 24}.get(insn.name, mode), behind)
        for target, callers in waiting.items():
            if not exits.get(target):
                for caller, at in callers:
                    arrive(caller, key(target >> 24, at))
    return found, leaders


class Reference(unittest.TestCase):
    def test_made_up_programs(self):
        rnd, sizes = random.Random(65816), []
        for _ in range(2000):
            data = bytearray()
            for _ in range(rnd.randrange(4, 24)):
                to = 0x8000 + rnd.randrange(0, 60)
                data += bytes(rnd.choice(([0xEA], [0x60], [0x28], [0xC2, rnd.choice((0x10, 0x20, 0x30))], [0xE2, rnd.choice((0x10, 0x20, 0x30))],
                                          [0xA9, 1], [0xD0, rnd.randrange(256)], [0x80, rnd.randrange(256)], [0x20, to & 0xFF, to >> 8],
                                          [0x20, to & 0xFF, to >> 8], [0x4C, to & 0xFF, to >> 8])))
            names = [key(rnd.randrange(4), 0x8000 + rnd.randrange(len(data))) for _ in range(rnd.randrange(1, 5))]
            code = flow.find_code(program(0x8000, data), names)
            slow = one_function_at_a_time(program(0x8000, data), names)
            if slow is None:
                continue
            places, leaders = slow
            self.assertEqual(set(code.insns), places, (data.hex(), names))
            self.assertLessEqual(leaders, code.leaders, (data.hex(), names))
            for extra in code.leaders - leaders:     # a PLP that gives different widths back in two functions
                self.assertEqual(data[(extra & 0xFFFFFF) - 0x8001], 0x28, (data.hex(), names))
            sizes.append(len(code.insns))
        self.assertGreater(len(sizes), 1000)
        self.assertGreater(sum(sizes), 1000 * 10)


class Dense(unittest.TestCase):
    """A game that is code all over, and a console's list with every place of it: the work and the memory must grow with the
    program, not with the program times the list (snes-tests' cputest took over 1.7 GB that way)."""

    def test_every_place_of_a_dense_program_named(self):
        # 2,000 pieces of 16 bytes: LDA #; BEQ over; JSR to another piece; PHP; PLP; BNE over; JMP to a third; NOP
        pieces, data = 2000, bytearray()
        for k in range(pieces):
            a, b = 0x8000 + (k * 7 + 3) % pieces * 16, 0x8000 + (k * 13 + 5) % pieces * 16
            data += bytes([0xA9, k & 0xFF, 0xF0, 0x03, 0x20, a & 0xFF, a >> 8, 0x08, 0x28, 0xD0, 0x03, 0x4C, b & 0xFF, b >> 8, 0xEA, 0x60 if k % 50 == 0 else 0xEA])
        reads = 0

        def read_byte(addr):
            nonlocal reads
            reads += 1
            if reads > 3000000:
                raise AssertionError("the finder walks the same places again and again")
            return data[addr - 0x8000] if 0x8000 <= addr < 0x8000 + len(data) else None

        named = [key(2, 0x8000 + 16 * k + d) for k in range(pieces) for d in (0, 2, 4, 7, 8, 9, 11, 14, 15)]
        tracemalloc.start()
        try:
            code = flow.find_code(read_byte, named)
            top = tracemalloc.get_traced_memory()[1]
        finally:
            tracemalloc.stop()
        self.assertGreaterEqual(len(code.insns), len(named))
        self.assertLess(top, 60 * 1000 * 1000)       # 18,000 places

    def test_a_long_chain_of_calls(self):
        # 2,000 functions, each JSR to the next; RTS, the last only RTS (or SEP #$20; RTS). Every place named, in two orders. With
        # the places behind the calls already walked, the last RTS goes back up the whole chain at once: it once did so by
        # recursion, four Python frames per level, and stopped with RecursionError from 250 levels on
        levels = 2000
        for last, width in (([0x60], 0), ([0xE2, 0x20, 0x60], 2)):
            data = bytearray()
            for k in range(levels):
                to = 0x8000 + 4 * (k + 1)
                data += bytes([0x20, to & 0xFF, to >> 8, 0x60])
            data += bytes(last)
            # the places behind the calls named last (so walked first), the functions from the last to the first; then the other way
            for named in ([key(0, 0x8000 + 4 * k) for k in reversed(range(levels + 1))] + [key(0, 0x8000 + 4 * k + 3) for k in range(levels)],
                          [key(0, 0x8000 + 4 * k + d) for k in range(levels + 1) for d in (0, 3)]):
                code = flow.find_code(program(0x8000, data), named)
                self.assertEqual(len(code.calls), levels)
                self.assertEqual([k for k in range(levels) if key(width, 0x8000 + 4 * k + 3) not in code.insns], [])


class Emit(unittest.TestCase):
    def test_a_function_holds_both_widths(self):
        text, _ = emit_blocks.emit_code(program(0x8000, [0xC2, 0x30, 0xA9, 1, 2, 0xE2, 0x20, 0x80, 0xF7]), [key(3, 0x8000)], "t")
        self.assertEqual(text.count("static void t_"), 1)
        self.assertIn("goto L_2008000;", text)       # BRA back, now with a narrow A only: a place of its own

    def test_behind_plp_the_mode_is_asked(self):
        text, _ = emit_blocks.emit_code(program(0x8000, [0x28, 0x60]), [key(1, 0x8000)], "t")
        self.assertIn("W65816_EXPECT(1u, 0x8001u);", text)


class Spc700Flow(unittest.TestCase):
    def test_follows_jumps_and_calls(self):  # CALL 0208; BNE 0200; JMP [!0300+X] / 0208: RET
        code = sflow.find_code(program(0x200, [0x3F, 0x08, 0x02, 0xD0, 0xFB, 0x1F, 0x00, 0x03, 0x6F]), [0x200])
        self.assertEqual(sorted(code.insns), [0x200, 0x203, 0x205, 0x208])
        self.assertEqual(code.calls, {0x208})
        self.assertEqual(code.computed, [0x205])


if __name__ == "__main__":
    unittest.main()
