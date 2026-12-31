# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/region_map.py on made-up release pairs (no game data): the data-section shifts
learned from lis + low-half pairs in functions with the same code (the tenfold "unmoved" rule,
the 1-in-50 tolerance, unsigned ori/oris, register tracking, same-size sections, small data
inside the bss range), the low-memory rule of map() and branch masking, the lined-up runs and pairing of rewritten
functions, and the summary printout.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import contextlib
import io
import os
import struct
import sys
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault('RECOMP_GAME', 'brawl')   # regions (imported by region_map) needs a game
from dol import Dol                              # noqa: E402
import region_map                                # noqa: E402
from region_map import RegionMap, norm           # noqa: E402

TEXT = 0x80004000
BLR = 0x4E800020


# ------------------------------------------------------------------ instruction words

def d_form(op, rd, ra, imm):
    return (op << 26) | (rd << 21) | (ra << 16) | (imm & 0xFFFF)


def lis(rd, hi):
    return d_form(15, rd, 0, hi)


def addis(rd, ra, imm):
    return d_form(15, rd, ra, imm)


def addi(rd, ra, imm):
    return d_form(14, rd, ra, imm)


def ori(ra_dst, rs, imm):
    # (ori's fields are rS, rA; for the shift walk only bits 21-25 and 16-20 matter, as for addi)
    return d_form(24, ra_dst, rs, imm)


def oris(ra_dst, rs, imm):
    return d_form(25, ra_dst, rs, imm)


def lwz(rd, ra, imm):
    return d_form(32, rd, ra, imm)


def lwzu(rd, ra, imm):
    return d_form(33, rd, ra, imm)


def stw(rs, ra, imm):
    return d_form(36, rs, ra, imm)


def stwu(rs, ra, imm):
    return d_form(37, rs, ra, imm)


def ha(addr):
    """The high half lis takes for an address built with a signed low half."""
    return ((addr + 0x8000) >> 16) & 0xFFFF


def load_pair(addr_a, addr_b, rd=3):
    """One function each: lis rd, ha; addi rd, rd, lo; blr (addresses addr_a and addr_b)."""
    return ([lis(rd, ha(addr_a)), addi(rd, rd, addr_a), BLR],
            [lis(rd, ha(addr_b)), addi(rd, rd, addr_b), BLR])


# ------------------------------------------------------------------ made-up DOLs

def make_dol(text_addr, words, data=(), bss=(0, 0)):
    """A DOL with one text section (slot 0) holding words at text_addr, data sections
    [(slot, address, size)] filled with zeros, and the bss (address, size)."""
    offs, addrs, sizes = [0] * 18, [0] * 18, [0] * 18
    body = b''.join(struct.pack('>I', w) for w in words)
    offs[0], addrs[0], sizes[0] = 0x100, text_addr, len(body)
    for slot, addr, size in data:
        offs[slot] = 0x100 + len(body)
        addrs[slot] = addr
        sizes[slot] = size
        body += b'\0' * size
    head = struct.pack('>18I18I18I3I', *offs, *addrs, *sizes, bss[0], bss[1], text_addr)
    return Dol(head + b'\0' * (0x100 - len(head)) + body)


def build(pairs, a_data=(), b_data=(), a_bss=(0x80300000, 0x1000), b_bss=(0x80300000, 0x1100), text=TEXT):
    """A RegionMap over function pairs [(a words, b words)] laid out one after the other in
    both releases (each pair the same length). By default the two bss differ in size, so the
    same-size fallback gives the bss no shift."""
    a_words, b_words, a_funcs, b_funcs = [], [], [], []
    for wa, wb in pairs:
        assert len(wa) == len(wb)
        a_funcs.append((text + 4 * len(a_words), text + 4 * (len(a_words) + len(wa))))
        b_funcs.append((text + 4 * len(b_words), text + 4 * (len(b_words) + len(wb))))
        a_words += wa
        b_words += wb
    a = make_dol(text, a_words, a_data, a_bss)
    b = make_dol(text, b_words, b_data, b_bss)
    return RegionMap(a, a_funcs, b, b_funcs)


def build_quiet(*args, **kw):
    """build(), with what it prints to stderr returned too."""
    err = io.StringIO()
    with contextlib.redirect_stderr(err):
        m = build(*args, **kw)
    return m, err.getvalue()


# section 7 at 0x80100000 (0x10000 bytes), section 8 right after it; release b's copies are the
# same size but at other places unless a test says otherwise
S7, S8 = 0x80100000, 0x80110000
A_DATA = [(7, S7, 0x10000), (8, S8, 0x10000)]
MOVE7 = 0x40      # how far section 7 moves in b when it moves
MOVE8 = 0x1C0     # how far section 8 moves in b
B_DATA = [(7, S7 + MOVE7, 0x10000), (8, S8 + MOVE8, 0x10000)]
# b's sections sized differently, so the same-size fallback can't fill in a shift
B_DATA_OTHER_SIZE = [(7, S7 + MOVE7, 0x10100), (8, S8 + MOVE8, 0x10100)]


def loads(addr, diff, count):
    """count function pairs that load addr in a and addr + diff in b."""
    return [load_pair(addr + 8 * k, (addr + 8 * k + diff) & 0xFFFFFFFF) for k in range(count)]


class TenfoldRuleTest(unittest.TestCase):
    """B7: a non-zero best shift becomes 0 only when the zero count is MORE than ten times its count."""

    def test_exactly_ten_times_keeps_the_move(self):
        m, err = build_quiet(loads(S7, 0, 100) + loads(S7 + 0x2000, MOVE7, 10), A_DATA, B_DATA_OTHER_SIZE)
        self.assertEqual(m.shifts[7], MOVE7)
        self.assertEqual(err, '')   # (0 never counts among the disagreeing differences)

    def test_just_under_ten_times_keeps_the_move(self):
        m, err = build_quiet(loads(S7, 0, 99) + loads(S7 + 0x2000, MOVE7, 10), A_DATA, B_DATA_OTHER_SIZE)
        self.assertEqual(m.shifts[7], MOVE7)
        self.assertEqual(err, '')

    def test_just_over_ten_times_is_unmoved(self):
        # 101 zeros against 10 moves: best becomes 0, and the 10 moved loads then disagree with
        # it (10 * 50 > 111): no consistent shift
        with self.assertRaises(RuntimeError) as cm:
            build_quiet(loads(S7, 0, 101) + loads(S7 + 0x2000, MOVE7, 10), A_DATA, B_DATA_OTHER_SIZE)
        self.assertIn('7', str(cm.exception))
        self.assertIn('10', str(cm.exception))

    def test_zero_is_no_candidate_below_ten_times(self):
        # unmoved loads outnumber moved ones (5x, then 1x): the move still wins, no warning
        for zeros in (50, 10):
            m, err = build_quiet(loads(S7, 0, zeros) + loads(S7 + 0x2000, MOVE7, 10), A_DATA, B_DATA_OTHER_SIZE)
            self.assertEqual(m.shifts[7], MOVE7, zeros)
            self.assertEqual(err, '')

    def test_only_zero(self):
        m, err = build_quiet(loads(S7, 0, 5), A_DATA, B_DATA_OTHER_SIZE)
        self.assertEqual(m.shifts[7], 0)
        self.assertEqual(err, '')

    def test_modded_release_moved_next_to_unmoved(self):
        # a modded disc: section 7 stayed, but 2 changed functions (in 102 loads, under 1 in 50)
        # load moved addresses; the section next to it really moved
        pairs = loads(S7, 0, 100) + loads(S7 + 0x3000, MOVE7, 2) + loads(S8, MOVE8, 6)
        m, err = build_quiet(pairs, A_DATA, B_DATA_OTHER_SIZE)
        self.assertEqual(m.shifts[7], 0)
        self.assertEqual(m.shifts[8], MOVE8)
        self.assertIn('warning', err)
        self.assertEqual(m.map_data(S7 + 0x10), S7 + 0x10)
        self.assertEqual(m.map_data(S8 + 0x10), S8 + 0x10 + MOVE8)


class ToleranceTest(unittest.TestCase):
    """B7: differences other than best and 0 are an error when bad * 50 > total, a warning otherwise."""

    def test_one_in_fifty_warns(self):
        m, err = build_quiet(loads(S7, MOVE7, 49) + loads(S7 + 0x4000, 0x80, 1), A_DATA, B_DATA_OTHER_SIZE)
        self.assertEqual(m.shifts[7], MOVE7)
        self.assertIn('warning', err)
        self.assertIn(f'{S7 + 0x4000:08X} {0x80:08X}', err)   # the example: a address, difference

    def test_two_in_fifty_is_an_error(self):
        with self.assertRaises(RuntimeError) as cm:
            build_quiet(loads(S7, MOVE7, 48) + loads(S7 + 0x4000, 0x80, 2), A_DATA, B_DATA_OTHER_SIZE)
        self.assertIn(f'{S7 + 0x4000:08X} {0x80:08X}', str(cm.exception))

    def test_five_percent_is_an_error(self):
        with self.assertRaises(RuntimeError):
            build_quiet(loads(S7, MOVE7, 95) + loads(S7 + 0x4000, 0x80, 5), A_DATA, B_DATA_OTHER_SIZE)

    def test_at_most_five_examples(self):
        with self.assertRaises(RuntimeError) as cm:
            build_quiet(loads(S7, MOVE7, 10) + loads(S7 + 0x4000, 0x80, 8), A_DATA, B_DATA_OTHER_SIZE)
        msg = str(cm.exception)
        shown = [k for k in range(8) if f'{S7 + 0x4000 + 8 * k:08X} {0x80:08X}' in msg]
        self.assertEqual(shown, [0, 1, 2, 3, 4])   # the first five, in the order seen
        self.assertIn(f'{MOVE7:08X}', msg)        # best is named

    def test_tie_keeps_the_first_seen(self):
        with self.assertRaises(RuntimeError) as cm:
            build_quiet(loads(S7, 0x80, 3) + loads(S7 + 0x4000, MOVE7, 3), A_DATA, B_DATA_OTHER_SIZE)
        self.assertIn(f'shift {0x80:08X}', str(cm.exception))


class LowHalfTest(unittest.TestCase):
    """B7.2: ori/oris take the low 16 bits unsigned, the others sign-extend them."""

    def pair(self, op, lo_a, lo_b):
        return ([lis(3, 0x8010), op(3, 3, lo_a), BLR], [lis(3, 0x8010), op(3, 3, lo_b), BLR])

    def test_ori_high_low_half_is_unsigned(self):
        # 0x80100000 + 0x8000 lies in section 7; signed it would be 0x800F8000, in no section
        m = build([self.pair(ori, 0x8000, 0x8000 + MOVE7)], A_DATA, B_DATA_OTHER_SIZE)
        self.assertEqual(m.shifts[7], MOVE7)

    def test_oris_high_low_half_is_unsigned(self):
        m = build([self.pair(oris, 0xFFF0, 0xFFF0 + 0x8)], A_DATA, B_DATA_OTHER_SIZE)
        self.assertEqual(m.shifts[7], 0x8)

    def test_addi_high_low_half_is_signed(self):
        # lis 0x8011 + (signed) 0x8000 = 0x80108000, in section 7; unsigned it would be in 8
        pairs = [([lis(3, 0x8011), addi(3, 3, 0x8000), BLR], [lis(3, 0x8011), addi(3, 3, 0x8000 + MOVE7), BLR])]
        m = build(pairs, A_DATA, B_DATA_OTHER_SIZE)
        self.assertEqual(m.shifts, {7: MOVE7})

    def test_negative_difference_wraps(self):
        m = build(loads(S7 + 0x100, -0x20, 3), A_DATA, B_DATA_OTHER_SIZE)
        self.assertEqual(m.shifts[7], 0xFFFFFFE0)
        self.assertEqual(m.map_data(S7 + 0x100), S7 + 0xE0)


class RegisterTrackingTest(unittest.TestCase):
    """B7.1, .3, .4: which instructions set, keep and clear a register's high half."""

    def test_addis_with_ra_is_no_lis(self):
        # addis r4, r5, 0x8011 is not a lis: r4 holds no high half, the addi after it counts nothing
        f = [addis(4, 5, 0x8011), addi(6, 4, 0x10), BLR]
        m = build([(f, list(f))], A_DATA, B_DATA_OTHER_SIZE)
        self.assertEqual(m.shifts, {})

    def test_addis_with_ra_keeps_earlier_high_half(self):
        # B7.4: addis r3, r5, 1 (rA != 0, r5 untracked) does not clear r3, so the addi after it
        # still counts with the high half from the earlier lis r3
        wa = [lis(3, 0x8010), addis(3, 5, 1), addi(4, 3, 0x20), BLR]
        wb = [lis(3, 0x8010), addis(3, 5, 1), addi(4, 3, 0x20 + MOVE7), BLR]
        m = build([(wa, wb)], A_DATA, B_DATA_OTHER_SIZE)
        self.assertEqual(m.shifts, {7: MOVE7})

    def test_store_keeps_its_source_high_half(self):
        # stw r3, 0x10(r4): r3 is read, so it still holds its high half for the addi after it
        wa = [lis(3, 0x8010), lis(4, 0x8011), stw(3, 4, 0x10), addi(5, 3, 0x20), BLR]
        wb = [lis(3, 0x8010), lis(4, 0x8011), stw(3, 4, 0x10 + MOVE8), addi(5, 3, 0x20 + MOVE7), BLR]
        m = build([(wa, wb)], A_DATA, B_DATA_OTHER_SIZE)
        self.assertEqual(m.shifts, {7: MOVE7, 8: MOVE8})

    def test_load_clears_its_target_high_half(self):
        # lwz r3, 0x10(r4) replaces r3: the addi after it builds no address
        wa = [lis(3, 0x8010), lis(4, 0x8011), lwz(3, 4, 0x10), addi(5, 3, 0x20), BLR]
        wb = [lis(3, 0x8010), lis(4, 0x8011), lwz(3, 4, 0x10 + MOVE8), addi(5, 3, 0x20 + MOVE7), BLR]
        m = build([(wa, wb)], A_DATA, B_DATA_OTHER_SIZE)
        self.assertEqual(m.shifts, {8: MOVE8})

    def test_lwzu_clears_its_base(self):
        # lwzu r5, 0x10(r4) counts, then writes the address back to r4: the addi after it
        # (which would point into section 7) counts nothing
        wa = [lis(4, 0x8011), lwzu(5, 4, 0x10), addi(6, 4, -0x100), BLR]
        wb = [lis(4, 0x8011), lwzu(5, 4, 0x10 + MOVE8), addi(6, 4, -0x100 + MOVE7), BLR]
        m = build([(wa, wb)], A_DATA, B_DATA_OTHER_SIZE)
        self.assertEqual(m.shifts, {8: MOVE8})

    def test_stwu_clears_its_base(self):
        wa = [lis(4, 0x8011), stwu(5, 4, 0x10), addi(6, 4, -0x100), BLR]
        wb = [lis(4, 0x8011), stwu(5, 4, 0x10 + MOVE8), addi(6, 4, -0x100 + MOVE7), BLR]
        m = build([(wa, wb)], A_DATA, B_DATA_OTHER_SIZE)
        self.assertEqual(m.shifts, {8: MOVE8})

    def test_plain_load_keeps_its_base(self):
        # (without update the base keeps its high half: both count)
        wa = [lis(4, 0x8011), lwz(5, 4, 0x10), addi(6, 4, -0x100), BLR]
        wb = [lis(4, 0x8011), lwz(5, 4, 0x10 + MOVE8), addi(6, 4, -0x100 + MOVE7), BLR]
        m = build([(wa, wb)], A_DATA, B_DATA_OTHER_SIZE)
        self.assertEqual(m.shifts, {7: MOVE7, 8: MOVE8})

    def test_fixed_bases_are_ignored(self):
        # a high half "held" in r13 (small-data base) is never used to build an address
        wa = [lis(13, 0x8010), addi(3, 13, 0x20), BLR]
        wb = [lis(13, 0x8010), addi(3, 13, 0x20), BLR]
        m = build([(wa, wb)], A_DATA, B_DATA_OTHER_SIZE)
        self.assertEqual(m.shifts, {})

    def test_high_half_does_not_cross_functions(self):
        f1a, f1b = [lis(3, 0x8010), BLR], [lis(3, 0x8010), BLR]
        f2a, f2b = [addi(4, 3, 0x20), BLR], [addi(4, 3, 0x20 + MOVE7), BLR]
        m = build([(f1a, f1b), (f2a, f2b)], A_DATA, B_DATA_OTHER_SIZE)
        self.assertEqual(m.shifts, {})


class SectionTest(unittest.TestCase):
    def test_same_size_fallback(self):
        # no code loads from section 9: same size at the same position, so it moves by the
        # difference of the starts; section 10 changed size and gets nothing
        a_data = A_DATA + [(9, 0x80200000, 0x100), (10, 0x80210000, 0x100)]
        b_data = B_DATA_OTHER_SIZE + [(9, 0x80200020, 0x100), (10, 0x80210000, 0x104)]
        m = build(loads(S7, MOVE7, 3), a_data, b_data, a_bss=(0x80300000, 0x1000), b_bss=(0x802FFF00, 0x1000))
        self.assertEqual(m.shifts[9], 0x20)
        self.assertNotIn(10, m.shifts)
        self.assertEqual(m.shifts['bss'], 0xFFFFFF00)   # (moved down: a large unsigned number)
        self.assertEqual(m.shifts[7], MOVE7)             # (learned, not the fallback's guess)
        self.assertNotIn(8, m.shifts)                    # (other size, no loads)
        self.assertIsNone(m.map_data(S8 + 4))

    def test_small_data_inside_the_bss_has_its_own_shift(self):
        # small data (slot 9) at 0x80308000, inside the bss range 0x80300000-0x80310000: its
        # addresses belong to slot 9 (searched before the bss), the rest of the range to the bss
        bss = (0x80300000, 0x10000)
        a_data = A_DATA + [(9, 0x80308000, 0x100)]
        b_data = B_DATA_OTHER_SIZE + [(9, 0x80308000 + 0x60, 0x104)]
        pairs = loads(0x80308010, 0x60, 4) + loads(0x80301000, 0x400, 4)
        m = build(pairs, a_data, b_data, a_bss=bss, b_bss=(0x80300400, 0x10100))
        self.assertEqual(m.section_key(0x80308010), 9)
        self.assertEqual(m.section_key(0x80301000), 'bss')
        self.assertEqual(m.shifts[9], 0x60)
        self.assertEqual(m.shifts['bss'], 0x400)
        self.assertEqual(m.map_data(0x80308010), 0x80308070)
        self.assertEqual(m.map_data(0x8030C000), 0x8030C400)


class MapTest(unittest.TestCase):
    def test_low_memory_maps_to_itself(self):
        # text from 0x80003100 (as in a real DOL); 0x80003000-0x80003FFF outside it is low memory
        pairs = [([0x7C0802A6] * 4 + [BLR], [0x7C0802A6] * 4 + [BLR])] * 2
        m = build(pairs, A_DATA, B_DATA, text=0x80003100)
        text_end = 0x80003100 + 4 * 10
        self.assertEqual(m.map(0x80003000), 0x80003000)
        self.assertEqual(m.map(0x800030FC), 0x800030FC)
        self.assertEqual(m.map(text_end), text_end)       # (just past the text)
        self.assertEqual(m.map(0x80003FFC), 0x80003FFC)
        self.assertEqual(m.map(0x80003104), 0x80003104)   # in the text: by its run
        self.assertIsNone(m.map(0x80004000))              # not low memory, in no section
        self.assertEqual(m.map(S7 + 8), S7 + 8 + MOVE7)   # data: same-size fallback shift

    def test_map_code_outside_runs(self):
        m = build([([0x7C0802A6, BLR], [0x7C0802A6, BLR])], A_DATA, B_DATA)
        self.assertEqual(m.map_code(TEXT + 4), TEXT + 4)
        self.assertIsNone(m.map_code(TEXT + 8))
        self.assertIsNone(m.map_code(TEXT - 4))


class BranchTest(unittest.TestCase):
    def test_norm_of_branches(self):
        self.assertEqual(norm(0x48001234), 0x48000000)   # b
        self.assertEqual(norm(0x48001235), 0x48000001)   # bl
        self.assertEqual(norm(0x48001236), 0x48000002)   # ba (AA set)
        self.assertEqual(norm(0x48001237), 0x48000003)   # bla
        self.assertEqual(norm(0x41820010), 0x41820000)   # beq: BO/BI kept
        self.assertEqual(norm(0x41820012), 0x41820002)   # beqa

    def test_norm_of_immediates(self):
        self.assertEqual(norm(addi(3, 4, 0x1234)), addi(3, 4, 0))
        self.assertEqual(norm(addi(3, 1, 0x10)), addi(3, 1, 0x10))     # stack: kept
        self.assertEqual(norm(lwz(3, 13, -0x7000)), lwz(3, 13, -0x7000))   # small data: kept
        self.assertEqual(norm(lwz(3, 2, 0x8)), lwz(3, 2, 0x8))
        self.assertEqual(norm(0x7C0802A6), 0x7C0802A6)                 # mflr: as is
        self.assertEqual(region_map.ADDR_IMM_OPS, {14, 15, 24, 25} | set(range(32, 56)))

    def test_the_masks_are_norms(self):
        self.assertTrue(all(norm(high << 16 | low) == (high << 16 | low) & region_map.NORM_MASKS[high]
                            for high in range(1 << 16) for low in (0, 0xFFFF)))

    def test_absolute_branch_target_differs(self):
        # ba to another place in each release: the same masked code, an exact pair
        body = [0x7C0802A6] * 3
        m = build([(body + [0x48001002], body + [0x48002002])], A_DATA, B_DATA)
        self.assertEqual(m.exact, {TEXT: TEXT})

    def test_absolute_against_relative_branch(self):
        # ba in one release, b in the other: not the same code, not paired
        body = [0x7C0802A6] * 3
        m = build([(body + [0x48001002], body + [0x48001000])], A_DATA, B_DATA)
        self.assertEqual(m.exact, {})
        self.assertIsNone(m.map_func(TEXT))


def distinct(n, first=0x7C000000):
    """n different instruction words (opcode 31: the masking leaves them alone)."""
    return [first + 0x100 * k for k in range(n)]


class RewrittenCodeTest(unittest.TestCase):
    """Functions whose code differs between the releases: the stretches lined up inside them
    (runs of MIN_RUN or more equal instructions) and which functions are paired by them."""

    def test_run_of_exactly_min_run_is_kept_and_one_shorter_is_not(self):
        n = region_map.MIN_RUN
        self.assertEqual(n, 8)
        same = distinct(n)
        # n equal words, then a word that differs: one run of n
        m = build([(same + [0x7C000001], same + [0x7C000002])], A_DATA, B_DATA)
        self.assertEqual(m.runs, [(TEXT, TEXT + 4 * n, TEXT)])
        # n - 1 equal words: too short to trust
        short = distinct(n - 1)
        m = build([(short + [0x7C000001, 0x7C000003], short + [0x7C000002, 0x7C000004])], A_DATA, B_DATA)
        self.assertEqual(m.runs, [])

    def test_run_ends_after_its_last_equal_word_and_follows_both_offsets(self):
        # a: 3 words only it has, 10 equal ones, 2 more; b: 1 word, the same 10, 4 more
        same = distinct(10, 0x7C100000)
        wa = [0x7C000001, 0x7C000002, 0x7C000003] + same + [0x7C000004, 0x7C000005]
        wb = [0x7C000006] + same + [0x7C000007, 0x7C000008, 0x7C000009, 0x7C00000A]
        self.assertEqual(len(wa), len(wb))
        m = build([(wa, wb)], A_DATA, B_DATA)
        self.assertEqual(m.runs, [(TEXT + 12, TEXT + 52, TEXT + 4)])
        self.assertIsNone(m.map_code(TEXT + 8))        # before the run
        self.assertEqual(m.map_code(TEXT + 12), TEXT + 4)
        self.assertEqual(m.map_code(TEXT + 48), TEXT + 40)   # its last instruction
        self.assertIsNone(m.map_code(TEXT + 52))       # just after it
        self.assertEqual(m.exact, {})

    def test_changed_function_is_paired_when_its_start_lands_on_a_start_of_the_block(self):
        wa1, wb1 = distinct(9, 0x7C200000) + [0x7C000001], distinct(9, 0x7C200000) + [0x7C000002]
        wa2, wb2 = distinct(9, 0x7C300000) + [0x7C000003], distinct(9, 0x7C300000) + [0x7C000004]
        m = build([(wa1, wb1), (wa2, wb2)], A_DATA, B_DATA)
        self.assertEqual(m.exact, {})
        self.assertEqual(m.func_pairs, {TEXT: TEXT, TEXT + 40: TEXT + 40})
        self.assertEqual(m.map_func(TEXT + 40), TEXT + 40)

    def test_changed_function_landing_inside_a_function_is_not_paired(self):
        # a's first nine words are b's last nine: its start maps to TEXT + 4, which is no start
        same = distinct(9, 0x7C400000)
        m = build([(same + [0x7C000001], [0x7C000002] + same)], A_DATA, B_DATA)
        self.assertEqual(m.runs, [(TEXT, TEXT + 36, TEXT + 4)])
        self.assertEqual(m.map_code(TEXT), TEXT + 4)
        self.assertEqual(m.func_pairs, {})


class SummaryTest(unittest.TestCase):
    """main()'s printout: the order of the data lines and the numbers of the first line."""

    def run_main(self, m, ref_count):
        region = mock.Mock()
        with mock.patch.object(region_map, 'by_id', lambda game_id: region), \
                mock.patch.object(region_map, 'load', lambda r: m), \
                mock.patch.object(region_map, 'load_funcs', lambda path: [(0, 4)] * ref_count), \
                mock.patch.object(sys, 'argv', ['region_map.py', 'RXXE01']):
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                region_map.main()
        return out.getvalue()

    def test_shift_order_is_by_the_text_of_the_pair(self):
        shifts = {8: 0xFFFFFFE0, 7: 0x40, 107: 0x20, 'bss': 0x1C0}
        self.assertEqual(region_map.shift_order(shifts),
                         [('bss', 0x1C0), (107, 0x20), (7, 0x40), (8, 0xFFFFFFE0)])

    def test_summary_text(self):
        wa1, wb1 = distinct(9, 0x7C200000) + [0x7C000001], distinct(9, 0x7C200000) + [0x7C000002]
        wa2, wb2 = distinct(9, 0x7C300000) + [0x7C000003], distinct(9, 0x7C300000) + [0x7C000004]
        m = build([(wa1, wb1), (wa2, wb2)], A_DATA, B_DATA)
        m.shifts = {8: 0xFFFFFFE0, 7: 0x40, 107: 0x20, 'bss': 0x1C0}
        self.assertEqual(self.run_main(m, 5),
                         'matched 2 functions out of 5 in the reference release; '
                         'runs cover 90.00% of its code\n'
                         '  data bss: shift +0x1c0\n'
                         '  data 107: shift +0x20\n'
                         '  data 7: shift +0x40\n'
                         '  data 8: shift -0x20\n')


if __name__ == '__main__':
    unittest.main()
