#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The pieces of code in cartridge files: the package's five, and hand-made ones.

  python test_n64_code.py [--help] [unittest's options]
  N64_TESTS = the folder with the .z64 and .expected.json files (default: n64-tests beside this file; without it what
  needs it is skipped)
The package's programs contain miniz and stb: licenses/n64-test-programs.txt.
"""
import io
import contextlib
import json
import os
import random
import sys
import tempfile
import tracemalloc
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.dirname(HERE), HERE]
from mips import n64_code                              # noqa: E402
from mips.n64_code import Cartridge, Record            # noqa: E402
from mips.n64_finder import N64Program                 # noqa: E402
from words import *                                    # noqa: E402,F403

DATA = TESTS
_images = {}


def image(name):
    if name not in _images:
        with open(os.path.join(DATA, name + '.z64'), 'rb') as f:
            _images[name] = f.read()
    return _images[name]


def expected(name):
    with open(os.path.join(DATA, name + '.expected.json'), encoding='utf-8') as f:
        out = []
        for p in json.load(f)['pieces']:
            out.append({'file': p['file'], 'address': p['address'], 'code_ends': p['code_ends'],
                        'functions': [f[:2] for f in p['functions']],
                        'jump_tables': sorted(({k: t[k] for k in ('at', 'in_function', 'targets')}
                                               for t in p['jump_tables']), key=lambda t: t['at'])})
        return out


def found(cartridge):
    """The same form; the hand-written start code has no entry in the lists."""
    out = []
    for p in cartridge.report()['pieces']:
        functions = [f for f in p['functions'] if f[0] != '0x80001000']
        assert all(t['length_proven'] for t in p['jump_tables'])
        out.append({'file': p['file'], 'address': p['address'], 'code_ends': p['code_ends'], 'functions': functions,
                    'jump_tables': sorted(({k: t[k] for k in ('at', 'in_function', 'targets')}
                                           for t in p['jump_tables']), key=lambda t: t['at'])})
    return out


@needs(DATA)
class Package(unittest.TestCase):
    maxDiff = 2000

    def test_programs(self):
        for name in ('mips2-O2', 'mips2-Os', 'mips3-O2'):
            with self.subTest(name):
                c = Cartridge(image(name)).find()
                self.assertEqual(found(c), expected(name))
                self.assertEqual((c.homeless, c.refused), ([], []))
                self.assertEqual([j for p in c.pieces for j in p.program.unknown_jumps], [])

    def test_header_a_megabyte_too_high(self):
        c = Cartridge(image('entry-1MiB-higher')).find()
        self.assertEqual(c.start, 0x80101000)
        self.assertEqual(found(c), expected('mips2-O2'))

    def test_data_and_a_lone_piece(self):
        name = 'with-data-and-a-lone-piece'
        c = Cartridge(image(name)).find()
        self.assertEqual(found(c), expected('mips2-O2'))
        self.assertEqual(c.homeless, [(0x9E000, 20)])
        c = Cartridge(image(name), [(0x9E000, 0x80280000, 20)]).find()
        lone = c.pieces.pop()
        self.assertEqual((lone.offset, lone.address, lone.code_end), (0x9E000, 0x80280000, 0x80280014))
        self.assertEqual((found(c), c.homeless), (expected('mips2-O2'), []))

    def test_records_that_make_no_sense(self):
        size = len(image('mips2-O2'))
        bad = [(0, 0x80280000, 20), (size, 0x80280000, 20), (size - 8, 0x80280000, 20), (0x40001, 0x80300000, 20),
               (0x40002, 0x80300000, 20), (0x40000, 0x1000, 20), (0x40000, 0x80280000, 0x2000),
               (0x40000, 0x80300000, 0), (0x40000, 0x807FFFF0, 0x2000), (0x40000, 0x80300001, 0x100)]
        c = Cartridge(image('mips2-O2'), bad).find()
        self.assertEqual([r for r, _ in c.refused], [Record(*r) for r in bad])
        self.assertEqual((found(c), c.homeless), (expected('mips2-O2'), []))

    def test_true_record_of_known_code(self):
        c = Cartridge(image('mips2-O2'), [(0x40000, 0xA0300000, 0x23C0)]).find()
        self.assertEqual((c.refused, found(c)), ([], expected('mips2-O2')))
        self.assertEqual(c.pieces[1].how, 'its calls and a record')


FRAME = [addiu(SP, SP, -24), sw(RA, 20, SP)]
LEAVE = [lw(RA, 20, SP), RETURN, addiu(SP, SP, 24)]


def piece(address, sizes=(5, 9, 3, 14, 6, 11), calls=((0, 1), (0, 2), (2, 3), (3, 4), (4, 5))):
    """Words of functions of these sizes at address; calls: (which, whom)."""
    at, places = 0, []
    bodies = []
    for n, size in enumerate(sizes):
        body = [*FRAME, *[addiu(V0, V0, n + k) for k in range(size)]]
        body += [None if c == n else None for c, _ in calls if c == n for _ in (0, 1)] + LEAVE
        places.append(at)
        bodies.append(body)
        at += len(body)
    out = []
    for n, body in enumerate(bodies):
        targets = [t for c, t in calls if c == n]
        holes = [k for k, w in enumerate(body) if w is None]
        for k, t in zip(holes[::2], targets):
            body[k], body[k + 1] = jal(address + 4 * places[t]), NOP
        out += body
    return out


def cartridge(parts, size=0x10000, start=0x80001000):
    out = bytearray(size)
    out[8:12] = start.to_bytes(4, 'big')
    for offset, words in parts.items():
        out[offset:offset + 4 * len(words)] = data(words)
    return bytes(out)


def where(c):
    return [(p.offset, p.address, len(p.functions)) for p in c.pieces]


def apart(r, gap, count, calls, how, start=0x80001000, header=None):
    """A cartridge whose start code is followed by the words `gap`, then `count` ordinary functions with `calls` calls
    among them; (file, {starts of these functions})."""
    first = {'j': 4, 'jal': 4, 'jr': 5, 'break': 7}[how]
    base = start + 4 * (first + len(gap))
    words = piece(base, [r.randrange(4, 30) for _ in range(count)], sorted((r.randrange(count), r.randrange(count)) for _ in range(calls)))
    starts = [base + 4 * n for n, w in enumerate(words) if w == FRAME[0]]
    to = r.choice(starts)
    code = {'j': [lui(SP, 0x8040), j(to), NOP, NOP], 'jal': [lui(SP, 0x8040), jal(to), NOP, 0x0000000D],
            'jr': [lui(SP, 0x8040), lui(T0, high(to)), addiu(T0, T0, to), jr(T0), NOP],
            'break': [lui(SP, 0x8040), jal(to), NOP, lui(T0, 0xBFFF), sw(0, -16, T0), 0x0000000D, NOP]}[how]
    return cartridge({0x1000: code + gap + words}, 0x20000, header or start), set(starts)


def behind(r, pieces=2, count=20, calls=25, data=0, zeros=0, variables=0, address=None, first=(40, 40)):
    """A cartridge with a first piece and `pieces` others right behind it in the file, all of them loaded at `address`
    (default: where the first one ends in memory, so that they take turns there);
    (file, [(file offset, address, functions)] of these others)."""
    def some(at, count, calls):
        return piece(at, [r.randrange(4, 30) for _ in range(count)], sorted((r.randrange(count), r.randrange(count)) for _ in range(calls)))
    words = some(0x80001000, *first) + [r.getrandbits(31) | 0xFC000000 for _ in range(data)]
    words += [NOP] * (-len(words) % 4)
    address, want = address or 0x80001000 + 4 * len(words) + variables, []
    for _ in range(pieces):
        words += [NOP] * zeros
        want.append((0x1000 + 4 * len(words), address, count))
        words += some(address, count, calls)
        words += [NOP] * (-len(words) % 4)
    return cartridge({0x1000: words}, 0x20000), want


def starts_of(c):
    return {f.start for p in c.pieces for f in p.functions}


class StartCode(unittest.TestCase):
    """Start code that never returns and lies apart from the rest."""
    GAPS = {'zero': [0], 'zeros': [0] * 13, 'many zeros': [0] * 29, 'text': [0x48656C6C, 0x6F20776F, 0x726C6421, 0x0A00FFFF],
            'filler': [0xEFEFEFEF]}

    def all_found(self, **more):
        for name, gap in self.GAPS.items():
            for count, calls in ((8, 0), (8, 2), (30, 5)):
                for seed in range(4):
                    how = ('j', 'jr', 'jal', 'break')[seed]
                    image, want = apart(random.Random(seed), gap, count, calls, how, **more)
                    c = Cartridge(image).find()
                    self.assertEqual({hex(a) for a in starts_of(c) ^ want}, {'0x80001000'}, (name, count, calls, how))
                    self.assertEqual((c.homeless, c.start_known, c.report()['code_at_the_start']), ([], True, True))

    def test_apart(self):
        self.all_found()

    def test_far_away_but_called(self):
        for how in ('j', 'jr', 'jal'):
            image, want = apart(random.Random(1), [0] * 1500, 8, 2, how)
            self.assertEqual(starts_of(Cartridge(image).find()), want | {0x80001000}, how)

    def test_header_a_megabyte_too_high(self):
        for name, gap in self.GAPS.items():
            image, want = apart(random.Random(3), gap, 30, 60, 'jal', header=0x80101000)
            self.assertEqual(starts_of(Cartridge(image).find()), want | {0x80001000}, name)

    def test_main_right_behind_the_start_code(self):
        for gap in ([], [0], [0] * 13):
            code = [lui(SP, 0x8040), j(0x80001000 + 4 * (3 + len(gap))), NOP] + gap
            c = Cartridge(cartridge({0x1000: code + piece(0x80001000 + 4 * len(code), calls=())})).find()
            self.assertEqual((where(c), len(starts_of(c))), ([(0x1000, 0x80001000, 7)], 7), len(gap))

    def test_nothing_leads_there(self):
        # neither the start code nor any call: only the place next to the start code says where it runs
        lonely = piece(0, calls=())
        for last in (0xFFFFFFFF, 0x0A00FFFF, 0x0D0A6162):       # (the last two look like J and JAL)
            words = [lui(SP, 0x8040), 0x0000000D, NOP] + [0] * 29 + lonely + [0x48656C6C, 0x6F20776F, 0x726C6421, last] * 2 + lonely
            c = Cartridge(cartridge({0x1000: words})).find()
            self.assertEqual((len(c.pieces), len(starts_of(c)) >= 13, c.homeless), (1, True, []), hex(last))

    def test_calls_that_speak_against_it(self):
        other = piece(0x80200000, calls=((0, 1), (2, 3)))
        c = Cartridge(cartridge({0x1000: [lui(SP, 0x8040), 0x0000000D, NOP] + [0] * 29 + other})).find()
        self.assertEqual((where(c), c.homeless), ([(0x1000, 0x80001000, 1)], [(0x1080, 4 * len(other))]))

    def test_a_gap_that_means_another_load(self):
        lonely = piece(0, calls=())
        c = Cartridge(cartridge({0x1000: [lui(SP, 0x8040), 0x0000000D, NOP], 0x2000: lonely})).find()
        self.assertEqual((where(c), c.homeless), ([(0x1000, 0x80001000, 1)], [(0x2000, 4 * len(lonely))]))

    def test_no_code_at_the_start_is_reported(self):
        c = Cartridge(cartridge({0x1000: [0xFFFFFFFF] * 8, 0x4000: piece(0x80200000)})).find()
        self.assertEqual((c.start_known, c.report()['code_at_the_start'], len(c.pieces)), (False, False, 1))


class Behind(unittest.TestCase):
    """Pieces right behind the first one in the file that aren't part of it."""

    def pieces(self, c, offset):
        return [(p.offset, p.address, len(p.functions)) for p in c.pieces if p.offset >= offset]

    def test_two_that_take_turns(self):
        for more in ({}, {'data': 200}, {'calls': 12}, {'zeros': 300}, {'variables': 0x4000}):
            for seed in range(5):
                image, want = behind(random.Random(seed), **more)
                c = Cartridge(image).find()
                self.assertEqual((self.pieces(c, want[1][0]), c.pieces[-1].how, c.homeless), ([want[1]], 'its calls', []), (more, seed))
                here = {f.start - p.shift for p in c.pieces for f in p.functions}
                self.assertEqual(len(here), 80, (more, seed))
                self.assertEqual({p.address + want[0][0] - p.offset for p in c.pieces if p.offset <= want[0][0]} & {want[0][1]}, {want[0][1]})

    def test_three_that_take_turns(self):
        for seed in range(4):
            image, want = behind(random.Random(seed), 3)
            self.assertEqual(self.pieces(Cartridge(image).find(), want[1][0]), want[1:], seed)

    def test_over_the_end_of_the_first_piece_only_with_more_proof(self):
        # one that is loaded over the first piece's end: five calls are enough anywhere else, not there; six are
        main, sizes = piece(0x80001000), (5, 9, 3, 14, 6, 11, 8, 4, 17, 7)
        end = 0x80001000 + 4 * len(main)
        for address, calls, known in ((0x80200000, 4, True), (0x80200000, 5, True), (end - 0x40, 4, False), (end - 0x40, 5, False),
                                      (end - 0x80, 5, False), (end - 0x40, 6, True), (end - 0x80, 8, True)):
            words = piece(address, sizes, [(n, n + 1) for n in range(calls)])
            c = Cartridge(cartridge({0x1000: main, 0x8000: words})).find()
            self.assertEqual((where(c)[1:], c.homeless), ([(0x8000, address, 10)], []) if known else ([], [(0x8000, 4 * len(words))]), (hex(address), calls))

    def test_too_few_calls(self):
        # unknown, right or said to be assumed. (With one call in twenty that fits a wrong address by accident nothing
        # tells the difference: one cartridge in 30 may go wrong)
        silent = 0
        for calls in (2, 4, 6):
            for seed in range(10):
                image, want = behind(random.Random(seed), calls=calls)
                silent += any(f.start - p.shift >= want[1][0] and f.start - p.shift - want[1][0] + want[1][1] != f.start
                              and not any(o <= f.start - p.shift < o + n for o, n in p.assumed)
                              for p in Cartridge(image).find().pieces for f in p.functions)
        self.assertLessEqual(silent, 1)

    def test_one_that_belongs_elsewhere(self):
        for first in ((40, 40), (40, 10), (40, 3), (10, 5)):
            for seed in range(4):
                image, want = behind(random.Random(seed), 1, first=first, address=0x80300000)
                c = Cartridge(image).find()
                self.assertEqual((where(c)[0], self.pieces(c, want[0][0])), ((0x1000, 0x80001000, first[0]), want), (first, seed))

    def test_what_is_only_assumed_is_said(self):
        image, want = behind(random.Random(1), calls=0)
        c = Cartridge(image).find()
        self.assertEqual((where(c), len(c.pieces[0].assumed)), ([(0x1000, 0x80001000, 80)], 1))
        (lo, size), = c.pieces[0].assumed
        self.assertLessEqual(lo, want[0][0])
        self.assertGreaterEqual(lo + size, want[1][0] + 0x200)
        self.assertEqual(c.report()['pieces'][0]['assumed'], [[hex(lo), size]])
        out = io.StringIO()
        with tempfile.TemporaryDirectory() as folder:
            with open(os.path.join(folder, 'a.z64'), 'wb') as f:
                f.write(image)
            with contextlib.redirect_stdout(out):
                n64_code.main([os.path.join(folder, 'a.z64')])
        self.assertIn(f'file {lo:x}: {size} bytes have this address only because of what lies next to it (assumed)', out.getvalue())
        # and that the list isn't complete: in what is printed, in the JSON and in the help
        self.assertIn(n64_code.NOT_ALL, out.getvalue())
        self.assertEqual((c.report()['assumed_is_complete'], c.report()['about_assumed']), (False, n64_code.NOT_ALL))
        told = io.StringIO()
        with contextlib.redirect_stdout(told), self.assertRaises(SystemExit):
            n64_code.main(['--help'])
        self.assertIn('The list is not complete', ' '.join(told.getvalue().split()))
        # nothing is assumed where a record or calls say it
        c = Cartridge(image, [(0x1000, 0x80001000, want[1][0] - 0x1000), (want[1][0], want[1][1], len(image) - want[1][0])]).find()
        self.assertEqual((self.pieces(c, want[1][0]), [p.assumed for p in c.pieces]), ([want[1]], [[], []]))
        full = [(n, n + 1) for n in range(5)] + [(5, 0)]
        c = Cartridge(cartridge({0x1000: piece(0x80001000, calls=full), 0x4000: piece(0x80200000, calls=full)})).find()
        self.assertEqual([(p.how, p.assumed) for p in c.pieces], [('its calls', []), ('its calls', [])])

    def test_code_beside_the_start_without_calls_is_assumed(self):
        words = [lui(SP, 0x8040), 0x0000000D, NOP] + [0] * 29 + piece(0, calls=())
        c = Cartridge(cartridge({0x1000: words})).find()
        self.assertEqual((where(c), c.pieces[0].how, c.pieces[0].assumed), ([(0x1000, 0x80001000, 7)], 'the header', [(0x1080, 4 * (len(words) - 32))]))

    def test_calls_into_what_takes_turns_add_nothing(self):
        # the second piece's calls, some to a place inside a function of the first of the two, are its own
        image, want = behind(random.Random(4))
        first = next(p for p in Cartridge(image).find().pieces if p.offset == 0x1000)
        self.assertEqual(len(first.functions), 60)


class Made(unittest.TestCase):
    def test_same_address_twice(self):
        c = Cartridge(cartridge({0x1000: piece(0x80001000), 0x4000: piece(0x80200000),
                                 0x6000: piece(0x80200000, (3, 8, 20, 4, 6, 7))})).find()
        self.assertEqual(where(c), [(0x1000, 0x80001000, 6), (0x4000, 0x80200000, 6), (0x6000, 0x80200000, 6)])

    def test_two_pieces_end_to_end(self):
        one, two = piece(0x80200000), piece(0x80200000, (3, 8, 20, 4, 6, 7))
        one += [NOP] * (-len(one) % 4)
        c = Cartridge(cartridge({0x1000: piece(0x80001000), 0x4000: one + two})).find()
        self.assertEqual(where(c)[1:], [(0x4000, 0x80200000, 6), (0x4000 + 4 * len(one), 0x80200000, 6)])

    def test_too_little_to_tell(self):
        lonely = piece(0x80200000, calls=())
        c = Cartridge(cartridge({0x1000: piece(0x80001000), 0x4000: lonely})).find()
        self.assertEqual((where(c), c.homeless), ([(0x1000, 0x80001000, 6)], [(0x4000, 4 * len(lonely))]))
        one_call = piece(0x80200000, calls=((0, 1),))
        c = Cartridge(cartridge({0x1000: piece(0x80001000), 0x4000: one_call})).find()
        self.assertEqual(c.homeless, [(0x4000, 4 * len(one_call))])
        # a record of one half places that half
        c = Cartridge(cartridge({0x1000: piece(0x80001000), 0x4000: lonely}), [(0x4000, 0x80200000, 0x40)]).find()
        self.assertEqual(where(c)[1][:2], (0x4000, 0x80200000))
        self.assertEqual(c.homeless, [(0x4040, 4 * len(lonely) - 0x40)])

    def test_records_of_code_without_an_address(self):
        one_call = piece(0x80200000, calls=((0, 1),))
        n = 4 * len(one_call)
        files = cartridge({0x1000: piece(0x80001000), 0x4000: one_call})
        for record, why in (((0x4000, 0x80200010, n), 'the calls'),          # its call would land inside a function
                            ((0x4002, 0x80200000, n - 4), 'not a multiple'), ((0x4001, 0x80200001, 20), 'not a multiple')):
            c = Cartridge(files, [record]).find()
            self.assertEqual((c.homeless, len(c.refused)), ([(0x4000, n)], 1), record)
            self.assertIn(why, c.refused[0][1])
        c = Cartridge(files, [(0x4000, 0x80200000, n)]).find()
        self.assertEqual((where(c)[1], c.homeless), ((0x4000, 0x80200000, 6), []))

    def test_mapped_code(self):
        # calls into 7F000000: the top four bits can't be seen in a call, so no address without a record
        words = piece(0x7F000000)
        files = cartridge({0x1000: piece(0x80001000), 0x4000: words})
        c = Cartridge(files).find()
        self.assertEqual((len(c.pieces), c.homeless), (1, [(0x4000, 4 * len(words))]))
        c = Cartridge(files, [(0x4000, 0x7F000000, 4 * len(words))]).find()
        self.assertEqual((where(c)[1], c.homeless), ((0x4000, 0x7F000000, 6), []))

    def test_header_counts_when_the_calls_say_nothing(self):
        c = Cartridge(cartridge({0x1000: piece(0x80001000, calls=())})).find()
        self.assertEqual((where(c), c.pieces[0].how), ([(0x1000, 0x80001000, 6)], 'the header'))

    def test_part_without_calls_between_two_with(self):
        words = piece(0x80001000)
        gap = [0xFFFFFFFF] * 8
        leaves = [addiu(V0, 0, 1), RETURN, NOP] * 3
        n = 4 * len(words + gap + leaves + gap)
        c = Cartridge(cartridge({0x1000: words + gap + leaves + gap + piece(0x80001000 + n)})).find()
        self.assertEqual((where(c)[0][:2], len(c.pieces), c.homeless), ((0x1000, 0x80001000), 1, []))

    def test_function_of_the_first_piece_only_others_call(self):
        # after data, without a frame: nothing in the first piece leads there
        hidden = 0x80001000 + 4 * len(piece(0)) + 32
        first = piece(0x80001000) + [0xFFFFFFFF] * 8 + [addiu(V0, 0, 1), RETURN, NOP] + [*FRAME, *LEAVE]
        def go(target):
            second = piece(0x80200000) + [*FRAME, jal(target), NOP, *LEAVE]
            c = Cartridge(cartridge({0x1000: first, 0x4000: second})).find()
            return hidden in [f.start for f in c.pieces[0].functions]
        self.assertTrue(go(hidden))
        self.assertFalse(go(0x80001000))

    def test_noise(self):
        r = random.Random(5)
        noise = [r.getrandbits(32) for _ in range(12000)]
        c = Cartridge(cartridge({0x1000: piece(0x80001000), 0x2000: noise})).find()
        self.assertEqual((where(c), c.homeless), ([(0x1000, 0x80001000, 6)], []))

    def many(self, seed, count, targets, own=0, leave=0, stay=0, to=(), address=0x80200000):
        """`count` functions that call `targets`; own: every n-th also one of its own; leave: so many end in a J to
        one of `to` (default: their own); stay: so many hold a J inside."""
        r = random.Random(seed)
        plan = []
        for k in range(count):
            plan.append(([r.choice(targets)] if targets else [], k % own == 0 if own else False, k < leave, k < stay, r.randrange(4, 30)))
        places, at = [], 0
        for calls, mine, leaves, stays, size in plan:
            places.append(at)
            at += 5 + 2 * (len(calls) + mine + stays) + size
        out = []
        for calls, mine, leaves, stays, size in plan:
            out += FRAME
            for t in calls + [address + 4 * r.choice(places)] * mine:
                out += [jal(t), NOP]
            if stays:
                out += [j(address + 4 * len(out) + 8), NOP]
            out += [addiu(V0, V0, n) for n in range(size)]
            out += [LEAVE[0], j(r.choice(to or [address + 4 * p for p in places])) if leaves else RETURN, LEAVE[2]]
        return out, [address + 4 * p for p in places]

    def test_calls_into_the_main_program_only(self):
        for seed in range(12):
            main, there = self.many(seed, 60, (), own=1, address=0x80001000)
            words, _ = self.many(seed + 100, 20, there)
            files = cartridge({0x1000: main, 0x8000: words})
            c = Cartridge(files).find()
            self.assertEqual((len(c.pieces), c.homeless), (1, [(0x8000, 4 * len(words))]), seed)
            c = Cartridge(files, [(0x8000, 0x80200000, 4 * len(words))]).find()
            self.assertEqual((where(c)[1:], c.refused), ([(0x8000, 0x80200000, 20)], []), seed)

    def test_calls_into_a_piece_that_is_not_known(self):
        for seed in range(12):
            other = [0x80280000 + 4 * random.Random(seed + n).randrange(4000) for n in range(20)]
            c = Cartridge(cartridge({0x1000: piece(0x80001000), 0x8000: self.many(seed, 20, other)[0]})).find()
            self.assertEqual(len(c.pieces), 1, seed)

    def test_jumps_that_leave_their_function(self):
        main, there = self.many(1, 60, (), own=1, address=0x80001000)
        for leave, stay, to in ((10, 3, ()), (20, 0, ()), (10, 3, there), (20, 0, there), (1, 0, [0x80200000 + 0x24])):
            words, _ = self.many(2, 40, (), own=1, leave=leave, stay=stay, to=to)
            c = Cartridge(cartridge({0x1000: main, 0x8000: words})).find()
            self.assertEqual(where(c)[1:], [(0x8000, 0x80200000, 40)], (leave, stay, len(to)))

    def test_many_pieces_end_to_end(self):
        for count in (3, 12, 20):
            parts, want = [], []
            for n in range(count):
                want.append((0x4000 + 4 * len(parts), 0x80200000, 14 + n % 5))
                parts += self.many(n, 14 + n % 5, (), own=1)[0]
                parts += [NOP] * (-len(parts) % 4)
            c = Cartridge(cartridge({0x1000: piece(0x80001000), 0x4000: parts}, 0x20000)).find()
            self.assertEqual((where(c)[1:], c.homeless), (want, []), count)

    def many_small(self, seed, count, align=1, calls=8):
        """(file, true records, {(file offset, address)} of the functions): pieces of 10 functions with some calls among
        themselves, end to end in the file, all at 80200000."""
        r = random.Random(seed)
        words, records, want = [], [], set()
        for _ in range(count):
            sizes = [r.randrange(4, 30) for _ in range(10)]
            part = piece(0x80200000, sizes, sorted((r.randrange(10), r.randrange(10)) for _ in range(calls)))
            at = 0x8000 + 4 * len(words)
            records.append((at, 0x80200000, 4 * len(part)))
            starts = [n for n, w in enumerate(part) if w == FRAME[0]]
            want |= {(at + 4 * n, 0x80200000 + 4 * n) for n in starts}
            words += part + [NOP] * (-len(part) % align)
        return cartridge({0x1000: piece(0x80001000), 0x8000: words}, 0x9000 + 4 * len(words)), records, want

    @staticmethod
    def placed(c):
        return {(f.start - p.shift, f.start) for p in c.pieces if p.offset >= 0x8000 for f in p.functions}

    def test_a_true_record_always_wins(self):
        for seed, count, align in ((0, 30, 4), (1, 40, 1)):
            files, true, want = self.many_small(seed, count, align)
            end = len(files)
            chunks = [(o + k, a + k, min(256, n - k)) for o, a, n in true for k in range(0, n, 256)]
            for name, records in (('true', true), ('in several goes', chunks),
                                  ('rounded up', [(o, a, min(n + 1023 & ~1023, end - o)) for o, a, n in true]),
                                  ('false ones too', [(o, a + 16, n) for o, a, n in true] + true)):
                c = Cartridge(files, records).find()
                self.assertEqual(self.placed(c) ^ want, set(), (count, name))
                self.assertEqual(len(c.refused), count if name == 'false ones too' else 0, (count, name))
                self.assertTrue(all(p.how.endswith('a record') for p in c.pieces if p.offset >= 0x8000))

    def test_a_record_rounded_up_into_code_nobody_recorded(self):
        files, true, want = self.many_small(3, 4)
        offset, address, size = true[1]
        c = Cartridge(files, [(offset, address, size + 0x400)]).find()
        self.assertEqual((self.placed(c) ^ want, c.refused), (set(), []))

    def test_false_records_are_refused(self):
        files, true, want = self.many_small(4, 6, calls=16)
        wrong = [(o, a + 0x10000, n) for o, a, n in true[::3]]
        c = Cartridge(files, wrong).find()
        self.assertEqual((self.placed(c) ^ want, [r for r, _ in c.refused]), (set(), [Record(*r) for r in wrong]))

    def test_a_record_of_half_a_piece(self):
        # the rest is known by its calls into the recorded half
        files, true, want = self.many_small(5, 3)
        c = Cartridge(files, [(o, a, n // 2 & ~3) for o, a, n in true]).find()
        self.assertEqual((self.placed(c) ^ want, c.refused, c.homeless), (set(), [], []))

    def test_a_limit_is_reported(self):
        files, path = cartridge({0x1000: piece(0x80001000), 0x4000: piece(0x80200000)}), None
        self.assertTrue(Cartridge(files).find().report()['complete'])
        names = 'STEPS_A_FUNCTION', 'STEPS_A_WORD', 'STEPS_MORE'
        kept = [getattr(N64Program, n) for n in names]
        try:
            N64Program.STEPS_A_FUNCTION = 90            # some functions
            c = Cartridge(files).find()
            self.assertFalse(c.complete)
            self.assertTrue([p for p in c.report()['pieces'] if not p['complete'] and p['functions_too_long']])
            N64Program.STEPS_A_FUNCTION, N64Program.STEPS_A_WORD, N64Program.STEPS_MORE = kept[0], 0, 5   # whole pieces
            c = Cartridge(files).find()
            self.assertEqual((c.complete, c.report()['complete'], c.report()['stopped_at_a_limit'][0][0]), (False, False, '0x1000'))
            with tempfile.TemporaryDirectory() as folder:
                path = os.path.join(folder, 'a.z64')
                with open(path, 'wb') as f:
                    f.write(files)
                out = io.StringIO()
                with contextlib.redirect_stdout(out):
                    n64_code.main([path])
                self.assertIn('not complete', out.getvalue())
        finally:
            for n, v in zip(names, kept):
                setattr(N64Program, n, v)

    def test_memory_when_many_calls_are_divided(self):
        # 400 calls, 400 proposals: what is kept for each call must stay small
        words, _ = self.many(1, 400, (), own=1, address=0x80001000)
        c = Cartridge(cartridge({0x1000: words}, 0x1000 + 4 * len(words)))
        area = c.areas()[0]
        evidence = c._evidence(area.lo, area.hi)
        tracemalloc.start()
        try:
            c._divide(area, evidence, 0)
            peak = tracemalloc.get_traced_memory()[1]
        finally:
            tracemalloc.stop()
        self.assertLess(peak, 3 << 20)

    def test_lone_piece_between_two_parts_of_another(self):
        words, gap = piece(0x80001000), [0xFFFFFFFF] * 8
        lone = piece(0x80300000, (5, 6), ((0, 1),))
        n = 4 * len(words + gap + lone + gap)
        c = Cartridge(cartridge({0x1000: words + gap + lone + gap + piece(0x80001000 + n)})).find()
        at = 0x1000 + 4 * len(words + gap)
        self.assertEqual(c.homeless, [(at, 4 * len(lone))])
        self.assertFalse([f for p in c.pieces for f in p.functions if at <= f.start - 0x80000000 < at + 4 * len(lone)])

    def test_bounded_proposals(self):
        words, _ = self.many(3, 60, (), own=1)
        files = cartridge({0x1000: piece(0x80001000), 0x8000: words})
        kept = n64_code.PAIRS
        try:
            n64_code.PAIRS = 2000                       # sampled, and counted by remainders first
            c = Cartridge(files).find()
            self.assertEqual(where(c)[1:], [(0x8000, 0x80200000, 60)])
            votes = c._proposals(set(range(0, 80000, 4)), list(range(0x200000, 0x280000, 8)), 3000)
            self.assertLessEqual(len(votes), 3000)
        finally:
            n64_code.PAIRS = kept

    def test_files_stored_the_other_way_round(self):
        right = bytearray(cartridge({0x1000: piece(0x80001000), 0x4000: piece(0x80200000)}))
        right[:4] = bytes.fromhex('80371240')
        halves, words = bytearray(right), bytearray(right)
        halves[::2], halves[1::2] = right[1::2], right[::2]
        for n in range(4):
            words[n::4] = right[3 - n::4]
        want = Cartridge(right).find().report()
        for image_, order in ((halves, 'half words swapped'), (words, 'words swapped')):
            c = Cartridge(image_).find()
            self.assertEqual((c.report(), c.order), (want, order))
        self.assertEqual(len(want['pieces']), 2)

    def test_odd_files(self):
        for bad in (b'', b'x' * 11, bytes(0x1000), bytes(0x1004), bytes(5000) + b'\x03\xe0\x00\x08',
                    cartridge({0x1000: [0xFFFFFFFF] * 8}), cartridge({0x1000: [RETURN]}, 0x1004),
                    cartridge({0x1000: piece(0x80001000)}, start=0x00000003)):
            c = Cartridge(bad, [(0x1000, 0x80001000, 4)]).find()
            c.report()

    @needs(DATA)
    def test_command_line(self):
        path = os.path.join(DATA, 'with-data-and-a-lone-piece.z64')
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            n64_code.main([path, '--loaded', '9E000:80280000:14', '--loaded', '0:80280000:14'])
        self.assertIn('file 9e000 -> 80280000..80280014: 1 functions', out.getvalue())
        self.assertIn('record 0:80280000:14 not used', out.getvalue())
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            n64_code.main([path, '--json'])
        self.assertEqual(json.loads(out.getvalue())['code_without_address'], [['0x9e000', 20]])


if __name__ == '__main__':
    if '--help' in sys.argv or '-h' in sys.argv:
        print(__doc__)
    unittest.main()
