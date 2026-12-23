# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of what CodeFinder (tools/analyze.py) adds to the plain cutting rules: switch tables whose
address comes from far away, starts the code or the data names, tail calls, dead returns. Made-up
programs only.

  python tools/tests/test_code_finder.py
"""
import contextlib
import io
import os
import sys
import time
import unittest
import unittest.mock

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


class OneRule(unittest.TestCase):
    def finder(self, a, *sections):
        """A CodeFinder that has run nothing yet, for asking one rule at a time (in find, another
        rule may find what this one missed)."""
        finder = analyze.CodeFinder(image(a, *sections), ())
        finder.steps_left = 1000
        return finder


class SwitchTables(OneRule):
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

    def variables_on_the_stack(self, n, between, table=None, cases=3):
        """A function that keeps a variable in a stack slot, as code compiled without optimising
        does (n times: load it, `between`, store it back), then a switch whose table address is
        loaded from that slot. table: what the slot holds first (else a parameter)."""
        a = Asm()
        a.emit(FRAME)
        if table is not None:
            a.emit(lis(5, table >> 16), ori(5, 5, table & 0xFFFF), stw(5, 1, 8))
        else:
            a.emit(stw(4, 1, 8))
        for k in range(n):
            a.emit(lwz(5, 1, 8), *between(k), stw(5, 1, 8))

        def load(a):
            a.emit(lwz(4, 1, 8), lwzx(0, 4, 0))
        return a, switch(a, TBL, load, cases)

    def timed_find(self, a, *sections):
        """The functions, and what was said on standard error; at most ten seconds of processor time
        (the old search would take years)."""
        said, before = io.StringIO(), time.process_time()
        with contextlib.redirect_stderr(said):
            functions = find(image(a, *sections))
        self.assertLess(time.process_time() - before, 10)
        return functions, said.getvalue()

    def test_a_slot_loaded_and_stored_200_times(self):
        # each load asks for every store so far, and each store for the load before it
        a, targets = self.variables_on_the_stack(200, lambda k: (), TBL, cases=2)
        functions, said = self.timed_find(a, dsec(TBL, targets))
        self.assertEqual([list(v) for v in functions[0].switch_tables.values()], [targets])
        self.assertEqual(said, '')
        a, _ = self.variables_on_the_stack(200, lambda k: ())     # (nothing constant in it: no table)
        self.assertEqual(self.timed_find(a)[0][0].switch_tables, {})
        a, _ = self.variables_on_the_stack(200, lambda k: (addi(5, 5, 1),))      # a counter
        self.assertEqual(self.timed_find(a)[0][0].switch_tables, {})

    def test_a_search_that_is_stopped_says_so_and_takes_no_table(self):
        # (two cases: too few for a table to be told by its entries alone)
        a, targets = self.variables_on_the_stack(200, lambda k: (), TBL, cases=2)
        analysis, functions = analyze.find_functions(image(a, dsec(TBL, targets)))
        jump = next(address for address, word in analysis.words.items() if word == BCTR)
        self.assertEqual([f.switch_tables for f in functions], [{jump: targets}])
        with unittest.mock.patch.object(analyze, 'TABLE_STEP_LIMIT', 5000):
            lines = []
            analysis, functions = analyze.find_functions(image(a, dsec(TBL, targets)), (), lines.append)
            said = self.timed_find(a, dsec(TBL, targets))[1]      # without a log: on standard error
        self.assertEqual([f.switch_tables for f in functions if f.switch_tables], [])
        self.assertEqual(analysis.unfinished_tables, {jump})
        for text in (lines[-1], said):
            self.assertIn('treated as not found', text)
            self.assertIn('%08X' % jump, text)

    def test_the_worst_functions_end_too(self):
        # values that multiply (every round adds another number), and very many stores
        for n, between in ((1500, lambda k: (addi(5, 5, 4 * k),)), (4000, lambda k: ())):
            a, _ = self.variables_on_the_stack(n, between, TBL)
            self.assertEqual(self.timed_find(a)[0][0].switch_tables, {})

    def test_all_jumps_of_a_program_share_a_limit(self):
        a = Asm()
        parts = []
        for _ in range(4):
            start = a.here
            a.emit(FRAME, stw(4, 1, 8))
            for k in range(60):
                a.emit(lwz(5, 1, 8), addi(5, 5, 4 * k), stw(5, 1, 8))
            switch(a, TBL, lambda a: a.emit(lwz(4, 1, 8), lwzx(0, 4, 0)))
            parts.append(start)
        with unittest.mock.patch.multiple(analyze, TABLE_STEP_LIMIT=20000, PROGRAM_TABLE_STEP_LIMIT=50000):
            lines = []
            analysis, _ = analyze.find_functions(image(a), parts, lines.append)
        self.assertEqual(len(analysis.unfinished_tables), 4)
        self.assertGreaterEqual(analysis.program_steps_left, 0)
        self.assertLess(analysis.program_steps_left, 20000)

    def test_a_table_that_leaves_the_function_late_costs_its_looks(self):
        # (1,000 cases, and only the last one is a place outside: 1,000 entries were looked at)
        a, targets = self.variables_on_the_stack(1, lambda k: (), TBL, cases=1000)
        program = image(a, dsec(TBL, targets[:-1] + [BASE + 0x40000]))
        for limit, stopped in ((analyze.TABLE_STEP_LIMIT, 0), (900, 1)):
            with unittest.mock.patch.object(analyze, 'TABLE_STEP_LIMIT', limit):
                analysis, _ = analyze.find_functions(program, (), [].append)
            self.assertEqual(len(analysis.unfinished_tables), stopped)

    def test_a_call_between_clears_a_volatile_register(self):
        a = Asm()
        a.emit(FRAME, lis(9, 0x8010))
        a.bl(BASE + 0x400)
        switch(a, TBL, lambda a: a.emit(addi(4, 9, 0), lwzx(0, 4, 0)), count=False)
        functions = find(image(a, dsec(TBL, [1, 2, 3])))
        self.assertFalse(any(f.switch_tables for f in functions))

    def test_what_a_register_may_hold(self):
        a = Asm()
        a.emit(FRAME, lis(4, 0x8010), lis(29, 0x8011))
        before = a.here
        a.bl(BASE)
        after = a.here
        a.emit(BLR)
        finder = self.finder(a)
        self.assertEqual(finder.possible_constants(4, before, BASE), {0x80100000})
        self.assertEqual(finder.possible_constants(4, after, BASE), set())       # (the call changed r4)
        self.assertEqual(finder.possible_constants(29, after, BASE), {0x80110000})

    def test_what_makes_a_table(self):
        a = Asm()
        a.emit(*[NOP] * 20, BLR)
        inside = [BASE + 4, BASE + 8, BASE + 12]
        for entries, count, first, answer in (
                (inside, None, BASE, inside), (inside, 2, BASE, inside[:2]), (inside[:2], None, BASE, None),
                (inside, 3, BASE + 8, None), (inside + [BASE + 0x1000], 4, BASE, None), (inside, 1, BASE, None)):
            finder = self.finder(a, dsec(TBL, entries + [0]))
            self.assertEqual(finder.checked_table(TBL, count, first), answer, (entries, count, first))
        self.assertIsNone(finder.checked_table(TBL + 2, 3, BASE))
        # a load with a constant of its own (lwz 0,8(rX)): the table is that much further on
        a = Asm()
        a.emit(FRAME, lis(9, 0x8010))
        targets = switch(a, TBL, lambda a: a.emit(add(4, 0, 9), lwz(0, 4, 8)), cases=2)
        jump = next(address for address, word in self.finder(a).words.items() if word == BCTR)
        for table, answer in ((TBL + 8, targets), (TBL, None)):
            self.assertEqual(self.finder(a, dsec(table, targets)).find_switch_targets(jump, BASE), answer)

    def test_three_words_in_a_row_make_an_orphan_table(self):
        a = Asm()
        a.emit(FRAME)
        targets = switch(a, TBL, lambda a: a.emit(lwzx(0, 5, 0)), cases=4)
        for sections, found in (((dsec(TBL, targets[:3]),), True),
                                ((dsec(TBL, targets[:2]),), False),
                                ((dsec(TBL, targets[:2]), dsec(TBL + 0x100, targets[2:])), False),       # a gap
                                ((dsec(TBL, targets[:2] + [0] + targets[2:]),), False),
                                ((dsec(TBL, [targets[0], targets[1] + 2, targets[2]]),), False)):
            functions = find(image(a, *sections))
            self.assertEqual(any(f.switch_tables for f in functions), found, sections)

    def test_a_function_in_the_run_ends_it(self):
        a = Asm()
        a.emit(FRAME)
        targets = switch(a, TBL, lambda a: a.emit(lwzx(0, 5, 0)), cases=4)
        a.patch(targets[1], FRAME)        # (opens a frame: a function's beginning, not a case)
        finder = self.finder(a, dsec(TBL, targets[:3]))
        self.assertEqual(finder.adopt_orphan_tables(finder.run_partition()), 0)

    def test_a_table_that_was_read_is_not_adopted_by_another_jump(self):
        a = Asm()
        a.emit(FRAME, cmplwi(3, 2), lis(4, 0x8010), addi(4, 4, 0), lwzx(0, 4, 0), MTCTR_R0)
        read = a.emit(BCTR)
        targets = [a.emit(lwzx(0, 5, 0), MTCTR_R0), a.emit(NOP), a.emit(NOP)]
        other = a.emit(BCTR)
        a.emit(BLR)
        functions = find(image(a, dsec(TBL, targets)))
        tables = {k: v for f in functions for k, v in f.switch_tables.items()}
        self.assertEqual(tables.get(read), targets)
        self.assertNotIn(other, tables)

    def limited(self, *before_load):
        """A function without a frame: these words, then a switch without a cmplwi. Its functions."""
        a = Asm()
        a.emit(lis(9, 0x8010), addi(9, 9, 0), *before_load)
        targets = switch(a, TBL, lambda a: a.emit(lwzx(0, 9, 0)), count=False)
        return a, targets, find(image(a, dsec(TBL, targets)))

    def test_what_limits_a_switch_without_a_frame(self):
        a, targets, functions = self.limited(cmplwi(3, 2))
        self.assertEqual(rng(functions), [(BASE, a.here)])
        self.assertEqual([list(v) for v in functions[0].switch_tables.values()], [targets])
        # nothing else does: an index times 4, a byte times 4, cmpwi, cmpw
        for word in (0x5460103A, 0x546015BA, 0x2C030002, 0x7C032000, NOP):
            functions = self.limited(word)[2]
            self.assertFalse(any(f.switch_tables for f in functions), hex(word))

    def test_a_frame_over_32_kb_is_a_frame(self):
        stwux_r1 = 0x7C21016E | 12 << 11                          # stwux r1,r1,r12
        a, targets, functions = self.limited(lis(12, -1), stwux_r1)
        self.assertEqual([list(v) for v in functions[0].switch_tables.values()], [targets])

    def test_a_call_through_a_list_after_the_frame_is_closed(self):
        a = Asm()
        a.emit(FRAME, lis(9, 0x8010), addi(9, 9, 0), lwzx(12, 9, 3), 0x7D8903A6, 0x38210020, BCTR)
        starts = [a.emit(BLR) for _ in range(4)]
        functions = find(image(a, dsec(TBL, starts)))
        self.assertEqual([f.start for f in functions], [BASE] + starts)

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

    def test_half_an_address_is_gone_when_its_register_is_written(self):
        a = Asm()
        a.emit(FRAME, lis(3, 0x8000), NOP, addi(4, 3, 0x411C), BLR)
        b = Asm(BASE + 0x100)
        b.emit(FRAME)
        b.b(BASE + 0x120)                                        # (over the frame at 411C)
        b.emit(*[NOP] * 5, FRAME, NOP, BLR)
        a.emit(*[0] * ((0x100 - 4 * len(a.w)) // 4), *b.w)
        self.assertIn(BASE + 0x11C, [f.start for f in find(image(a))])
        a.patch(BASE + 8, lwz(3, 5, 0))                          # now r3 holds something else
        self.assertNotIn(BASE + 0x11C, [f.start for f in find(image(a))])

    def test_a_frame_the_code_names_in_itself_is_no_start(self):
        a = Asm()
        a.emit(cmplwi(3, 0), lis(3, 0x8000), addi(3, 3, 0x4014))
        a.b(BASE + 0x18)
        a.emit(NOP, FRAME, NOP, BLR)
        self.assertEqual(rng(find(image(a))), [(BASE, a.here)])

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


class Ends(OneRule):
    def test_a_branch_to_the_next_functions_frame_is_a_tail_call(self):
        a = Asm()
        a.emit(cmplwi(3, 0))
        a.b(BASE + 0xC)
        a.emit(BLR)
        a.emit(FRAME, BLR)
        self.assertEqual(rng(find(image(a))), [(BASE, BASE + 0xC), (BASE + 0xC, BASE + 0x14)])

    def test_a_frame_that_follows_no_end_is_no_tail_call(self):
        a = Asm()
        a.emit(cmplwi(3, 0))
        a.b(BASE + 0x10)
        a.emit(BLR, NOP, FRAME, BLR)
        self.assertEqual(rng(find(image(a))), [(BASE, a.here)])

    def test_a_return_something_branches_to_stays_a_function(self):
        a = Asm()
        a.b(BASE + 8)
        blr = a.emit(BLR)
        a.emit(FRAME, cmplwi(3, 0), BLR)
        self.assertEqual(rng(find(image(a)))[0], (BASE, BASE + 8))
        last = a.emit(FRAME)
        a.b(blr)
        self.assertIn(last, [f.start for f in find(image(a))])
        self.assertEqual(self.finder(a).skip_dead_return(blr, a.here), blr)
        a.patch(last + 4, NOP)                                   # without the branch it is a dead return
        self.assertEqual(self.finder(a).skip_dead_return(blr, a.here), blr + 4)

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
