# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/native_layers.py's SN Systems debug kernel finder (sn_kernel) and the
debugger libraries' bounded gap (between_named), on made-up DOLs.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import struct
import sys
import types
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from dol import Dol, Section   # noqa: E402
import native_layers   # noqa: E402
from test_dol_embedded import make_dol   # noqa: E402

BLR = 0x4E800020
NOP = 0x60000000


def lis(rd, imm):
    return (15 << 26) | (rd << 21) | (imm & 0xFFFF)


def addi(rd, ra, imm):
    return (14 << 26) | (rd << 21) | (ra << 16) | (imm & 0xFFFF)


def ori(ra, rs, imm):
    return (24 << 26) | (rs << 21) | (ra << 16) | (imm & 0xFFFF)


def lwz(rd, ra, d):
    return (32 << 26) | (rd << 21) | (ra << 16) | (d & 0xFFFF)


def bl(at, to):
    return (18 << 26) | ((to - at) & 0x3FFFFFC) | 1


TEXT = 0x80003100
DATA = 0x80100000
BASE = 0x80200000   # (the kernel's state block, kept in r31)


def build(with_marker=True):
    """main.dol text: [entry, game, kernel init (loads the marker, sets r31 to its state block,
    calls the next function), kernel helper, another that sets r31 and reads the block at 0x40,
    the driver (only pointed at by the kernel's table), one that builds an address inside the
    block, game, one that builds an address past it]; data: the marker string, then the table."""
    funcs, code = [], []

    def func(words):
        start = TEXT + len(code) * 4
        code.extend(words)
        funcs.append({'start': start, 'end': start + 4 * len(words)})
        return start
    entry = func([BLR])
    game1 = func([NOP, BLR])
    at = TEXT + len(code) * 4
    init = func([lis(3, DATA >> 16), addi(3, 3, DATA & 0xFFFF), lis(31, BASE >> 16),
                 ori(31, 31, BASE & 0xFFFF), bl(at + 16, at + 24), BLR])
    helper = func([NOP, BLR])
    user = func([lis(31, BASE >> 16), ori(31, 31, BASE & 0xFFFF), lwz(3, 31, 0x40), BLR])
    driver = func([BLR])
    far = func([lis(5, BASE >> 16), addi(5, 5, 0x10), BLR])   # (uses the state block: its own)
    game2 = func([NOP, BLR])
    past = func([lis(5, BASE >> 16), addi(5, 5, 0x100), BLR])   # (past the block's end: not its)
    marker = b'Waiting for SN Debugger...\0' if with_marker else b'Something else entirely..\0'
    data = marker + b'\0' * (-len(marker) % 4) + struct.pack('>I', driver)
    raw = make_dol([(0, TEXT, b''.join(struct.pack('>I', w) for w in code)),
                    (7, DATA, data + b'\0' * (-len(data) % 32))], entry=entry)
    return Dol(raw), funcs, dict(entry=entry, game1=game1, init=init, helper=helper, user=user,
                                 driver=driver, far=far, game2=game2, past=past)


class SnKernelTest(unittest.TestCase):
    def test_finds_kernel_code(self):
        dol, funcs, f = build()
        got = native_layers.sn_kernel(dol, funcs, {})
        # the init (loads its string), the helper after it, the other setter of its state block,
        # the driver its table points at, the user of the block; not the game's code around it,
        # the entry point, nor an address just past the block (0x48 long: its furthest offset 0x40)
        self.assertEqual(got, {f['init'], f['helper'], f['user'], f['driver'], f['far']})

    def test_none_without_its_strings(self):
        dol, funcs, _ = build(with_marker=False)
        self.assertEqual(native_layers.sn_kernel(dol, funcs, {}), set())

    def test_named_function_ends_the_stretch(self):
        dol, funcs, f = build()
        got = native_layers.sn_kernel(dol, funcs, {f['helper']: 'OSFoo'})
        self.assertNotIn(f['helper'], got)   # (an SDK function stays the SDK's)

    def test_ori_destination(self):
        # ori's destination is its second field: ori r4,r5,lo builds r5's lis half into r4
        w = {0: lis(5, 0x8020), 4: ori(4, 5, 0x1234)}
        self.assertEqual(native_layers._loads(w, {'start': 0, 'end': 8}), [(4, 0x80201234)])


class UnreferencedTest(unittest.TestCase):
    def test_only_code_nothing_reaches(self):
        dol, funcs, f = build()
        # game1 and game2: nothing calls them, builds their address or points at them
        got = native_layers.unreferenced(dol, funcs)
        self.assertIn(f['game1'], got)
        self.assertIn(f['game2'], got)
        self.assertNotIn(f['entry'], got)     # (the entry point: where the program starts)
        self.assertNotIn(f['helper'], got)    # (init calls it)
        self.assertNotIn(f['driver'], got)    # (the table points at it)


class LibraryHelpersTest(unittest.TestCase):
    def test_static_helpers(self):
        # [SIInterruptHandler, its helper, the helper's helper, one the game calls, a callback the
        # data points at, the game]: only the two helpers are the library's
        base = 0x80003100
        code = [bl(base, base + 8), BLR,                 # 0: named SI function: calls 1
                bl(base + 8, base + 16), BLR,            # 1: unnamed: calls 2
                NOP, BLR,                                # 2: unnamed: only 1 calls it
                NOP, BLR,                                # 3: unnamed: the game (5) calls it
                NOP, BLR,                                # 4: unnamed: pointed at from the data
                bl(base + 20, base + 24), BLR]           # 5: the game: calls 3
        funcs = [{'start': base + 8 * i, 'end': base + 8 * i + 8} for i in range(6)]
        data = struct.pack('>I', base + 32)
        raw = make_dol([(0, base, b''.join(struct.pack('>I', w) for w in code)),
                        (7, DATA, data + b'\0' * 28)], entry=base + 40)
        got = native_layers.library_helpers(Dol(raw), funcs, {base: 'SIInterruptHandler'}, {})
        si = native_layers.library_key('SIInterruptHandler')
        self.assertEqual(got, {base + 8: si, base + 16: si})


class HardwareNeighboursTest(unittest.TestCase):
    def test_library_code_among_its_library(self):
        # [GXSetGPMetric, an unnamed GX performance counter (writes the GX pipe), the game's
        # drawing code (GXBegin, then its own vertex writes), GXBegin, a function in the game far
        # from any GX function]
        base = 0x80003100
        code = [NOP, BLR, NOP, BLR, bl(base + 16, base + 24), BLR, NOP, BLR]
        funcs = [{'start': base + 8 * i, 'end': base + 8 * i + 8} for i in range(4)] + \
                [{'start': base + 0x800 + 8 * i, 'end': base + 0x808 + 8 * i} for i in range(5)] + \
                [{'start': base + 0x1000, 'end': base + 0x1008}]   # (5 of the game's own between)
        raw = make_dol([(0, base, b''.join(struct.pack('>I', w) for w in code) + b'\0' * (0x1000 - 32) +
                         struct.pack('>2I', NOP, BLR))], entry=base)
        names = {base: 'GXSetGPMetric', base + 24: 'GXBegin'}
        access = {'GXFIFO': {base + 8, base + 16, base + 0x1000}}
        got = native_layers.hardware_neighbours(Dol(raw), funcs, names, {}, access)
        self.assertEqual(got, {base + 8: native_layers.library_key('GXBegin')})


class BetweenNamedTest(unittest.TestCase):
    def test_debugger_gap_is_bounded(self):
        funcs = [{'start': a, 'end': a + 4} for a in range(0, 40, 4)]
        near = {0: 'DBInit', 8: 'DBRead'}          # one helper between: the debugger's
        self.assertEqual(native_layers.between_named(funcs, near), {4: 'debugger'})
        far = {0: 'DBInit', 36: 'DBRead'}          # 8 between: more than OTHER_GAP, not its
        self.assertEqual(native_layers.between_named(funcs, far), {})

    def test_layer_gap_is_bounded(self):
        # a layer's library: its helpers between two of its functions, but not a long stretch of
        # the game's code between two functions named alike by chance
        n = native_layers.LAYER_GAP
        funcs = [{'start': 4 * i, 'end': 4 * i + 4} for i in range(n + 3)]
        self.assertEqual(native_layers.between_named(funcs, {0: 'OSInit', 8: 'OSReport'}), {4: native_layers.library_key('OSInit')})
        self.assertEqual(native_layers.between_named(funcs, {0: 'OSInit', 4 * (n + 2): 'OSReport'}), {})


class ReadyNamesTest(unittest.TestCase):
    def test_efb_accessors_given_always(self):
        # 4x4 Evolution 2's GXPeekARGB / GXPokeARGB (9 and 8 words, no hardware seen by scan): given
        # though no layer is ready and they are under MIN_WORDS; GXPokeZMode (7 words) is not
        names = {0x801723A8: 'GXPokeZMode', 0x801723D0: 'GXPeekARGB', 0x801723F4: 'GXPokeARGB'}
        sizes = {0x801723A8: 7, 0x801723D0: 9, 0x801723F4: 8}
        self.assertEqual(native_layers.ready_names(names, [], sizes, 'gc', {}),
                         {'GXPeekARGB': 0x801723D0, 'GXPokeARGB': 0x801723F4})
        # (a name the game has twice: neither)
        self.assertEqual(native_layers.ready_names({0x100: 'GXPokeARGB', 0x200: 'GXPokeARGB'}, [], {}, 'gc', {}), {})


class GameOwnTest(unittest.TestCase):
    """A game's own function with a native override (GAME_OWN): given with its layer's names."""

    def test_given_with_its_layer(self):
        names = {0x802AAD5C: 'XDFifoWrapCheck', 0x800C79B0: 'GXSetCopyFilter'}
        sizes = {0x802AAD5C: 137, 0x800C79B0: 40}
        self.assertEqual(native_layers.ready_names(names, ['graphics'], sizes),
                         {'XDFifoWrapCheck': 0x802AAD5C, 'GXSetCopyFilter': 0x800C79B0})
        # not while the graphics layer isn't ready
        self.assertEqual(native_layers.ready_names(names, ['os'], sizes), {})

    def test_still_the_games_for_the_analysis(self):
        # (its hardware accesses are still listed as the game's own)
        self.assertIsNone(native_layers.library_of('XDFifoWrapCheck'))


class WordsBetweenTest(unittest.TestCase):
    def test_the_same_as_of_all_words(self):
        texts = [Section('text', 0, 0, TEXT, bytes(range(1, 43))), Section('text', 1, 0, TEXT + 40, bytes(range(50, 90))),     # (they overlap)
                 Section('text', 2, 0, TEXT + 200, bytes(range(16)), embedded=True)]
        dol = types.SimpleNamespace(text=texts)
        words = native_layers._read_words(dol)
        for start in range(TEXT - 8, TEXT + 100):
            for end in range(start - 4, TEXT + 104, 3):
                self.assertEqual(native_layers._words_between(dol, start, end), {a: w for a, w in words.items() if start <= a < end})


if __name__ == '__main__':
    unittest.main()
