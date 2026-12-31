# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/sdk_libs.py: library functions named by their exact code (EXACT), for the ones whose
masked code ("same code") another library function shares, and by their place in a named
caller's calls (_by_calls)."""
import os
import sys
import types
import unittest
from unittest import mock

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import sdk_libs   # noqa: E402
from dol import Section   # noqa: E402
from code_shape import CALL, CodeShape, runs   # noqa: E402


def bl(frm, to):
    """The bl instruction at frm that calls to."""
    return 0x48000001 | ((to - frm) & 0x03FFFFFC)


def op(primary, r, d, ra):
    """A load, store or addi: primary opcode, register, offset, base register."""
    return primary << 26 | r << 21 | ra << 16 | (d & 0xFFFF)


def fake_game(funcs):
    """An object like sdk_find.Game with the functions' code: [(start, [words])]."""
    mem = {}
    for start, words in funcs:
        for i, w in enumerate(words):
            mem[start + 4 * i] = w
    g = types.SimpleNamespace()
    g.funcs = [{'start': s, 'end': s + 4 * len(w)} for s, w in funcs]
    def words_at(a, n):   # (None outside them, as tools/dol.py Dol's)
        ws = [mem.get(a + 4 * i) for i in range(n)]
        return None if None in ws else ws
    text = []       # (functions that touch are in one section, as in a real program)
    for start, words in sorted(funcs):
        code = b''.join(w.to_bytes(4, 'big') for w in words)
        if text and text[-1].end == start:
            code = text[-1].data + code
            start = text.pop().addr
        text.append(Section('text', len(text), 0, start, code))
    g.dol = types.SimpleNamespace(read32=mem.get, words_at=words_at, sections=text, text=text, data=[])
    return g


def made_up(seed, n):
    """n words of made-up code, none of them a call."""
    out = []
    while len(out) < n:
        seed = (seed * 1103515245 + 12345) & 0xFFFFFFFF
        if seed >> 26 != 18:
            out.append(seed)
    return out


# Made-up functions in EXACT's place: two that differ in one word, one with calls and an address,
# one in two builds, a long one and a long one the analysis may have split (EXACT_SPLIT)
TO = made_up(1, 4)
FROM = TO[:1] + [TO[1] ^ 4] + TO[2:]
CALLS = made_up(2, 15)
CALLS[4], CALLS[8] = CALL | 0x120, CALL | 0x03FFF000
CALLS[10] = 0x3C80800A
BUILDS = (made_up(3, 53), made_up(4, 49))
LONG = made_up(5, 137)
SPLIT = made_up(6, 125)
MADE_UP = {
    'DSPCheckMailToDSP': (CodeShape.of(TO),),
    'DSPCheckMailFromDSP': (CodeShape.of(FROM),),
    'ARGetDMAStatus': (CodeShape.of(CALLS, '4c 8c 10h'),),
    'GXEndDisplayList': tuple(CodeShape.of(b, '1h') for b in BUILDS),
    'XDFifoWrapCheck': (CodeShape.of(LONG),),
    'OSGetResetSwitchState': (CodeShape.of(SPLIT),),
}


class DeadWordsTest(unittest.TestCase):
    def test_named_without_the_word_nothing_runs(self):
        funcs = [(0x80001000, [1, 2, 0x48000100, 0x4E800020]),    # b away; blr
                 (0x80002000, [3, 4, 0x4C000064, 0x60000000]),    # rfi; nop
                 (0x80003000, [5, 6, 7, 0x4E800020])]             # a return of its own
        pack = {sdk_libs.sdk_find.code_hash(w[:-1]): n for n, (_, w) in zip('ABC', funcs)}
        g = fake_game(funcs)
        g.words = dict(funcs).get
        g.key_count = lambda k: 0
        self.assertEqual(sdk_libs._without_dead_word(g, pack, set()), {0x80001000: 'A', 0x80002000: 'B'})
        self.assertEqual(sdk_libs._without_dead_word(g, pack, {'A', 'B'}), {})

    def test_exact_length_without_the_word_nothing_runs(self):
        body = made_up(7, 5) + [0x48000100]
        real, sdk_libs.EXACT = sdk_libs.EXACT, {'OSReport': (CodeShape.of(body),)}
        try:
            self.assertEqual(sdk_libs._exact(fake_game([(0x80001000, body + [0x4E800020])]), set()), {0x80001000: 'OSReport'})
            self.assertEqual(sdk_libs._exact(fake_game([(0x80001000, body + [9])]), set()), {})
        finally:
            sdk_libs.EXACT = real


class ExactTest(unittest.TestCase):
    def setUp(self):
        patched = mock.patch.object(sdk_libs, 'EXACT', MADE_UP)
        patched.start()
        self.addCleanup(patched.stop)

    def named(self, *funcs, have=()):
        return sdk_libs._exact(fake_game(funcs), set(have))

    def test_named(self):
        # two functions side by side that differ in one word: each by its own name
        self.assertEqual(self.named((0x80335FC8, TO), (0x80335FD8, FROM), (0x80335FE8, [0x60000000, 0x4E800020])),
                         {0x80335FC8: 'DSPCheckMailToDSP', 0x80335FD8: 'DSPCheckMailFromDSP'})

    def test_twice_left_out(self):
        # a code the game has twice names neither copy
        self.assertEqual(self.named((0x80001000, TO), (0x80002000, TO), (0x80003000, FROM)), {0x80003000: 'DSPCheckMailFromDSP'})

    def test_longer_function_not_named(self):
        # the same first instructions in a longer function aren't the function
        self.assertEqual(self.named((0x80001000, TO + [0x60000000])), {})

    def test_hash_name_kept(self):
        # a name the reference pack already gave stays where the pack put it
        self.assertEqual(self.named((0x80001000, TO), have=['DSPCheckMailToDSP']), {})

    def test_varying_words(self):
        # its calls match any bl, and the address half any low half
        self.assertEqual(self.named((0x80040020, CALLS)), {0x80040020: 'ARGetDMAStatus'})
        for i, w, name in ((4, CALL | 0x4000, True), (4, 0x60000000, False), (10, 0x3C801234, True), (10, 0x3CA0800A, False),
                           (0, CALLS[0] ^ 1, False)):
            code = list(CALLS)
            code[i] = w
            self.assertEqual(self.named((0x80040020, code)), {0x80040020: 'ARGetDMAStatus'} if name else {}, (i, hex(w)))

    def test_any_build(self):
        for build in BUILDS:
            self.assertEqual(self.named((0x801F9EC0, build)), {0x801F9EC0: 'GXEndDisplayList'})
        # one build's start with the other's end is neither
        self.assertEqual(self.named((0x801F9EC0, BUILDS[0][:45] + BUILDS[1][45:])), {})

    def test_split_named(self):
        # OSGetResetSwitchState (EXACT_SPLIT): Rogue Leader's, split after 25 of its 125 words
        self.assertEqual(self.named((0x8002CD64, SPLIT[:25]), (0x8002CD64 + 100, SPLIT[25:])),
                         {0x8002CD64: 'OSGetResetSwitchState'})

    def test_split_needs_its_name_listed(self):
        # another name's code split that early stays unnamed; from half its length on it is named
        for n in (25, 40, 67):
            self.assertEqual(self.named((0x802AAD5C, LONG[:n]), (0x802AAD5C + 4 * n, LONG[n:])), {}, n)
        self.assertEqual(self.named((0x802AAD5C, LONG[:68]), (0x802AAD5C + 272, LONG[68:])), {0x802AAD5C: 'XDFifoWrapCheck'})


class ExactTableTest(unittest.TestCase):
    """The table itself: every build is a usable shape, and no two are the same."""

    def test_shapes(self):
        seen = {}
        for name, builds in sdk_libs.EXACT.items():
            self.assertTrue(builds, name)
            for s in builds:
                self.assertRegex(s.digest, '^[0-9a-f]{32}$', name)
                varying = runs(s.vary)
                self.assertTrue(not varying or varying[-1][1] < s.words, name)
                self.assertNotIn(s.digest, seen, name)
                seen[s.digest] = name
        self.assertLessEqual(set(sdk_libs.EXACT_SPLIT), set(sdk_libs.EXACT))


class CodeGame:
    """Functions whose code is given word by word: [(start, [words])], with words() and pos()."""

    def __init__(self, funcs):
        self.code = dict(funcs)

    def words(self, start):
        return self.code[start]

    @property
    def funcs(self):
        # (as sdk_find.Game's: one {'start', 'end'} per function, in address order)
        return [{'start': a, 'end': a + 4 * len(self.code[a])} for a in sorted(self.code)]

    def pos(self, start):
        return sorted(self.code).index(start) if start in self.code else None   # (functions added later too)


class ByCallsTest(unittest.TestCase):
    """Small functions named by their place in a named caller's call sequence (_by_calls)."""

    def game(self):
        # (made-up addresses; the shapes of OSInterrupt.c's and ar.c's call sequences)
        dis, en, res, load, gettime = 0x1000, 0x1100, 0x1200, 0x1300, 0x1400
        odi, ori, setmask, archeck = 0x1500, 0x1600, 0x1700, 0x1900
        disp, mask, unm, arinit = 0x2000, 0x2100, 0x2200, 0x2300
        funcs = [(a, [0x4E800020]) for a in (dis, en, res, load, gettime, odi, ori, setmask, archeck)]
        funcs += [
            (disp, [bl(disp, load), bl(disp + 4, gettime), bl(disp + 8, dis), 0x4E800021,
                    bl(disp + 16, en), bl(disp + 20, res), bl(disp + 24, load)]),
            (mask, [bl(mask, odi), bl(mask + 4, setmask), bl(mask + 8, ori)]),
            (unm, [bl(unm, odi), bl(unm + 4, setmask), bl(unm + 8, ori)]),
            (arinit, [bl(arinit, odi), bl(arinit + 4, unm), bl(arinit + 8, archeck), bl(arinit + 12, ori)]),
        ]
        names = {res: '__OSReschedule', load: 'OSLoadContext', gettime: 'OSGetTime', odi: 'OSDisableInterrupts',
                 ori: 'OSRestoreInterrupts', disp: '__OSDispatchInterrupt', mask: '__OSMaskInterrupts',
                 unm: '__OSUnmaskInterrupts', arinit: 'ARInit'}
        return CodeGame(funcs), names

    def test_named(self):
        g, names = self.game()
        self.assertEqual(sdk_libs._by_calls(g, names),
                         {0x1000: 'OSDisableScheduler', 0x1100: 'OSEnableScheduler',
                          0x1700: '__OSSetInterruptMask', 0x1900: '__ARChecksize'})

    def test_named_already_kept(self):
        # a name the hash gave stays: nothing is named twice
        g, names = self.game()
        names[0x1000] = 'OSDisableScheduler'
        self.assertNotIn(0x1000, sdk_libs._by_calls(g, names))

    def test_masks_disagree(self):
        # the two mask functions calling different functions in the middle: neither is named
        g, names = self.game()
        g.code[0x2200] = [bl(0x2200, 0x1500), bl(0x2204, 0x1400), bl(0x2208, 0x1600)]
        self.assertNotIn('__OSSetInterruptMask', sdk_libs._by_calls(g, names).values())

    def test_dsp_add_task(self):
        # DSPAddTask: the one function whose calls start OSDisableInterrupts, __DSP_insert_task,
        # OSRestoreInterrupts (TTYD's, whose AX library the pack doesn't name)
        g, names = self.game()
        ins, add, other = 0x3000, 0x3100, 0x3200
        g.code[ins] = [0x4E800020]
        g.code[add] = [bl(add, 0x1500), bl(add + 4, ins), bl(add + 8, 0x1600), bl(add + 12, 0x1000)]
        g.code[other] = [bl(other, 0x1500), bl(other + 4, 0x1600)]
        names[ins] = '__DSP_insert_task'
        self.assertEqual(sdk_libs._by_calls(g, names).get(add), 'DSPAddTask')
        # two such functions: neither
        g.code[other] = [bl(other, 0x1500), bl(other + 4, ins), bl(other + 8, 0x1600)]
        self.assertNotIn('DSPAddTask', sdk_libs._by_calls(g, names).values())

    def test_os_fatal(self):
        # OSFatal: the one function calling both __OSStopAudioSystem and OSSwitchFiber
        g, names = self.game()
        stop, fib, fatal, reset = 0x3400, 0x3500, 0x3600, 0x3700
        g.code[stop] = [0x4E800020]
        g.code[fib] = [0x4E800020]
        g.code[fatal] = [bl(fatal, 0x1500), bl(fatal + 4, stop), bl(fatal + 8, fib)]
        g.code[reset] = [bl(reset, stop)]   # (a reset stops the sound too, but switches no fiber)
        names[stop], names[fib] = '__OSStopAudioSystem', 'OSSwitchFiber'
        self.assertEqual(sdk_libs._by_calls(g, names).get(fatal), 'OSFatal')
        self.assertNotIn(reset, sdk_libs._by_calls(g, names))


class LibraryNameTest(unittest.TestCase):
    def test_names(self):
        self.assertEqual(sdk_libs.library_name('GXBegin'), 'GXBegin')
        self.assertEqual(sdk_libs.library_name('__OSReschedule'), '__OSReschedule')
        # a C++ method that only starts like a library function: not one
        self.assertIsNone(sdk_libs.library_name('GXSetTevSwapModeTable__Q34nw4r3g3d'))
        # a C++ free function (JAudio's DSPInit2): its name without the argument list
        self.assertEqual(sdk_libs.library_name('DSPInit2__FP16STRUCT_DSP_TASK2'), 'DSPInit2')
        self.assertEqual(sdk_libs.library_name('Dsp_Running_Start__Fv'), 'Dsp_Running_Start')
        # the debugger libraries, and their static handler named without a prefix
        self.assertEqual(sdk_libs.library_name('TRKInitializeTarget'), 'TRKInitializeTarget')
        self.assertEqual(sdk_libs.library_name('DbgHandler'), 'DbgHandler')
        self.assertIsNone(sdk_libs.library_name('main'))



class PeTokenTest(unittest.TestCase):
    """GXReadDrawSync named by its code and the small-data word it reads (_pe_token)."""
    # the reader of a register base kept in small data (lwz r3,d(r13); lhz r3,14(r3); blr), and a
    # made-up stand-in for GXInit that puts the PE's base there (lis r7; addi r9,r7,0x1000; stw r9,d(r13))
    READ = [0x806D8420, 0xA063000E, 0x4E800020]
    INIT = [0x3CE0CC00, 0x39271000, 0x912D8420, 0x4E800020]

    def game(self, funcs):
        g = fake_game(funcs)
        code = dict(funcs)
        g.words = lambda start: code[start]
        return g

    def test_named(self):
        g = self.game([(0x8031C720, self.READ), (0x80319D50, self.INIT)])
        self.assertEqual(sdk_libs._pe_token(g, set()), {0x8031C720: 'GXReadDrawSync'})

    def test_other_register_base_not_named(self):
        # the same reader of another word (the CP's base, +0x0000: lis alone) is not it
        init = list(self.INIT)
        init[1] = 0x39270000   # (addi r9,r7,0: not the PE's 0x1000)
        g = self.game([(0x8031C720, self.READ), (0x80319D50, init)])
        self.assertEqual(sdk_libs._pe_token(g, set()), {})

    def test_named_already_kept(self):
        g = self.game([(0x8031C720, self.READ), (0x80319D50, self.INIT)])
        self.assertEqual(sdk_libs._pe_token(g, {'GXReadDrawSync'}), {})

    def test_two_left_out(self):
        g = self.game([(0x8031C720, self.READ), (0x8031C800, self.READ), (0x80319D50, self.INIT)])
        self.assertEqual(sdk_libs._pe_token(g, set()), {})




class BreakPointTest(unittest.TestCase):
    """GXEnableBreakPt / GXDisableBreakPt named by what they do (_breakpoints): made-up functions
    that do it."""
    DIS_INTS = 0x801824A4
    LWZ, STW, STH = 32, 36, 44
    MR_R9_R3, BLR = 0x7C691B78, 0x4E800020
    # interrupts off; the argument (r3, kept in r9) to the CP's 0x3C and 0x3E, and to a small-data word
    ENABLE = (0x801A17E8, [MR_R9_R3, bl(0x801A17EC, DIS_INTS), op(LWZ, 5, -0x7F00, 13), op(STH, 9, 0x3C, 5),
                           0x5520843E, op(STH, 0, 0x3E, 5), op(STW, 9, -0x7EFC, 13), BLR])
    # interrupts off; the CP's control register, and 0 to the same small-data word
    DISABLE = (0x801A1874, [bl(0x801A1874, DIS_INTS), op(LWZ, 5, -0x7F00, 13), 0x39000000, op(STH, 8, 2, 5),
                            op(STW, 8, -0x7EFC, 13), BLR])

    def game(self, funcs):
        g = fake_game(funcs)
        code = dict(funcs)
        g.words = lambda start: code[start]
        return g

    def test_named(self):
        g = self.game([self.ENABLE, self.DISABLE])
        self.assertEqual(sdk_libs._breakpoints(g, {self.DIS_INTS: 'OSDisableInterrupts'}),
                         {0x801A17E8: 'GXEnableBreakPt', 0x801A1874: 'GXDisableBreakPt'})

    def test_needs_interrupts_off(self):
        # without OSDisableInterrupts named, nothing is
        g = self.game([self.ENABLE, self.DISABLE])
        self.assertEqual(sdk_libs._breakpoints(g, {}), {})

    def test_other_word_not_disable(self):
        # a function that stores to another small-data word is not the disable
        words = list(self.DISABLE[1])
        words[4] = op(self.STW, 8, -0x7EF8, 13)
        g = self.game([self.ENABLE, (self.DISABLE[0], words)])
        self.assertEqual(sdk_libs._breakpoints(g, {self.DIS_INTS: 'OSDisableInterrupts'}),
                         {0x801A17E8: 'GXEnableBreakPt'})




class SetGPFifoTest(unittest.TestCase):
    """GXSetGPFifo named by what it does (_set_gp_fifo): a made-up function in its pattern."""
    START, DIS_INTS = 0x800C7810, 0x800AE37C

    def code(self, keep=True, regs=range(32, 60, 2)):
        ws = [0x7C0802A6, 0x7C7E1B78]                            # mflr r0; mr r30,r3
        ws.append(0x48000001 | ((self.DIS_INTS - (self.START + 8)) & 0x03FFFFFC))   # bl OSDisableInterrupts
        ws.append(op(36, 30, -0x505C if keep else -0x5058, 13))   # stw r30,GPFifo(r13)
        for r in regs:
            ws += [op(32, 3, -0x5084, 13), op(44, 0, r, 3)]   # lwz r3,__cpReg; sth r0,reg(r3)
        ws += [op(32, 3, -0x5060, 13), op(32, 0, -0x505C, 13), 0x7C030040]   # lwz r3,CPUFifo; lwz r0,GPFifo; cmplw
        ws += [0x60000000] * 30 + [0x4E800020]   # (padding to the real one's length)
        return ws

    def game(self, words):
        g = fake_game([(self.START, words)])
        g.words = lambda start: words
        return g

    def test_named(self):
        self.assertEqual(sdk_libs._set_gp_fifo(self.game(self.code()), {self.DIS_INTS: 'OSDisableInterrupts'}),
                         {self.START: 'GXSetGPFifo'})

    def test_needs_all_registers(self):
        g = self.game(self.code(regs=range(32, 58, 2)))   # (0x3A missing)
        self.assertEqual(sdk_libs._set_gp_fifo(g, {self.DIS_INTS: 'OSDisableInterrupts'}), {})

    def test_needs_the_compare_with_its_word(self):
        g = self.game(self.code(keep=False))   # (keeps the argument in another word than it compares)
        self.assertEqual(sdk_libs._set_gp_fifo(g, {self.DIS_INTS: 'OSDisableInterrupts'}), {})



if __name__ == '__main__':
    unittest.main()
