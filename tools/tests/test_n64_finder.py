#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The N64 finder: hand-made code, the package's small.json, and the bench (Lua and zlib, four builds, where
only one function that calls nothing is given and all others have to be found).

  python test_n64_finder.py [--help] [unittest's options]
  N64_TESTS, N64_BENCH = folders with small.json / the o_*.bin files (default: n64-tests and
  n64-bench beside this file; without them what needs them is skipped)
"""
import glob
import json
import os
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.dirname(HERE), HERE]
from mips import emit, flow, isa, vr4300               # noqa: E402
from mips import n64_finder                            # noqa: E402
from mips.n64_finder import N64Program                 # noqa: E402
from words import *                                    # noqa: E402,F403

DATA = TESTS
BASE = 0x80001000


def find(words, base=BASE, entries=None, **kw):
    return N64Program(vr4300.VR4300, [flow.Piece(base, data(words))], [base] if entries is None else entries,
                      **kw).find()


def starts(prog):
    return [(f.start - prog.pieces[0].base) // 4 for f in prog.functions]


def sizes(prog):
    return [(b - a) // 4 for a, b in map(prog.span, prog.functions)]


def at(n):
    """The address of word n."""
    return BASE + 4 * n


class Ends(unittest.TestCase):
    def test_one_after_the_other(self):
        p = find([addiu(V0, A0, 1), RETURN, NOP, addiu(V0, A0, 2), RETURN, NOP, NOP, NOP, RETURN, addiu(V0, 0, 3)])
        self.assertEqual((starts(p), sizes(p)), ([0, 3, 8], [3, 3, 2]))

    def test_a_branch_past_a_return_keeps_going(self):
        p = find([beq(A0, 0, 3), NOP, RETURN, addiu(V0, 0, 1), RETURN, addiu(V0, 0, 2), RETURN, NOP])
        self.assertEqual((starts(p), sizes(p)), ([0, 6], [6, 2]))

    def test_branch_without_a_choice(self):
        # b over a hole: what is in the hole is a function of its own
        p = find([addiu(SP, SP, -8), beq(0, 0, 1), NOP, addiu(SP, SP, 8), RETURN, NOP, beq(0, 0, -1), NOP,
                  RETURN, NOP])
        self.assertEqual(starts(p)[:1], [0])
        self.assertEqual(sizes(p)[0], 6)

    def test_likely_branch(self):
        p = find([beql(A0, 0, 3), addiu(V0, 0, 1), RETURN, NOP, NOP, RETURN, NOP, RETURN, NOP])
        self.assertEqual((starts(p), sizes(p)), ([0, 7], [7, 2]))

    def test_known_start_cuts(self):
        p = find([jal(at(4)), NOP, j(at(0)), NOP, addiu(V0, 0, 1), RETURN, NOP])
        self.assertEqual(starts(p), [0, 4])

    def test_eret_has_no_delay_slot(self):
        p = find([0x401A7000, ERET, addiu(V0, 0, 1), RETURN, NOP])
        self.assertEqual((starts(p), sizes(p)), ([0, 2], [2, 3]))
        self.assertEqual(p.functions[0].blocks[BASE].kind, 'eret')

    def test_filler_up_to_a_multiple_of_16(self):
        filler = 0x04170001        # no instruction
        p = find([RETURN, NOP, filler, filler, RETURN, addiu(V0, 0, 1)])
        self.assertEqual(starts(p), [0, 4])
        p = find([RETURN, NOP, filler, RETURN, addiu(V0, 0, 1), NOP])     # not on a multiple of 16: no filler
        self.assertEqual(starts(p), [0])

    def test_endless_loop(self):
        loop = [addiu(SP, SP, -8), j(at(1)), NOP]
        self.assertEqual(starts(find(loop + [addiu(SP, SP, -8), j(at(4)), NOP, RETURN, NOP])), [0, 3, 6])

    def test_shared_ending_stays_one(self):
        p = find([addiu(V0, 0, 1), beq(A0, 0, 1), NOP, addiu(V0, V0, 1), RETURN, NOP, addiu(V0, 0, 2), j(at(3)), NOP],
                 entries=[BASE, at(6)])
        self.assertEqual(starts(p), [0, 6])
        owners = [a for f in p.functions for a in f.blocks]
        self.assertEqual(len(owners), len(set(owners)))


class NoReturn(unittest.TestCase):
    FRAME = [addiu(SP, SP, -24), sw(RA, 16, SP)]
    LEAVE = [lw(RA, 16, SP), RETURN, addiu(SP, SP, 24)]

    def test_next_one_takes_a_frame(self):
        p = find([*self.FRAME, jal(0x80200000), NOP, *self.FRAME, jal(0x80200010), NOP, *self.LEAVE])
        self.assertEqual((starts(p), sizes(p)), ([0, 4], [4, 7]))

    def test_next_one_returns_without_giving_back(self):
        p = find([*self.FRAME, jal(0x80200000), NOP, addiu(V0, 0, 1), RETURN, NOP])
        self.assertEqual((starts(p), sizes(p)), ([0, 4], [4, 3]))

    def test_a_call_that_comes_back(self):
        p = find([*self.FRAME, jal(0x80200000), NOP, addiu(V0, 0, 1), *self.LEAVE])
        self.assertEqual((starts(p), sizes(p)), ([0], [8]))

    def test_callee_has_no_way_out(self):
        # word 0: an endless loop. The second calls it without keeping its own return address
        p = find([sw(A0, 0, A1), beq(0, 0, -2), NOP, addiu(A0, 0, 1), jal(at(0)), NOP, addiu(V0, 0, 1), RETURN, NOP])
        self.assertEqual(starts(p), [0, 3, 6])
        # the same with an ending nobody uses: stays one function
        p = find([sw(A0, 0, A1), beq(0, 0, -2), NOP, *self.FRAME, jal(at(0)), NOP, *self.LEAVE])
        self.assertEqual(starts(p), [0, 3])

    def test_same_callee_elsewhere(self):
        dies = 0x80200000
        p = find([*self.FRAME, jal(dies), NOP,                                 # shown by the next one's frame
                  *self.FRAME, jal(dies), NOP,                                 # by what follows
                  addiu(V0, 0, 1), RETURN, NOP])
        self.assertEqual(starts(p), [0, 4, 8])

    def test_address_after_a_call(self):
        p = find([jal(0x80200000), NOP, addiu(V0, 0, 1), RETURN, NOP, at(2)])
        self.assertEqual(starts(p), [0, 2])


def switch(index=A0, count=4, table=0x80001100, polarity='beq', shift_in_slot=False, scale=2, load=lw):
    """cases at words 12, 14, 16, 18; default at 20"""
    if polarity == 'beq':
        w = [sltiu(AT, index, count), beq(AT, 0, 18), sll(T0, index, scale) if shift_in_slot else NOP]
    else:                      # the other way round, over a jump to the default
        w = [sltiu(AT, index, count), bne(AT, 0, 3), NOP, j(at(20)), NOP]
    w += [] if shift_in_slot else [sll(T0, index, scale)]
    w += [lui(AT, high(table)), addu(AT, AT, T0), load(T0, table, AT), jr(T0), NOP]
    w += [NOP] * (12 - len(w))
    for n in range(4):
        w += [RETURN, addiu(V0, 0, n)]
    return w + [RETURN, NOP]


CASES = [at(12), at(14), at(16), at(18)]


def with_table(words, table, where=0x40):
    return words + [NOP] * (where - len(words)) + table


class Gcc(unittest.TestCase):
    """What GCC writes and clang doesn't."""
    FRAME, LEAVE = NoReturn.FRAME, NoReturn.LEAVE

    def test_call_in_the_last_line_after_a_call_that_never_returns(self):
        p = find([addiu(V0, 0, 1), RETURN, NOP, *self.FRAME, jal(0x80200000), NOP, addiu(A0, A0, 1), j(at(0)), NOP])
        self.assertEqual((starts(p), sizes(p)), ([0, 3, 7], [3, 4, 3]))

    def test_the_same_when_it_calls_the_function_before_it(self):
        p = find([*self.FRAME, beq(A0, 0, 4), NOP, *self.LEAVE, NOP, jal(0x80200000), NOP, addiu(A0, A0, 1), j(at(0)), NOP])
        self.assertEqual((starts(p), sizes(p)), ([0, 10], [10, 3]))

    def test_frame_taken_late_after_a_call_that_never_returns(self):
        # the second function takes its frame after a way out, and calls something itself
        p = find([*self.FRAME, jal(0x80200000), NOP,
                  *[addiu(V0, V0, 1)] * 9, beq(A0, 0, 7), NOP, addiu(SP, SP, -40), sw(RA, 36, SP), jal(0x80200010), NOP,
                  lw(RA, 36, SP), addiu(SP, SP, 40), RETURN, NOP])
        self.assertEqual((starts(p), sizes(p)), ([0, 4], [4, 19]))

    def test_an_ending_nothing_reaches(self):
        # words 6 and 7 only go back into the function before them, and nothing leads there
        p = find([beq(A0, 0, 2), NOP, addiu(V0, V0, 1), addiu(V0, V0, 2), RETURN, NOP, beq(0, 0, -4), addiu(V0, 0, 2),
                  RETURN, NOP])
        self.assertEqual((starts(p), sizes(p)), ([0, 8], [8, 2]))

    def test_an_ending_nothing_reaches_in_a_hole(self):
        # word 0 goes to 8 or 2; 2 jumps to 14, and from there back to 12: only 10 and 11 are never reached
        w = [beq(A0, 0, 7), NOP, addiu(V0, V0, 1), beq(0, 0, 10), NOP, addiu(V0, V0, 1), addiu(V0, V0, 1), NOP,
             RETURN, NOP, beq(0, 0, -9), addiu(V0, 0, 2), addiu(V0, V0, 3), addiu(V0, V0, 3), bne(V0, 0, -3), NOP,
             beq(0, 0, -9), NOP, RETURN, NOP]
        w[5:8] = []
        w[0], w[3] = beq(A0, 0, 4), beq(0, 0, 7)
        w[7], w[11], w[13] = beq(0, 0, -6), bne(V0, 0, -3), beq(0, 0, -9)
        p = find(w)
        self.assertEqual((starts(p), sizes(p)), ([0, 15], [15, 2]))

    def test_which_of_two_calls_never_returned(self):
        # both could be the end; at the return as much stack is held as after the first
        p = find([*self.FRAME, jal(0x80200000), NOP,
                  *[addiu(V0, V0, 1)] * 9, beq(A0, 0, 3), NOP, j(0x80200100), NOP, addiu(SP, SP, -40), sw(RA, 36, SP),
                  jal(0x80200010), NOP, lw(RA, 36, SP), RETURN, addiu(SP, SP, 40)])
        self.assertEqual((starts(p), sizes(p)), ([0, 4], [4, 20]))

    def test_zeros_after_a_last_call_run_into_a_known_function(self):
        p = find([jal(at(14)), NOP, RETURN, NOP, *self.FRAME, beq(A0, 0, 3), NOP, *self.LEAVE, jal(0x80200000), NOP, NOP,
                  RETURN, NOP])
        self.assertEqual((starts(p), sizes(p)), ([0, 4, 14], [4, 9, 2]))

    def test_call_of_the_next_function_in_the_last_line(self):
        p = find([*self.FRAME, jal(0x80200000), NOP, lw(RA, 16, SP), j(at(7)), addiu(SP, SP, 24), *self.FRAME, *self.LEAVE])
        self.assertEqual((starts(p), sizes(p)), ([0, 7], [7, 5]))


class Damaged(unittest.TestCase):
    def test_jump_to_no_instruction(self):
        bad = 0x04170001           # (FFFFFFFF would be an SD)
        for words in ([j(at(2)), NOP, bad, NOP], [beq(A0, 0, 3), NOP, j(at(4)), NOP, bad, RETURN, NOP],
                      [j(at(2)), NOP, bad]):
            p = find(words + [NOP] * 5 + [addiu(SP, SP, -8), RETURN, addiu(SP, SP, 8)])
            self.assertTrue(p.complete)
            self.assertIn(len(words) + 5, starts(p))        # the search goes on

    def test_limits(self):
        # frames and branches everywhere: every word could begin a function, and each reaches the others
        n = 3000
        words = [[addiu(SP, SP, -8), jal(at(k * 7 % n & ~3)), NOP, beq(A0, 0, (k * 31 % n) - k - 1)][k % 4] for k in range(n)]
        p = find(words)
        self.assertFalse(p.complete)
        self.assertLess(p.steps, p.most + 20000)
        kept = N64Program.STEPS_A_FUNCTION
        try:
            N64Program.STEPS_A_FUNCTION = 60            # one function too long: left out, the others stay
            p = find([RETURN, NOP, *[beq(A0, 0, 1), NOP] * 20, RETURN, NOP, RETURN, NOP], entries=[BASE, at(44)])
        finally:
            N64Program.STEPS_A_FUNCTION = kept
        self.assertEqual((starts(p)[0], starts(p)[-1], p.complete), (0, 44, False))
        self.assertIn(at(2), p.too_long)


class Tables(unittest.TestCase):
    def check(self, words, targets=CASES, proven=True, functions=1, end=22):
        p = find(words)
        self.assertEqual([(list(t.targets), t.proven) for t in p.tables.values()], [(targets, proven)])
        self.assertEqual(len(p.functions), functions)
        self.assertEqual(sizes(p)[0], end)
        self.assertEqual(p.unknown_jumps, [])
        return p

    def test_length_from_the_comparison(self):
        more = with_table(switch(), CASES + [at(12), at(14)])
        self.check(more)
        self.check(with_table(switch(polarity='bne'), CASES + [at(12)]))
        self.check(with_table(switch(shift_in_slot=True), CASES + [at(12)]))

    def test_64_bit_entries(self):
        table = [x for c in CASES for x in (0xFFFFFFFF, c)]
        self.check(with_table(switch(scale=3, load=ld), table + [0xFFFFFFFF, at(12)]))

    def test_wrong_table_is_unknown(self):
        p = find(with_table(switch(), CASES[:3] + [0x12345678]))
        self.assertEqual((len(p.tables), p.unknown_jumps), (0, [at(7)]))

    def test_mask_says_at_most(self):
        w = [andi(V0, A0, 7), sll(V0, V0, 2), lui(AT, high(0x80001100)), addu(AT, AT, V0), lw(V0, 0x1100, AT), jr(V0), NOP]
        w += [NOP] * (12 - len(w)) + switch()[12:]
        self.check(with_table(w, CASES + [0xFFFFFFFF]), proven=False, functions=2, end=20)
        self.check(with_table(w, CASES + CASES + [at(20)]), CASES + CASES, proven=False, functions=2, end=20)

    def test_comparison_with_a_register(self):
        w = switch()
        w[0:1] = [addiu(T1, 0, 4), sltu(AT, A0, T1)]
        w[2] = beq(AT, 0, 17)
        w[11:12] = []
        self.check(with_table(w, CASES + [at(12)]))

    def test_constant_compared_with_the_index(self):
        w = switch()                                     # default when 3 < index
        w[0:2] = [addiu(T1, 0, 3), sltu(AT, T1, A0), bne(AT, 0, 17)]
        w[12:13] = []
        self.check(with_table(w, CASES + [at(12)]))

    def test_slot_of_a_likely_branch_belongs_to_one_side(self):
        w = switch()                                     # index = 0 only on the way to the default
        w[1:3] = [beql(AT, 0, 18), addiu(A0, 0, 0)]
        self.check(with_table(w, CASES + [at(12)]))

    def test_table_address_made_before_a_loop_and_kept_in_the_frame(self):
        # frame; s0 = table; saved; loop: index from memory; jump over the cases to the comparison
        t = 0x80001100
        w = [addiu(SP, SP, -24), lui(T1, high(t)), addiu(T1, T1, t), sw(T1, 8, SP), j(at(13)), addiu(V0, 0, 0),
             NOP,                                                             # 6: never reached
             j(at(13)), addiu(V0, V0, 1), j(at(13)), addiu(V0, V0, 2), j(at(13)), addiu(V0, V0, 3),
             lw(T0, 0, A0), sltiu(AT, T0, 3), beq(AT, 0, 7), sll(T0, T0, 2),
             lw(T1, 8, SP), addu(AT, T1, T0), lw(T0, 0, AT), jr(T0), addiu(A0, A0, 4), NOP,
             RETURN, addiu(SP, SP, 24)]
        w[6:7] = []                    # (without the unreached word the hole closes completely)
        w = [x if x >> 26 != 2 else j(at(12)) for x in w]
        targets = [at(6), at(8), at(10)]
        self.check(with_table(w, targets + [at(6)]), targets, end=24)

    def test_table_with_the_answer_of_a_comparison_as_index(self):
        # 0 or 1, but the table has two more entries, and those cases belong to the function as well
        w = [sltiu(T1, A0, 1), sll(T0, T1, 2), lui(AT, high(0x80001100)), addu(AT, AT, T0), lw(T0, 0x1100, AT), jr(T0), NOP]
        w += [NOP] * (12 - len(w)) + switch()[12:20]
        p = find(with_table(w, CASES))
        self.assertEqual((starts(p), sizes(p), p.unknown_jumps), ([0], [20], []))
        self.assertEqual([(list(t.targets), t.proven) for t in p.tables.values()], [(CASES, False)])

    def test_index_loaded_from_a_fixed_address(self):
        w = [lui(A0, 0x8020), lw(A0, 0x40, A0)] + switch()
        w[3] = beq(AT, 0, 18)
        targets = [at(14), at(16), at(18), at(20)]
        p = find(with_table(w, targets + [at(14)]))
        self.assertEqual([(list(t.targets), t.proven) for t in p.tables.values()], [(targets, True)])

    def meeting(self, second_limit=4, other_way=None):
        """Two ways to one switch; each works out the index and its comparison for itself. Cases at 14 ... 20."""
        w = [beq(A1, 0, 5), NOP, andi(T1, A0, 15), sltiu(AT, T1, 4), beq(0, 0, 3), NOP,
             other_way or andi(T1, A0, 31), sltiu(AT, T1, second_limit),
             beq(AT, 0, 13), sll(T0, T1, 2), lui(AT, high(0x80001100)), addu(AT, AT, T0), lw(T0, 0x1100, AT), jr(T0), NOP]
        for n in range(4):
            w += [RETURN, addiu(V0, 0, n)]
        w[8] = beq(AT, 0, 14)           # to the last one, word 23
        return w + [RETURN, NOP]

    def test_two_ways_with_their_own_comparison(self):
        cases = [at(15), at(17), at(19), at(21)]
        p = find(with_table(self.meeting(), cases + [at(15), at(17)]))
        self.assertEqual([(list(t.targets), t.proven) for t in p.tables.values()], [(cases, True)])
        # not the same comparison: nothing is proven
        p = find(with_table(self.meeting(5), cases + [0xFFFFFFFF]))
        self.assertEqual([(list(t.targets), t.proven) for t in p.tables.values()], [(cases, False)])

    def test_two_ways_that_have_checked_already(self):
        # the comparisons lie before the ways meet, so only the limits themselves can be carried on
        def program(second):
            def way(mask, limit, to_default, on):
                return [andi(T1, A0, mask), sltiu(AT, T1, limit), beq(AT, 0, to_default), NOP, beq(0, 0, on), NOP]
            w = [beq(A1, 0, 7), NOP, *way(15, 4, 22, 6), *way(31, second, 16, 0),
                 sll(T0, T1, 2), lui(AT, high(0x80001100)), addu(AT, AT, T0), lw(T0, 0x1100, AT), jr(T0), NOP]
            for n in range(4):
                w += [RETURN, addiu(V0, 0, n)]
            return w + [RETURN, NOP], [at(20 + 2 * n) for n in range(4)]
        w, cases = program(4)
        p = find(with_table(w, cases + cases[:2]))
        self.assertEqual([(list(t.targets), t.proven) for t in p.tables.values()], [(cases, True)])
        w, cases = program(6)                       # the larger one holds
        p = find(with_table(w, cases + cases))
        self.assertEqual([(list(t.targets), t.proven) for t in p.tables.values()], [(cases + cases[:2], True)])

    def test_a_limit_ends_with_the_value_it_was_about(self):
        from mips.n64_finder import State
        one, two = State.first(0), State.first(0)
        one.regs[8], two.regs[8] = ('times', 'x', 0), ('times', 'y', 0)
        one.limits, two.limits = {'x': (4, True)}, {'y': (4, True)}
        one.meet(two, 64)
        self.assertEqual(list(one.limits.values()), [(4, True)])
        again = one.copy()
        again.regs[8] = ('const', 77)
        one.meet(again, 64)
        self.assertEqual(one.limits, {})

    def test_nothing_known(self):
        p = find([lw(T0, 0, A0), jr(T0), NOP, NOP])
        self.assertEqual((p.tables, p.unknown_jumps), ({}, [at(1)]))

    def test_words_of_a_table_are_no_pointers(self):
        p = find(with_table(switch(), CASES))
        self.assertEqual(starts(p), [0])


class NotCode(unittest.TestCase):
    def test_words_that_ask_for_an_emulator_are_code(self):
        # codes 100000 to 101100 of coprocessor 0 stand in compiled functions; the others look like data (42C80000 is 100.0)
        for word, code in ((0x42800060, True), (0x42000020, True), (0x43FFFFEC, True), (0x42C80000, False), (0x4200002D, False), (0x4200001F, False),
                           (0x42000010, False), (0x42F60000, False)):
            words = [addiu(V0, 0, 1), word, addiu(V0, V0, 2), RETURN, NOP]
            p = find(words)
            self.assertEqual(n64_finder.looks_written(isa.decode(word, vr4300.VR4300)), code, hex(word))
            if code:
                self.assertEqual([p.span(f) for f in p.functions], [(BASE, BASE + 20)], hex(word))

    def test_words_no_compiler_writes(self):
        for word in (0xFFFFFFFF, addiu(0, A0, 5), lw(0, 4, A0), lw(V0, 3, A0), RETURN | 1 << 16, 0x70000000):
            p = find([RETURN, NOP, word, RETURN, NOP, NOP, NOP, NOP])
            self.assertEqual(starts(p), [0], hex(word))

    def test_calls_must_make_sense(self):
        good = [RETURN, NOP, addiu(SP, SP, -8), sw(RA, 4, SP), 0, NOP, lw(RA, 4, SP), RETURN, addiu(SP, SP, 8)]
        for target, right in ((0x80200000, True), (0x80900000, False), (at(1), False), (at(60), True)):
            good[4] = jal(target)
            found = starts(find(good + [NOP] * 51 + [RETURN, NOP]))
            self.assertEqual(2 in found, right, hex(target))

    def test_known_addresses_outside(self):
        words = [RETURN, NOP, addiu(SP, SP, -8), jal(0x80200000), NOP, RETURN, addiu(SP, SP, 8)]
        self.assertEqual(starts(find(words, elsewhere=lambda t: None)), [0, 2])
        self.assertEqual(starts(find(words, elsewhere=lambda t: False)), [0])

    def test_after_data_only_addresses_and_frames_count(self):
        junk = [0xFFFFFFFF] * 6
        leaf, frame = [addiu(V0, 0, 1), RETURN, NOP], [addiu(SP, SP, -8), RETURN, addiu(SP, SP, 8)]
        self.assertEqual(starts(find([RETURN, NOP, *junk, *leaf])), [0])
        self.assertEqual(starts(find([RETURN, NOP, *junk, *frame])), [0, 8])
        self.assertEqual(starts(find([RETURN, NOP, *junk, *leaf, at(8)])), [0, 8])
        self.assertEqual(starts(find([lui(V0, 0x8000), addiu(V0, V0, at(12)), RETURN, NOP, NOP, NOP, *junk, *leaf])),
                         [0, 12])

    def test_nothing_at_all(self):
        self.assertEqual(find([]).functions, [])
        self.assertEqual(find([0] * 8).functions, [])
        self.assertEqual(find([0xFFFFFFFF] * 8).functions, [])


class Shared(unittest.TestCase):
    def test_flow_py_gives_what_it_gave(self):
        words = [addiu(SP, SP, -24), sw(RA, 16, SP), 0x0C004008, NOP, lw(RA, 16, SP), NOP, RETURN, addiu(SP, SP, 24),
                 RETURN, addiu(V0, 0, 1)]
        p = flow.Program(isa.R3000A, [flow.Piece(0x80010000, data(words, 'little'))], [0x80010000]).find()
        self.assertEqual([f.start for f in p.functions], [0x80010000, 0x80010020])
        self.assertIn('MIPS_GO(s, 0x80010020u', emit.write(p)['main_code_0.c'])
        self.assertEqual(set(isa.VARIANTS), {'R3000A', 'R3000A_IOP'})

    def test_same_input_same_output(self):
        def everything():
            p = find(with_table(switch(), CASES))
            return [(f.start, sorted(f.blocks)) for f in p.functions], [(k, t.targets) for k, t in p.tables.items()]
        self.assertEqual(everything(), everything())


class Package(unittest.TestCase):
    @needs(DATA)
    def test_small(self):
        with open(os.path.join(DATA, 'small.json'), encoding='utf-8') as f:
            cases = json.load(f)
        for c in cases:
            with self.subTest(c['name']):
                p = find([int(w, 16) for w in c['words']], int(c['start'], 16))
                got = {f.start for f in p.functions}
                want = {int(a, 16) for a in c['functions']}
                if 'may also be given as a part' in c['note']:
                    want -= {0x80001018} - got
                self.assertEqual(got, want)
                for a in c.get('inside_the_first_function', ()):
                    self.assertIn(int(a, 16), p.functions[0].blocks)
                for jump, targets in c.get('jump_targets', ()):
                    t = p.tables.get(int(jump, 16))
                    self.assertEqual(list(t.targets) if t else [], [int(x, 16) for x in targets])
                    self.assertEqual(int(jump, 16) in p.unknown_jumps, not targets)

    @needs(BENCH)
    def test_bench(self):
        little = isa.Variant('little', vr4300.FEATURES, vr4300.VR4300.rows, little=True, bits=64)
        files = sorted(glob.glob(os.path.join(BENCH, 'o_*.bin')))
        self.assertEqual(len(files), 4)
        for name in files:
            with self.subTest(os.path.basename(name)):
                with open(name, 'rb') as f:
                    p = N64Program(little, [flow.Piece(0x80010000, f.read())], [0x80010000]).find()
                with open(name[:-4] + '.functions.txt', encoding='utf-8') as f:
                    want = {int(a, 16): int(n) for a, n, _ in (line.split(None, 2) for line in f if line.strip())}
                self.assertEqual({a: b - a for a, b in map(p.span, p.functions)}, want)
                self.assertEqual(p.unknown_jumps, [])


if __name__ == '__main__':
    if '--help' in sys.argv or '-h' in sys.argv:
        print(__doc__)
    unittest.main()
