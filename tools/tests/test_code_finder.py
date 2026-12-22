# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of what CodeFinder (tools/analyze.py) adds to the plain cutting rules: switch tables whose
address comes from far away, starts the code or the data names, tail calls, dead returns. Made-up
programs only.

  python tools/tests/test_code_finder.py
"""
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import analyze                                                                       # noqa: E402
from test_analyze_c1c import (BASE, TBL, Asm, addi, dsec, image, li, lis, ori, rng)   # noqa: E402

BLR, BCTR, BCTRL, MFLR, NOP = 0x4E800020, 0x4E800420, 0x4E800421, 0x7C0802A6, 0x60000000
FRAME = 0x9421FFE0            # stwu r1,-32(r1)
MTCTR_R0 = 0x7C0903A6
BGT = (12, 1)                 # bc 12,1: branch if greater


def lwz(rd, ra, d):
    return 32 << 26 | rd << 21 | ra << 16 | d & 0xFFFF


def stw(rs, ra, d):
    return 36 << 26 | rs << 21 | ra << 16 | d & 0xFFFF


def lwzx(rd, ra, rb):
    return 31 << 26 | rd << 21 | ra << 16 | rb << 11 | 23 << 1


def add(rd, ra, rb):
    return 31 << 26 | rd << 21 | ra << 16 | rb << 11 | 266 << 1


def cmplwi(ra, n):
    return 10 << 26 | ra << 16 | n


def find(program, seeds=()):
    analysis, functions = analyze.find_functions(program, seeds)
    return functions


def switch(a, table, load, cases=3, count=True):
    """A function's switch at a's end: compare, load(a) (leaves the target in r0), bctr, then the
    cases (each li; b out) and out: blr. Returns the case addresses."""
    if count:
        a.emit(cmplwi(3, cases - 1))
        guard = a.emit(0)
    load(a)
    a.emit(MTCTR_R0, BCTR)
    first = a.here
    out = first + 8 * cases
    targets = []
    for n in range(cases):
        targets.append(a.emit(li(3, n)))
        a.b(out)
    a.emit(BLR)
    if count:
        a.patch(guard, 16 << 26 | BGT[0] << 21 | BGT[1] << 16 | (out - guard) & 0xFFFC)
    return targets


class SwitchTables(unittest.TestCase):
    def one_table(self, a, targets, extra=(), table=TBL):
        functions = find(image(a, dsec(table, targets), *extra))
        self.assertEqual(rng(functions), [(BASE, a.here)])
        self.assertEqual([list(v) for v in functions[0].switch_tables.values()], [targets])

    def test_address_in_a_stack_slot(self):
        a = Asm()
        a.emit(FRAME, lis(9, 0x8010), addi(9, 9, 0), stw(9, 1, 16), li(9, 0))
        self.one_table(a, switch(a, TBL, lambda a: a.emit(lwz(4, 1, 16), lwzx(0, 4, 0))))

    def test_half_made_far_above_with_another_lis_of_the_register_between(self):
        a = Asm()
        a.emit(FRAME, lis(26, 0x8010))
        a.emit(*[NOP] * 40)
        a.emit(lis(3, 8), addi(3, 3, 1))
        self.one_table(a, switch(a, TBL, lambda a: a.emit(addi(3, 26, 0), lwzx(0, 3, 0))))

    def test_sum_then_plain_load(self):
        a = Asm()
        a.emit(FRAME, lis(9, 0x8010), addi(9, 9, -8))
        self.one_table(a, switch(a, TBL, lambda a: a.emit(add(4, 0, 9), lwz(0, 4, 8))))

    def test_a_call_between_clears_a_volatile_register(self):
        a = Asm()
        a.emit(FRAME, lis(9, 0x8010))
        a.bl(BASE + 0x400)
        switch(a, TBL, lambda a: a.emit(addi(4, 9, 0), lwzx(0, 4, 0)), count=False)
        functions = find(image(a, dsec(TBL, [1, 2, 3])))
        self.assertFalse(any(f.switch_tables for f in functions))

    def test_table_told_by_its_entries_alone(self):
        # the table's address comes in as an argument: only the data says where the cases are
        a = Asm()
        a.emit(FRAME)
        targets = switch(a, TBL, lambda a: a.emit(lwzx(0, 5, 0)))
        functions = find(image(a, dsec(TBL, targets)))
        self.assertEqual(rng(functions), [(BASE, a.here)])
        self.assertEqual([list(v) for v in functions[0].switch_tables.values()], [targets])

    def test_a_list_of_functions_is_no_orphan_table(self):
        a = Asm()
        a.emit(FRAME, lwzx(0, 5, 0), MTCTR_R0, BCTR)
        starts = [a.emit(FRAME, BLR) for _ in range(3)]
        functions = find(image(a, dsec(TBL, starts)))
        self.assertEqual([f.start for f in functions], [BASE] + starts)
        self.assertFalse(functions[0].switch_tables)

    def test_a_call_through_a_list_of_empty_functions_is_no_switch(self):
        a = Asm()
        a.emit(lis(9, 0x8010), addi(9, 9, 0), lwzx(12, 9, 3), 0x7D8903A6, BCTR)
        starts = [a.emit(BLR) for _ in range(4)]
        functions = find(image(a, dsec(TBL, starts)))
        self.assertEqual([f.start for f in functions], [BASE] + starts)

    def test_an_entry_outside_the_function_refuses_a_counted_table(self):
        a = Asm()
        a.emit(FRAME, lis(9, 0x8010), addi(9, 9, 0), stw(9, 1, 16), li(9, 0))
        targets = switch(a, TBL, lambda a: a.emit(lwz(4, 1, 16), lwzx(0, 4, 0)))
        functions = find(image(a, dsec(TBL, targets[:2] + [0x90000000])))
        self.assertFalse(any(f.switch_tables for f in functions))

    def test_a_table_stays_found_when_a_later_cut_hides_its_address(self):
        a = Asm()
        a.emit(FRAME, lis(17, 0x8010), addi(17, 17, 0))
        inner = a.emit(*[NOP] * 30)
        targets = switch(a, TBL, lambda a: a.emit(lwzx(0, 17, 0)))
        a.emit(FRAME)
        a.b(inner)            # another function jumps in: the first one is cut there
        functions = find(image(a, dsec(TBL, targets)))
        holder = next(f for f in functions if f.start == inner)
        self.assertEqual([list(v) for v in holder.switch_tables.values()], [targets])


class Starts(unittest.TestCase):
    def test_a_callback_the_code_names(self):
        a = Asm()
        a.emit(FRAME, lis(3, 0x8000), addi(3, 3, 0x4018), BLR)
        a.emit(NOP, BLR)      # 4010: swept
        callback = a.emit(BLR)       # 4018: an empty function after a return
        self.assertEqual(callback, BASE + 0x18)
        self.assertEqual([f.start for f in find(image(a))], [BASE, BASE + 0x10, callback])

    def test_an_empty_callback_after_a_tail_call(self):
        a = Asm()
        a.emit(FRAME, lis(3, 0x8000), addi(3, 3, 0x4014))
        a.b(BASE + 0x20)
        a.emit(NOP)
        callback = a.emit(BLR)
        a.patch(BASE + 0x10, BCTR)          # 4010: bctr, then what would be its dead return
        a.emit(0, 0, FRAME, BLR)
        self.assertIn(callback, [f.start for f in find(image(a))])

    def test_a_round_number_that_names_code_is_no_start(self):
        a = Asm()
        a.emit(FRAME, lis(3, 0x8000), addi(3, 3, 0x4014), cmplwi(4, 1))
        a.b(BASE + 0x18)
        a.emit(NOP, BLR)                    # 4014 follows a jump, but is no function's beginning
        b = Asm(BASE + 0x100)
        b.emit(lis(3, 0x8000), addi(3, 3, 0x4014), BLR)
        a.emit(*[0] * ((0x100 - 4 * len(a.w)) // 4), *b.w)
        self.assertEqual([f.start for f in find(image(a))], [BASE, BASE + 0x100])

    def test_a_label_the_code_names_in_itself_is_no_start(self):
        a = Asm()
        a.emit(lis(3, 0x8000), ori(3, 3, 0x4010))
        a.b(BASE + 0x10)
        a.emit(NOP)
        a.emit(NOP, BLR)
        self.assertEqual(rng(find(image(a))), [(BASE, a.here)])

    def test_a_pointer_to_a_function_after_a_call_that_never_returns(self):
        a = Asm()
        a.emit(FRAME)
        a.bl(BASE)            # (say, exit)
        after = a.emit(FRAME, NOP, BLR)
        self.assertEqual([f.start for f in find(image(a, dsec(TBL, [after])))], [BASE, after])
        self.assertEqual([f.start for f in find(image(a, dsec(TBL, [after + 4])))], [BASE])


    def test_a_number_that_names_the_middle_of_a_prologue_is_no_start(self):
        a = Asm()
        a.emit(NOP, BLR)
        a.emit(MFLR, stw(0, 1, 4), FRAME, BLR)      # an older compiler's prologue
        found = find(image(a, dsec(TBL, [BASE + 0x10])))
        self.assertEqual([f.start for f in found], [BASE, BASE + 8])


class Ends(unittest.TestCase):
    def test_a_branch_to_the_next_functions_frame_is_a_tail_call(self):
        a = Asm()
        a.emit(cmplwi(3, 0))
        a.b(BASE + 0xC)
        a.emit(BLR)
        a.emit(FRAME, BLR)
        self.assertEqual(rng(find(image(a))), [(BASE, BASE + 0xC), (BASE + 0xC, BASE + 0x14)])

    def test_older_prologue_with_lr_first(self):
        a = Asm()
        a.b(BASE + 8)
        a.emit(BLR)
        a.emit(MFLR, stw(0, 1, 4), FRAME, BLR)
        self.assertEqual(rng(find(image(a))), [(BASE, BASE + 8), (BASE + 8, a.here)])

    def test_the_return_nothing_reaches_belongs_to_the_function_before(self):
        a = Asm()
        a.emit(lwz(12, 3, 0), 0x7D8903A6, BCTR, BLR)
        a.emit(FRAME, BLR)
        self.assertEqual(rng(find(image(a))), [(BASE, BASE + 0x10), (BASE + 0x10, a.here)])

    def test_an_empty_function_something_calls_stays_one(self):
        a = Asm()
        a.emit(FRAME)
        a.bl(BASE + 0xC)
        a.emit(BCTR)
        a.emit(BLR)
        self.assertEqual(rng(find(image(a))), [(BASE, BASE + 0xC), (BASE + 0xC, BASE + 0x10)])

    def test_aligning_nops_belong_to_the_function_before(self):
        a = Asm()
        a.emit(0x4C000064, NOP)                 # rfi; nop
        a.emit(stw(0, 4, 0), BLR)
        self.assertEqual(rng(find(image(a))), [(BASE, BASE + 8), (BASE + 8, a.here)])

    def test_empty_functions_in_a_row_stay_apart(self):
        a = Asm()
        a.emit(BLR, BLR, BLR)
        self.assertEqual(rng(find(image(a))), [(BASE + 4 * n, BASE + 4 * n + 4) for n in range(3)])


if __name__ == '__main__':
    unittest.main()
