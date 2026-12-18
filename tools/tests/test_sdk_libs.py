# SPDX-License-Identifier: GPL-2.0-or-later
"""tools/sdk_libs.py: library functions named by their exact code (EXACT), for the ones whose
masked code ("same code") another library function shares, and by their place in a named
caller's calls (_by_calls)."""
import os
import sys
import types
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import sdk_libs   # noqa: E402


def fake_game(funcs):
    """An object like sdk_find.Game with the functions' code: [(start, [words])]."""
    mem = {}
    for start, words in funcs:
        for i, w in enumerate(words):
            mem[start + 4 * i] = w
    g = types.SimpleNamespace()
    g.funcs = [{'start': s, 'end': s + 4 * len(w)} for s, w in funcs]
    g.dol = types.SimpleNamespace(read32=lambda a: mem[a])
    return g


TO = list(sdk_libs.EXACT['DSPCheckMailToDSP'])
FROM = list(sdk_libs.EXACT['DSPCheckMailFromDSP'])


class ExactTest(unittest.TestCase):
    def test_dsp_mail_checks_named(self):
        # (Melee's: the two checks right before DSPReadMailFromDSP)
        g = fake_game([(0x80335FC8, TO), (0x80335FD8, FROM), (0x80335FE8, [0x3C60CC00, 0x4E800020])])
        self.assertEqual(sdk_libs._exact(g, set()),
                         {0x80335FC8: 'DSPCheckMailToDSP', 0x80335FD8: 'DSPCheckMailFromDSP'})

    def test_twice_left_out(self):
        # a code the game has twice names neither copy
        g = fake_game([(0x80001000, TO), (0x80002000, TO), (0x80003000, FROM)])
        self.assertEqual(sdk_libs._exact(g, set()), {0x80003000: 'DSPCheckMailFromDSP'})

    def test_longer_function_not_named(self):
        # the same first instructions in a longer function aren't the check
        g = fake_game([(0x80001000, TO + [0x60000000])])
        self.assertEqual(sdk_libs._exact(g, set()), {})

    def test_hash_name_kept(self):
        # a name the hash already gave stays where the hash put it
        g = fake_game([(0x80001000, TO)])
        self.assertEqual(sdk_libs._exact(g, {'DSPCheckMailToDSP'}), {})

    def test_any_call(self):
        # ARGetDMAStatus: its calls (None in EXACT) match any bl
        code = [0x48000001 if w is None else w for w in sdk_libs.EXACT['ARGetDMAStatus']]
        self.assertEqual(sdk_libs._exact(fake_game([(0x80040020, code)]), set()), {0x80040020: 'ARGetDMAStatus'})
        code[4] = 0x60000000   # (no call there: not it)
        self.assertEqual(sdk_libs._exact(fake_game([(0x80040020, code)]), set()), {})

    def test_masked_word(self):
        # DSPInit2 (Animal Crossing's): the panic message's halves masked
        code = [0x48000001 if w is None else (w[0] | 0x1234) if isinstance(w, tuple) else w
                for w in sdk_libs.EXACT['DSPInit2'][0]]
        self.assertEqual(sdk_libs._exact(fake_game([(0x8002CC00, code)]), set()), {0x8002CC00: 'DSPInit2'})
        code[30] = 0x38800166   # (another line number: not it)
        self.assertEqual(sdk_libs._exact(fake_game([(0x8002CC00, code)]), set()), {})

    def test_either_build(self):
        # AIGetDMAStartAddr in its GameCube SDK build (Chibi-Robo's) or its RVL SDK build (Brawl's)
        gc, rvl = sdk_libs.EXACT['AIGetDMAStartAddr']
        self.assertEqual(sdk_libs._exact(fake_game([(0x801747F0, list(gc))]), set()), {0x801747F0: 'AIGetDMAStartAddr'})
        self.assertEqual(sdk_libs._exact(fake_game([(0x801F6000, list(rvl))]), set()), {0x801F6000: 'AIGetDMAStartAddr'})

    def test_efb_accessors(self):
        # Enter the Matrix's four (GMXE70 80304F9C-80305028), side by side: each named, none mistaken
        # for the next though they share their first five words; the GXPeekARGB the hash named stays
        names = ('GXPeekARGB', 'GXPokeARGB', 'GXPeekZ', 'GXPokeZ')
        funcs, at = [], 0x80304F9C
        for n in names:
            funcs.append((at, list(sdk_libs.EXACT[n])))
            at += 4 * len(sdk_libs.EXACT[n])
        g = fake_game(funcs)
        self.assertEqual(sdk_libs._exact(g, set()), {a: n for (a, _), n in zip(funcs, names)})
        self.assertEqual(sdk_libs._exact(g, {'GXPeekARGB'}), {a: n for (a, _), n in zip(funcs[1:], names[1:])})

    @staticmethod
    def concrete(code):
        """EXACT's code as one game's words (any bl for None, a masked word's value)."""
        return [0x48000001 if w is None else w[0] if isinstance(w, tuple) else w for w in code]

    def test_split_named(self):
        # OSGetResetSwitchState (EXACT_SPLIT): Rogue Leader's, split after 25 of its 125 words
        code = self.concrete(sdk_libs.EXACT['OSGetResetSwitchState'])
        g = fake_game([(0x8002CD64, code[:25]), (0x8002CD64 + 100, code[25:])])
        self.assertEqual(sdk_libs._exact(g, set()), {0x8002CD64: 'OSGetResetSwitchState'})

    def test_split_needs_its_name_listed(self):
        # another name's code split that early stays unnamed (Pokemon XD's FIFO check, 137 words)
        code = self.concrete(sdk_libs.EXACT['XDFifoWrapCheck'])
        g = fake_game([(0x802AAD5C, code[:25]), (0x802AAD5C + 100, code[25:])])
        self.assertEqual(sdk_libs._exact(g, set()), {})
        g = fake_game([(0x802AAD5C, code)])
        self.assertEqual(sdk_libs._exact(g, set()), {0x802AAD5C: 'XDFifoWrapCheck'})

    # GXEndDisplayList's three GameCube builds, the games' own words
    EDL_GLME01 = [  # Luigi's Mansion 801F9EC0 (the first SDK's: 32-byte frame, dirty check)
        0x7C0802A6, 0x3C80804D, 0x90010004, 0x9421FFE0, 0x93E1001C, 0x3BE4CBF0, 0x93C10018, 0x93A10014, 0x93810010,
        0x806DFFC0, 0x800304F0, 0x28000000, 0x41820008, 0x4BFFAFCD, 0x808D1870, 0x7FE3FB78, 0x80040014, 0x541E37FE,
        0x4BFF8F91, 0x806D18B8, 0x4BFF8CE1, 0x806DFFC0, 0x880304ED, 0x28000000, 0x41820034, 0x4BFE3BED, 0x808DFFC0,
        0x7C7D1B78, 0x38A004F4, 0x83840008, 0x38640000, 0x389F0024, 0x4BE094D5, 0x808DFFC0, 0x7FA3EB78, 0x93840008,
        0x4BFE3BE9, 0x806DFFC0, 0x38000000, 0x281E0000, 0x980304EC, 0x4082000C, 0x807F001C, 0x48000008, 0x38600000,
        0x80010024, 0x83E1001C, 0x83C10018, 0x7C0803A6, 0x83A10014, 0x83810010, 0x38210020, 0x4E800020]
    EDL_GSAE01 = [  # Star Fox Adventures 8025D568 (24-byte frame, other __GXData field offsets)
        0x7C0802A6, 0x3C80803B, 0x90010004, 0x9421FFE8, 0x93E10014, 0x3BE4F920, 0x93C10010, 0x93A1000C, 0x93810008,
        0x806D93D0, 0x800304F4, 0x28000000, 0x41820008, 0x4BFFB9C5, 0x808DAEE8, 0x7FE3FB78, 0x80040014, 0x541E37FE,
        0x4BFF943D, 0x806DAF30, 0x4BFF918D, 0x806D93D0, 0x880304F1, 0x28000000, 0x41820034, 0x4BFE68A9, 0x808D93D0,
        0x7C7D1B78, 0x38A004F8, 0x83840008, 0x38640000, 0x389F0024, 0x4BDA5EAD, 0x808D93D0, 0x7FA3EB78, 0x93840008,
        0x4BFE68A5, 0x806D93D0, 0x38000000, 0x281E0000, 0x980304F0, 0x4082000C, 0x807F001C, 0x48000008, 0x38600000,
        0x8001001C, 0x83E10014, 0x83C10010, 0x83A1000C, 0x83810008, 0x38210018, 0x7C0803A6, 0x4E800020]
    EDL_G8ME01 = [  # Thousand-Year Door 802B9EDC (24-byte frame, GXFlush first, __GXData from r2)
        0x7C0802A6, 0x3C608041, 0x90010004, 0x9421FFE8, 0x93E10014, 0x3BE34678, 0x93C10010, 0x93A1000C, 0x93810008,
        0x4BFFB255, 0x808D2470, 0x7FE3FB78, 0x80040014, 0x541E37FE, 0x4BFF9939, 0x806D24D0, 0x4BFF965D, 0x80621F98,
        0x880305A9, 0x28000000, 0x41820034, 0x4BFDFBA5, 0x80821F98, 0x7C7D1B78, 0x38A005B0, 0x83840008, 0x38640000,
        0x389F0024, 0x4BD4B251, 0x80821F98, 0x7FA3EB78, 0x93840008, 0x4BFDFBA1, 0x80621F98, 0x38000000, 0x281E0000,
        0x980305A8, 0x4082000C, 0x807F001C, 0x48000008, 0x38600000, 0x8001001C, 0x83E10014, 0x83C10010, 0x83A1000C,
        0x83810008, 0x38210018, 0x7C0803A6, 0x4E800020]

    def test_end_display_list_builds(self):
        # each build's real code is named; the 24-byte frame's epilogue with the 32-byte frame isn't
        for start, code in ((0x801F9EC0, self.EDL_GLME01), (0x8025D568, self.EDL_GSAE01), (0x802B9EDC, self.EDL_G8ME01)):
            self.assertEqual(sdk_libs._exact(fake_game([(start, list(code))]), set()), {start: 'GXEndDisplayList'})
        mixed = self.EDL_GLME01[:45] + self.EDL_GSAE01[45:]
        self.assertEqual(sdk_libs._exact(fake_game([(0x801F9EC0, mixed)]), set()), {})
        # (TTYD's with its GXFlush call gone: not it)
        code = list(self.EDL_G8ME01)
        code[9] = 0x60000000
        self.assertEqual(sdk_libs._exact(fake_game([(0x802B9EDC, code)]), set()), {})


def bl(frm, to):
    """The bl instruction at frm that calls to."""
    return 0x48000001 | ((to - frm) & 0x03FFFFFC)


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
    # Xenoblade Chronicles': "lwz r3,-18512(r13); lhz r3,14(r3); blr", and GXInit's stores
    # of the register bases (lis r4,0xCC00 ... addi r3,r4,0x1000; stw r3,-18512(r13))
    READ = [0x806DB7B0, 0xA063000E, 0x4E800020]
    INIT = [0x3C80CC00, 0x908DB7AC, 0x38A43000, 0x38641000, 0x38044000, 0x90ADB7A8, 0x906DB7B0, 0x4E800020]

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
        init[3] = 0x38640000   # (addi r3,r4,0: not the PE's 0x1000)
        g = self.game([(0x8031C720, self.READ), (0x80319D50, init)])
        self.assertEqual(sdk_libs._pe_token(g, set()), {})

    def test_named_already_kept(self):
        g = self.game([(0x8031C720, self.READ), (0x80319D50, self.INIT)])
        self.assertEqual(sdk_libs._pe_token(g, {'GXReadDrawSync'}), {})

    def test_two_left_out(self):
        g = self.game([(0x8031C720, self.READ), (0x8031C800, self.READ), (0x80319D50, self.INIT)])
        self.assertEqual(sdk_libs._pe_token(g, set()), {})




class BreakPointTest(unittest.TestCase):
    """GXEnableBreakPt / GXDisableBreakPt named by what they do (_breakpoints): Call of Duty's."""
    DIS_INTS = 0x801824A4
    ENABLE = (0x801A17E8, [0x7C0802A6, 0x90010004, 0x9421FFE8, 0x93E10014, 0x93C10010, 0x7C7E1B78, 0x4BFE0CA5,
                           0x7C7F1B78, 0x48000131, 0x806DAA8C, 0x57C084BE, 0xB3C3003C, 0x38600001, 0x808DAA8C,
                           0xB004003E, 0x808DBF00, 0x80040008, 0x50600FBC, 0x90040008, 0x80040008, 0x50602EB4,
                           0x90040008, 0x80040008, 0x806DAA8C, 0xB0030002, 0x93CDAA64, 0x480000C5, 0x7FE3FB78,
                           0x4BFE0C75, 0x8001001C, 0x83E10014, 0x83C10010, 0x38210018, 0x7C0803A6, 0x4E800020])
    DISABLE = (0x801A1874, [0x7C0802A6, 0x90010004, 0x9421FFF8, 0x4BFE0C25, 0x808DBF00, 0x38A00000, 0x80040008,
                            0x50A00FBC, 0x90040008, 0x80040008, 0x50A02EB4, 0x90040008, 0x80040008, 0x808DAA8C,
                            0xB0040002, 0x90ADAA64, 0x4BFE0C19, 0x8001000C, 0x38210008, 0x7C0803A6, 0x4E800020])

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
        words[15] = 0x90ADAA68   # (stw r5,-21912(r13))
        g = self.game([self.ENABLE, (self.DISABLE[0], words)])
        self.assertEqual(sdk_libs._breakpoints(g, {self.DIS_INTS: 'OSDisableInterrupts'}),
                         {0x801A17E8: 'GXEnableBreakPt'})




class SetGPFifoTest(unittest.TestCase):
    """GXSetGPFifo named by what it does (_set_gp_fifo): a made-up function in its pattern."""
    START, DIS_INTS = 0x800C7810, 0x800AE37C

    def code(self, keep=True, regs=range(32, 60, 2)):
        ws = [0x7C0802A6, 0x7C7E1B78]                            # mflr r0; mr r30,r3
        ws.append(0x48000001 | ((self.DIS_INTS - (self.START + 8)) & 0x03FFFFFC))   # bl OSDisableInterrupts
        ws.append(0x93CDAFA4 if keep else 0x93CDAFA8)              # stw r30,GPFifo(r13)
        for r in regs:
            ws += [0x806DAF7C, 0xB0030000 | r]                     # lwz r3,__cpReg; sth r0,reg(r3)
        ws += [0x806DAFA0, 0x800DAFA4, 0x7C030040]                 # lwz r3,CPUFifo; lwz r0,GPFifo; cmplw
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
