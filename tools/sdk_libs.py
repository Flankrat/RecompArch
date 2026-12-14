"""Names a game's Nintendo SDK library functions (GX, AX, DSP, DVD, CARD, OS, ...) by their code.

  python tools/sdk_libs.py find <main.dol> <functions.json> [--out <file>]
  python tools/sdk_libs.py make --hub <hub games folder> [--hub <another>] --ref <label>=<game ID>=<symbols file> ...
  python tools/sdk_libs.py --help

Part of the experimental fully native mode (docs/fully-native.md): the graphics and audio
libraries become native calls, and for that each game's copy of them has to be found. The
runtime's own overrides (OS, VI, PAD, WPAD: tools/sdk_find.py, game_addrs.txt) need only a few
names; this names the whole libraries.

The reference pack, tools/data/sdk_lib_refs.json, holds for every library function of the
reference games a hash of its instructions with what differs between games masked out
(tools/sdk_find.py code_hash, the same as the SDK finder's "same code"), with its name, and
nothing of any game's code. "find" names each function of a game whose hash matches exactly one
reference name and no other of the game's functions (a tiny function whose code many share stays
unnamed). The build writes the result for every release (tools/build_generated.py:
out/<ID>/sdk_libs.txt, "ADDRESS NAME" lines; tools/coverage.py counts them).

"make" (the developer's step) builds the pack from reference games installed in a hub and their
decompilations' symbols (decomp-toolkit symbols.txt, or RecompArch's compact recipe symbols):
each reference's main.dol is analysed with its symbols' function starts as seeds (so its
boundaries are the decompilation's), and its library functions hashed. A hash two references
give different names is left out. References of Dec 10 2026: Melee GALE01 (doldecomp/melee),
Super Mario Sunshine GMSE01 (doldecomp/sms, CC0), Pikmin GPIE01 (doldecomp/pikmin, CC0), Skyward
Sword SOUE01 (zeldaret/ss, CC0), Brawl RSBE01 (recipes/wii/brawl/symbols, doldecomp/brawl,
CC0), Wind Waker GZLE01 (zeldaret/tww, CC0), Twilight Princess GZ2E01 (zeldaret/tp, CC0) and
Pikmin 2 GPVE01 (projectPiki/pikmin2, CC0), the last three from main.dol files copied out of
discs (a second --hub). Wii games get 131-205 GX functions each, most GameCube games 121-158; a
few third-party games stay at 48-88.
"""
import argparse
import json
import os
import re
import subprocess
import sys

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
import sdk_find   # noqa: E402

PACK = os.path.join(TOOLS, 'data', 'sdk_lib_refs.json')
# the libraries named (prefixes of their functions' names; '__' ones are their internal functions)
PREFIXES = ('GX', '__GX', 'AX', '__AX', 'AR', 'ARQ', 'DSP', '__DSP', 'Dsp', '__Dsp', 'DVD', '__DVD', 'CARD', '__CARD', 'AI', '__AI',
            'OS', '__OS', 'VI', '__VI', 'PAD', '__PAD', 'SI', '__SI', 'EXI', '__EXI',
            # (Wii controllers; the debugger link, DB/DBG/Odemu, which touches the EXI hardware too)
            'WPAD', '__WPAD', 'KPAD', 'DB', 'DBG', '__DB', 'Odemu',
            # (the debugger link's other halves: AmcExi2's EXI channel 2 code and the HIO
            # library, both with interrupt handlers on the PI's debug interrupt)
            'Amc', 'HIO', '__HIO',
            # (and CodeWarrior's debug kernel, MetroTRK, linked into many retail games unused)
            'TRK', '__TRK', 'InitMetroTRK', 'EnableMetroTRK')
# static functions of those libraries the decompilations name without a library prefix
EXTRA_NAMES = ('DbgHandler',)
DTK = re.compile(r'^(\S+) = \.(init|text):0x([0-9A-Fa-f]+); // type:function')
COMPACT = re.compile(r'^([0-9A-Fa-f]{8}) [0-9A-Fa-f]+ (\S+)')


def library_name(n):
    """The name of an SDK library function (a C name with one of the prefixes), else None. Not a
    C++ method that only starts like one (nw4r's GXSetTevSwapModeTable__Q34nw4r...), but a C++
    free function's name without its mangled argument list: JAudio's own DSP functions
    (DSPInit2__FP16STRUCT_DSP_TASK2 is DSPInit2)."""
    if n in EXTRA_NAMES:
        return n
    lead = len(n) - len(n.lstrip('_'))
    base, sep, rest = n[lead:].partition('__')
    if sep and rest.startswith('F'):
        n = n[:lead] + base
    elif sep:
        return None
    return n if n.startswith(PREFIXES) else None


def read_symbols(path):
    """{address: name} of the library functions in a symbols file (either format)."""
    out = {}
    for line in open(path, encoding='utf-8', errors='replace'):
        m = DTK.match(line)
        if m:
            a, n = int(m[3], 16), m[1]
        else:
            m = COMPACT.match(line)
            if not m:
                continue
            a, n = int(m[1], 16), m[2]
        if library_name(n):
            out[a] = library_name(n)
    return out


def load_pack(path=PACK):
    """{hash: name} of the reference pack ({} when there is none)."""
    if not os.path.exists(path):
        return {}
    return json.load(open(path))['functions']


def find(dol, funcs_json, pack=None):
    """{address: name} of the game's library functions found by their code."""
    pack = load_pack() if pack is None else pack
    if not pack:
        return {}
    g = sdk_find.Game('game', dol, funcs_json)
    out = {}
    for f in g.funcs:
        k = g.key(f['start'])
        if k in pack and g.key_count(k) == 1:
            out[f['start']] = pack[k]
    out.update(_exact(g, set(out.values())))
    out.update(_pe_token(g, set(out.values())))
    out.update(_breakpoints(g, out))
    out.update(_set_gp_fifo(g, out))
    out.update(_by_calls(g, out))
    return out


def _bl_targets(g, start):
    """The targets of a function's bl instructions, in order."""
    out = []
    for i, w in enumerate(g.words(start)):
        if w >> 26 == 18 and w & 1:   # bl (b with link)
            li = w & 0x03FFFFFC
            if li & 0x02000000:
                li -= 0x04000000
            out.append((li if w & 2 else start + 4 * i + li) & 0xFFFFFFFF)
    return out


def _by_calls(g, names):
    """{address: name} of library functions named by where their named callers call them:
    small functions whose code doesn't tell them apart (their sdata offsets differ per game)
    but whose place in a caller's call sequence is fixed in every SDK build (OSInterrupt.c,
    OSThread.c, ar.c):
      __OSDispatchInterrupt: ... OSDisableScheduler, (the handler), OSEnableScheduler,
          __OSReschedule, OSLoadContext
      __OSMaskInterrupts / __OSUnmaskInterrupts: OSDisableInterrupts, SetInterruptMask,
          OSRestoreInterrupts (SetInterruptMask is static: named __OSSetInterruptMask here, so
          the OS layer counts it as its own, tools/native_layers.py)
      ARInit: ..., __OSUnmaskInterrupts, __ARChecksize, OSRestoreInterrupts
      DSPAddTask: the one function whose calls start OSDisableInterrupts, __DSP_insert_task,
          OSRestoreInterrupts
      OSFatal: the one function that calls both __OSStopAudioSystem and OSSwitchFiber
    A target is named only when it has no name yet and the pattern holds exactly."""
    by = {n: a for a, n in names.items()}
    out = {}

    def free(t):
        return t not in names and t not in out and g.pos(t) is not None

    d = by.get('__OSDispatchInterrupt')
    if d is not None:
        seq = _bl_targets(g, d)
        r = by.get('__OSReschedule')
        if r in seq:
            i = seq.index(r)
            if i >= 2 and free(seq[i - 2]) and free(seq[i - 1]) and seq[i - 2] != seq[i - 1]:
                out[seq[i - 2]] = 'OSDisableScheduler'
                out[seq[i - 1]] = 'OSEnableScheduler'
    masks = [by.get(n) for n in ('__OSMaskInterrupts', '__OSUnmaskInterrupts')]
    if None not in masks:
        mids = set()
        for m in masks:
            seq = _bl_targets(g, m)
            if len(seq) == 3 and seq[0] == by.get('OSDisableInterrupts') and seq[2] == by.get('OSRestoreInterrupts'):
                mids.add(seq[1])
            else:
                mids.add(None)
        if len(mids) == 1 and None not in mids and free(next(iter(mids))):
            out[next(iter(mids))] = '__OSSetInterruptMask'
    # DSPAddTask (dsp.c, and JAudio's own): OSDisableInterrupts, __DSP_insert_task,
    # OSRestoreInterrupts (then __DSP_boot_task for the first task): the one function that calls
    # them so
    ins, odi, ori = by.get('__DSP_insert_task'), by.get('OSDisableInterrupts'), by.get('OSRestoreInterrupts')
    if 'DSPAddTask' not in by and None not in (ins, odi, ori):
        hits = [f['start'] for f in g.funcs if free(f['start'])
                and _bl_targets(g, f['start'])[:3] == [odi, ins, ori]]
        if len(hits) == 1:
            out[hits[0]] = 'DSPAddTask'
    # OSFatal (OSFatal.c): stops the sound (__OSStopAudioSystem) and switches to its own fiber
    # (OSSwitchFiber) to draw the error screen; no other OS function does both. Its static
    # helpers (Halt, ConfigureVideo, which sets the video clock) then count as the OS's
    # (tools/native_layers.py library_helpers): Enter the Matrix's, unnamed in its SDK build
    stop, fib = by.get('__OSStopAudioSystem'), by.get('OSSwitchFiber')
    if 'OSFatal' not in by and None not in (stop, fib):
        hits = [f['start'] for f in g.funcs if free(f['start'])
                and {stop, fib} <= set(_bl_targets(g, f['start']))]
        if len(hits) == 1:
            out[hits[0]] = 'OSFatal'
    ar = by.get('ARInit')
    if ar is not None:
        seq = _bl_targets(g, ar)
        u, rr = by.get('__OSUnmaskInterrupts'), by.get('OSRestoreInterrupts')
        if u in seq and rr in seq and seq.index(rr) == len(seq) - 1:
            i = len(seq) - 1 - seq[::-1].index(u)
            if i + 2 == len(seq) - 1 and free(seq[i + 1]):
                out[seq[i + 1]] = '__ARChecksize'
    return out


# Library functions whose masked code ("same code") is shared with another of the library's
# functions, so the hash can't tell them apart: named by their exact instructions instead,
# each only when the game has exactly one function with that code. The DSP library's mailbox
# checks differ only in the register they read (the SDK's dsp.c: 0xCC005000, the CPU's mail to
# the DSP, and 0xCC005004, the DSP's mail to the CPU), which the mask hides.
# The AI library's getters likewise: AIGetDMABytesLeft and AIGetDMALength differ only in the
# register (0xCC00503A, the blocks left; 0xCC005036, the length), both shifted to bytes
# (Brawl's, RVL SDK).
EXACT = {
    'DSPCheckMailToDSP': (0x3C60CC00, 0xA0035000, 0x54038FFE, 0x4E800020),     # (DSP_MAILBOX_IN_H >> 15)
    'DSPCheckMailFromDSP': (0x3C60CC00, 0xA0035004, 0x54038FFE, 0x4E800020),   # (DSP_MAILBOX_OUT_H >> 15)
    'AIGetDMABytesLeft': (0x3C60CC00, 0xA003503A, 0x54032B34, 0x4E800020),     # ((reg & 0x7FFF) << 5)
    'AIGetDMALength': (0x3C60CC00, 0xA0035036, 0x54032B34, 0x4E800020),
    # ((hi << 16) & mask) | (lo & 0xFFE0): too short to name by its hash (tools/native_layers.py
    # MIN_WORDS), so named by its code, in its two builds: the GameCube SDK's (base in a register,
    # mask 0x03FF0000: Chibi-Robo, TTYD, Star Fox Adventures) and the RVL SDK's (0x1FFF0000)
    # ARGetDMAStatus: (DSP control & 0x200) with interrupts off; its two calls (None: any bl)
    # differ in every game. Rogue Leader's isn't named by its hash and polls it millions of
    # times from its own page-fault handler (its ARAM paging)
    'ARGetDMAStatus': (0x7C0802A6, 0x90010004, 0x9421FFF0, 0x93E1000C, None, 0x3C80CC00, 0xA004500A,
                       0x541F05AC, None, 0x80010014, 0x7FE3FB78, 0x83E1000C, 0x38210010, 0x7C0803A6,
                       0x4E800020),
    # DSPInit2: JAudio's own DSP boot (dspdriver), the hash's name in Pikmin and Luigi's Mansion;
    # Animal Crossing's is the same code scheduled differently, which the hash misses. Its
    # panic's message is an address of the game's (lis r4 / addi r3,r2 / addi r5,r4: masked).
    # native_init.cpp makes it native.
    'DSPInit2': ((0x9421FFF0, 0x7C0802A6, 0x90010014, 0x93E1000C, 0x93C10008, 0x7C7E1B78, None, 0x7C601B78,
                  0x3C600100, 0x7C1F0378, None, 0x3CC0CC00, 0x3880FF57, 0xA0A6500A, 0x3800FF53, 0x7FE3FB78,
                  0x7CA42038, 0x60840800, 0xB086500A, 0xA086500A, 0x7C800038, 0xB006500A, None, 0x7FC3F378,
                  None, 0x2C030001, 0x4182001C, (0x3C800000, 0xFFFF0000), (0x38620000, 0xFFFF0000),
                  (0x38A40000, 0xFFFF0000), 0x38800165, 0x4CC63182, None, 0x80010014, 0x83E1000C, 0x83C10008,
                  0x7C0803A6, 0x38210010, 0x4E800020),),
    # GXGetGPStatus: the CP status into __GXData->cpStatus and five GXBools (lwz r9,__cpReg and
    # lwz r8,__GXData from r13 or r2, the field's offset: masked). Call of Duty 2's isn't named by
    # its hash; it polls it some 20 million times in a 30 s boot (runtime/gx/native_gx.cpp)
    'GXGetGPStatus': (((0x81200000, 0xFFE00000), (0x81000000, 0xFFE00000), 0xA0090000, (0x90080000, 0xFFFF0000),
                       (0x80080000, 0xFFFF0000), 0x540007FE, 0x98030000, (0x80080000, 0xFFFF0000), 0x5400FFFE,
                       0x98040000, (0x80080000, 0xFFFF0000), 0x5400F7FE, 0x98050000, (0x80080000, 0xFFFF0000),
                       0x5400EFFE, 0x98060000, (0x80080000, 0xFFFF0000), 0x5400E7FE, 0x98070000, 0x4E800020),
                      # an older GameCube SDK's build (Rogue Leader's): __GXData loaded again before each
                      # field (into r8 once, then r3), 25 words; it polls it some 65,000 times in 45 s
                      ((0x81200000, 0xFFE00000), (0x81000000, 0xFFE00000), 0xA0090000, (0x90080000, 0xFFFF0000),
                       (0x81000000, 0xFFE00000), (0x80080000, 0xFFFF0000), 0x540007FE, 0x98030000,
                       (0x80600000, 0xFFE00000), (0x80030000, 0xFFFF0000), 0x5400FFFE, 0x98040000,
                       (0x80600000, 0xFFE00000), (0x80030000, 0xFFFF0000), 0x5400F7FE, 0x98050000,
                       (0x80600000, 0xFFE00000), (0x80030000, 0xFFFF0000), 0x5400EFFE, 0x98060000,
                       (0x80600000, 0xFFE00000), (0x80030000, 0xFFFF0000), 0x5400E7FE, 0x98070000, 0x4E800020)),
    # GXSaveGPFifo: the GP's read pointer and distance from the CP into a FIFO object, and from the
    # PI its base, end and write pointer when linked (the GameCube SDK's; __cpReg, CPGPLinked and
    # __piReg in small data: masked). Not named by its hash; Pokemon XD calls it three times a frame
    'GXSaveGPFifo': (0x7C0802A6, 0x90010004, 0x9421FFE8, 0x93E10014, 0x7C7F1B78, None, (0x808D0000, 0xFFFF0000),
                     0xA004003A, 0xA0840038, 0x5004801E, 0x3C048000, 0x901F0014, (0x808D0000, 0xFFFF0000), 0xA0040032,
                     0xA0840030, 0x5004801E, 0x909F001C, (0x880D0000, 0xFFFF0000), 0x28000000, 0x41820038,
                     (0x808D0000, 0xFFFF0000), 0x8084000C, 0x3C048000, 0x901F0000, (0x808D0000, 0xFFFF0000), 0x80840010,
                     0x3C048000, 0x901F0004, (0x808D0000, 0xFFFF0000), 0x80040014, 0x54040188, 0x3C048000, 0x901F0018,
                     None, 0x8001001C, 0x83E10014, 0x38210018, 0x7C0803A6, 0x4E800020),
    # __GXSaveCPUFifoAux (GXSaveCPUFifo's body after its GXFlush): the CPU's FIFO object's base,
    # end and write pointer from the PI, and its read pointer and distance from the CP when linked,
    # else the distance worked out (the GameCube SDK's; __piReg, CPGPLinked and __cpReg in small
    # data: masked). Not named by its hash; Pokemon XD calls it some 3,000 times a second
    # (two builds: the other one, Thousand-Year Door's, reads the CP's pointers through r5)
    '__GXSaveCPUFifoAux': ((0x7C0802A6, 0x90010004, 0x9421FFE8, 0x93E10014, 0x7C7F1B78, None, (0x808D0000, 0xFFFF0000),
                            0x8084000C, 0x3C048000, 0x901F0000, (0x808D0000, 0xFFFF0000), 0x80840010, 0x3C048000, 0x901F0004,
                            (0x808D0000, 0xFFFF0000), 0x80040014, 0x54040188, 0x3C048000, 0x901F0018, (0x880D0000, 0xFFFF0000),
                            0x28000000, 0x41820034, (0x808D0000, 0xFFFF0000), 0xA004003A, 0xA0840038, 0x5004801E, 0x3C048000,
                            0x901F0014, (0x808D0000, 0xFFFF0000), 0xA0040032, 0xA0840030, 0x5004801E, 0x909F001C, 0x4800002C,
                            0x809F0014, 0x801F0018, 0x7C040050, 0x901F001C, 0x809F001C, 0x2C040000, 0x40800010, 0x801F0008,
                            0x7C040214, 0x901F001C, None, 0x8001001C, 0x83E10014, 0x38210018, 0x7C0803A6, 0x4E800020),
                           (0x7C0802A6, 0x90010004, 0x9421FFE8, 0x93E10014, 0x7C7F1B78, None, (0x808D0000, 0xFFFF0000),
                            0x8084000C, 0x3C048000, 0x901F0000, (0x808D0000, 0xFFFF0000), 0x80840010, 0x3C048000, 0x901F0004,
                            (0x808D0000, 0xFFFF0000), 0x80040014, 0x54040188, 0x3C048000, 0x901F0018, (0x880D0000, 0xFFFF0000),
                            0x28000000, 0x41820034, (0x80AD0000, 0xFFFF0000), 0xA085003A, 0xA0A50038, 0x5085801E, 0x3C058000,
                            0x901F0014, (0x80AD0000, 0xFFFF0000), 0xA0850032, 0xA0050030, 0x5080801E, 0x901F001C, 0x4800002C,
                            0x809F0014, 0x801F0018, 0x7C040050, 0x901F001C, 0x809F001C, 0x2C040000, 0x40800010, 0x801F0008,
                            0x7C040214, 0x901F001C, None, 0x8001001C, 0x83E10014, 0x38210018, 0x7C0803A6, 0x4E800020)),
    'AIGetDMAStartAddr': ((0x3C60CC00, 0x38635000, 0xA0830030, 0xA0030032, 0x54030434, 0x5083819E, 0x4E800020),
                          (0x3C60CC00, 0xA0835030, 0xA0035032, 0x54030434, 0x508380DE, 0x4E800020)),
    # The Wii SDK's __VIRetraceHandler (Brawl's build, 516 words; runtime/hw/native_vi_wii.inc
    # kRetraceWii3) is named by its hash, but Mario Kart Wii's has one more TV mode in its switch
    # (cmplwi r5,8 instead of 7: masked here), which the hash tells apart
    '__VIRetraceHandler': (
        0x9421FD10, 0x7C0802A6, 0x900102F4, 0x396102F0, None, 0x3CA0CC00, (0x3FC00000, 0xFFFF0000), 0xA0652030,
        0x7C9C2378, (0x3BDE0000, 0xFFFF0000), 0x38C00000, 0x54600421, 0x41820010, 0x5460047E, 0x60C60001,
        0xB0052030, 0x3C80CC00, 0xA0642034, 0x54600421, 0x41820010, 0x5460047E, 0x60C60002, 0xB0042034, 0x3C80CC00,
        0xA0642038, 0x54600421, 0x41820010, 0x5460047E, 0x60C60004, 0xB0042038, 0x3C80CC00, 0xA064203C, 0x54600421,
        0x41820010, 0x5460047E, 0x60C60008, 0xB004203C, 0x54C0077B, 0x3C60CC00, 0xA003203C, 0x4082000C, 0x54C00739,
        0x4182007C, 0x38610010, None, 0x38610010, None, (0x800D0000, 0xFFFF0000), 0x2C000000, 0x4182004C,
        0x3CA0CC00, 0xA005202C, 0x5404057E, 0xA065202E, 0x7C862378, 0xA005202C, 0x5463057E, 0x5404057E, 0x7C062040,
        0x4082FFE8, 0x38A1000A, 0x38C10008, None, (0x818D0000, 0xFFFF0000), 0xA861000A, 0xA8810008, 0x7D8903A6,
        0x4E800421, 0x38610010, None, 0x7F83E378, None, 0x480006D8, (0x808D0000, 0xFFFF0000), 0x38610010,
        0x38040001, (0x900D0000, 0xFFFF0000), None, 0x38610010, None, (0x818D0000, 0xFFFF0000), 0x2C0C0000,
        0x41820010, (0x806D0000, 0xFFFF0000), 0x7D8903A6, 0x4E800421, (0x800D0000, 0xFFFF0000), 0x2C000000,
        0x41820054, 0x3C60CC00, 0xA003202C, 0x5404057E, 0xA003202E, 0x7C852378, 0xA003202C, 0x5404057E, 0x7C052040,
        0x4082FFEC, 0x28040001, 0x41820028, (0x806D0000, 0xFFFF0000), 0xA0030018, 0x5403F87E, 0x38030001,
        0x7C040040, 0x41820010, (0x806D0000, 0xFFFF0000), 0x38030001, (0x900D0000, 0xFFFF0000), (0x800D0000,
        0xFFFF0000), 0x2C000000, 0x41820134, (0x800D0000, 0xFFFF0000), 0x28000001, 0x40820060, 0x3C80CC00,
        0xA004202C, 0x5407057E, 0xA064202E, 0x7CE63B78, 0xA004202C, 0x5465057E, 0x5407057E, 0x7C063840, 0x4082FFE8,
        (0x80CD0000, 0xFFFF0000), 0x3885FFFF, 0x3867FFFF, 0xA006001A, 0x5465083C, 0xA0660018, 0x7C040396,
        0x7C050214, 0x7C600278, 0x7C000034, 0x7C600030, 0x54000FFF, 0x418200B4, 0x3B5E0000, 0x3BE0FFFF, 0x3F60CC00,
        0x48000068, (0x800D0000, 0xFFFF0000), (0x806D0000, 0xFFFF0000), 0x7C040034, 0x2C040020, 0x7C60F838,
        0x40800008, 0x4800000C, 0x7C030034, 0x38830020, 0x5483083C, 0x20A4003F, 0x7C1A1A2E, 0x7CDB1A14, 0x38800001,
        0x38600000, 0xB0062000, None, (0x800D0000, 0xFFFF0000), 0x7C6518F8, (0x806D0000, 0xFFFF0000), 0x7C8420F8,
        0x7C002838, 0x7C632038, (0x906D0000, 0xFFFF0000), (0x900D0000, 0xFFFF0000), (0x800D0000, 0xFFFF0000),
        (0x806D0000, 0xFFFF0000), 0x7C600379, 0x4082FF90, 0x387E00F0, (0x800D0000, 0xFFFF0000), 0x80830054,
        0x38A00000, 0x80630028, 0x38C00001, (0x90AD0000, 0xFFFF0000), (0x908D0000, 0xFFFF0000), (0x906D0000,
        0xFFFF0000), (0x900D0000, 0xFFFF0000), 0x48000008, 0x38C00000, 0x2C060000, 0x41820010, 0x38000000,
        (0x900D0000, 0xFFFF0000), None, None, 0x3C80CC00, 0xA004206E, 0x541A07BE, None, (0x800D0000, 0xFFFF0000),
        0x575A07FE, 0x7C1A0040, 0x4182000C, 0x7F43D378, None, (0x934D0000, 0xFFFF0000), None, (0x80AD0000,
        0xFFFF0000), (0x28050000, 0xFFFFFFF0), 0x41810030, (0x3C800000, 0xFFFF0000), 0x54A0103A, (0x38840000,
        0xFFFF0000), 0x7C84002E, 0x7C8903A6, 0x4E800420, 0x3BA00000, 0x48000010, 0x3BA00001, 0x48000008, 0x7CBD2B78,
        None, (0x800D0000, 0xFFFF0000), 0x7C1D0040, 0x418200D8, 0x281D0005, 0x40820010, 0x38600001, None,
        0x4800000C, 0x38600000, None, 0x2C1D0001, 0x41820008, 0x48000054, (0x800D0000, 0xFFFF0000), 0x2C000002,
        0x41820020, 0x4080002C, 0x2C000001, 0x40800008, 0x48000020, 0x38007530, (0x900D0000, 0xFFFF0000),
        0x4800001C, 0x3C600001, 0x3803AFC8, (0x900D0000, 0xFFFF0000), 0x4800000C, 0x38003A98, (0x900D0000,
        0xFFFF0000), 0x3C600001, 0x38035F90, (0x900D0000, 0xFFFF0000), 0x48000054, (0x800D0000, 0xFFFF0000),
        0x2C000002, 0x41820024, 0x40800030, 0x2C000001, 0x40800008, 0x48000024, 0x3C600001, 0x38038CA0, (0x900D0000,
        0xFFFF0000), 0x4800001C, 0x3C600001, 0x3803D2F0, (0x900D0000, 0xFFFF0000), 0x4800000C, 0x38004650,
        (0x900D0000, 0xFFFF0000), 0x3C600002, 0x3803A5E0, (0x900D0000, 0xFFFF0000), 0x38000000, (0x900D0000,
        0xFFFF0000), (0x900D0000, 0xFFFF0000), (0x800D0000, 0xFFFF0000), (0x93AD0000, 0xFFFF0000), 0x2C000000,
        0x418200D8, 0x3BA00001, 0x480000BC, (0x800D0000, 0xFFFF0000), 0x7C000034, 0x2000001F, 0x7FBA0030,
        0x2C1A0010, 0x4182007C, 0x40800034, 0x2C1A0004, 0x41820060, 0x4080001C, 0x2C1A0002, 0x4182004C, 0x4080007C,
        0x2C1A0001, 0x40800038, 0x48000070, 0x2C1A0008, 0x41820044, 0x48000064, 0x2C1A0040, 0x41820050, 0x40800010,
        0x2C1A0020, 0x4182003C, 0x4800004C, 0x2C1A0080, 0x41820040, 0x48000040, None, 0x48000038, None, 0x48000030,
        None, 0x48000028, None, 0x48000020, None, 0x48000018, None, 0x48000010, None, 0x48000008, None, (0x800D0000,
        0xFFFF0000), 0x7C00D078, (0x900D0000, 0xFFFF0000), (0x800D0000, 0xFFFF0000), 0x2C000000, 0x4082FF40,
        0x38000000, (0x900D0000, 0xFFFF0000), (0x800D0000, 0xFFFF0000), 0x2C000000, 0x4182001C, 0x38610010, None,
        (0x818D0000, 0xFFFF0000), (0x806D0000, 0xFFFF0000), 0x7D8903A6, 0x4E800421, (0x386D0000, 0xFFFF0000), None,
        0x38610010, None, 0x7F83E378, None, (0x800D0000, 0xFFFF0000), 0x2C000001, 0x40820028, 0x38600000,
        0x38800000, 0x38A00000, None, 0x2C030001, 0x40820010, 0x38000000, (0x900D0000, 0xFFFF0000), (0x900D0000,
        0xFFFF0000), 0x3800000A, 0x387E0148, 0x7C0903A6, 0x80030000, 0x2C000000, 0x40820010, 0x38000000, 0x901E0148,
        0x4800000C, 0x38630004, 0x4200FFE4, (0x800D0000, 0xFFFF0000), 0x2C000000, 0x41820070, (0x800D0000,
        0xFFFF0000), 0x2C000000, 0x41820064, 0x801E0148, 0x2C000000, 0x41820058, (0x800D0000, 0xFFFF0000),
        0x2C000001, 0x40820020, (0x806D0000, 0xFFFF0000), 0x3800FFFF, 0x7C030040, 0x40800010, (0x806D0000,
        0xFFFF0000), 0x38030001, (0x900D0000, 0xFFFF0000), (0x800D0000, 0xFFFF0000), 0x2C000001, 0x40820064,
        (0x806D0000, 0xFFFF0000), 0x3800FFFF, 0x7C030040, 0x40800054, (0x806D0000, 0xFFFF0000), 0x38030001,
        (0x900D0000, 0xFFFF0000), 0x48000044, (0x806D0000, 0xFFFF0000), (0x800D0000, 0xFFFF0000), 0x7C030040,
        0x4180000C, 0x38000001, (0x900D0000, 0xFFFF0000), (0x806D0000, 0xFFFF0000), (0x800D0000, 0xFFFF0000),
        0x7C030040, 0x41800008, None, 0x38000000, (0x900D0000, 0xFFFF0000), (0x900D0000, 0xFFFF0000), (0x800D0000,
        0xFFFF0000), (0x900D0000, 0xFFFF0000), (0x806D0000, 0xFFFF0000), (0x800D0000, 0xFFFF0000), 0x7C030000,
        0x41820038, (0x800D0000, 0xFFFF0000), 0x2C000000, 0x4082001C, (0x806D0000, 0xFFFF0000), (0x800D0000,
        0xFFFF0000), 0x7C030040, 0x4180000C, 0x38000001, (0x900D0000, 0xFFFF0000), 0x38000000, (0x900D0000,
        0xFFFF0000), (0x800D0000, 0xFFFF0000), (0x900D0000, 0xFFFF0000), (0x806D0000, 0xFFFF0000), (0x800D0000,
        0xFFFF0000), 0x7C030040, 0x4082000C, 0x38000001, (0x900D0000, 0xFFFF0000), (0x800D0000, 0xFFFF0000),
        0x2C000000, 0x41820028, 0x38600000, 0x38800002, 0x38A00002, None, 0x2C030001, 0x40820010, 0x38000000,
        (0x900D0000, 0xFFFF0000), (0x900D0000, 0xFFFF0000), (0x800D0000, 0xFFFF0000), 0x2C000000, 0x4182002C,
        0x38600001, 0x38800002, 0x38A00002, None, 0x2C030001, 0x40820014, 0x38600000, 0x38000001, (0x906D0000,
        0xFFFF0000), (0x900D0000, 0xFFFF0000), (0x806D0000, 0xFFFF0000), (0x800D0000, 0xFFFF0000), 0x7C030000,
        0x4182002C, (0x800D0000, 0xFFFF0000), 0x2C000000, 0x40820018, (0x806D0000, 0xFFFF0000), (0x800D0000,
        0xFFFF0000), 0x7C030040, 0x41800008, None, 0x38000000, (0x900D0000, 0xFFFF0000), (0x806D0000, 0xFFFF0000),
        (0x800D0000, 0xFFFF0000), 0x7C030040, 0x40820014, (0x3C600000, 0xFFFF0000), 0x38800000, (0x38630000,
        0xFFFF0000), None, 0x38000001, 0x387E0148, (0x900D0000, 0xFFFF0000), (0x900D0000, 0xFFFF0000), 0x90030000,
        0x90030004, 0x90030008, 0x9003000C, 0x90030010, 0x90030014, 0x90030018, 0x9003001C, 0x90030020, 0x90030024,
        (0x80AD0000, 0xFFFF0000), (0x808D0000, 0xFFFF0000), (0x806D0000, 0xFFFF0000), (0x800D0000, 0xFFFF0000),
        (0x90AD0000, 0xFFFF0000), 0x7C030040, (0x908D0000, 0xFFFF0000), 0x40810018, (0x800D0000, 0xFFFF0000),
        0x2C000000, 0x4082000C, (0x800D0000, 0xFFFF0000), (0x900D0000, 0xFFFF0000), 0x396102F0, None, 0x800102F4,
        0x7C0803A6, 0x382102F0, 0x4E800020),
    # EXIBios.c's static TCIntrruptHandler (a transfer's completion interrupt), which the reference
    # pack doesn't name, in its five builds (Ecb's lis/addi masked): the 2003-2005 GameCube SDK's
    # (16 games), Melee's, the 2002 SDK's (Sunshine, SFA, ...), the first SDK's (Pikmin, Luigi's
    # Mansion, Rogue Leader) and the Wii SDK's; runtime/hw/native_exi.cpp, tools/native_layers.py
    # LAYER_STATICS
    'TCIntrruptHandler': (
        (0x7C0802A6, 0x90010004, 0x9421FD08, 0x93E102F4, 0x93C102F0, 0x93A102EC, 0x938102E8, 0x3B840000,
         0x7C650734, 0x3805FFF6, 0x3C605555, 0x38635556, 0x7C630096, 0x54600FFE, 0x7FC30214, 0x57C43032,
         (0x3C600000, 0xFFFF0000), (0x38030000, 0xFFFF0000), 0x7FE02214, 0x3C008000, 0x7C032C30, None,
         0x1CFE0014, 0x3CC0CC00, 0x38666800, 0x7C633A14, 0x80030000, 0x700007F5, 0x60000008, 0x90030000,
         0x801F0004, 0x7C1D0378, 0x28000000, 0x41820174, 0x38800000, 0x909F0004, 0x801F000C, 0x540007BF,
         0x4182012C, 0x801F000C, 0x540007BD, 0x41820114, 0x807F0010, 0x2C030000, 0x41820108, 0x80BF0014,
         0x38066800, 0x7CC03A14, 0x80060010, 0x408100F4, 0x38E3FFF8, 0x2C030008, 0x408100BC, 0x38C70007,
         0x54C6E8FE, 0x7CC903A6, 0x2C070000, 0x408100A8, 0x20C40003, 0x54C61838, 0x7C063430, 0x98C50000,
         0x38C40001, 0x20C60003, 0x54C61838, 0x7C063430, 0x98C50001, 0x38C40002, 0x20C60003, 0x54C61838,
         0x7C063430, 0x98C50002, 0x7CC400D0, 0x54C61838, 0x7C063430, 0x98C50003, 0x38C40004, 0x20C60003,
         0x54C61838, 0x7C063430, 0x98C50004, 0x38C40005, 0x20C60003, 0x54C61838, 0x7C063430, 0x98C50005,
         0x38C40006, 0x20C60003, 0x54C61838, 0x7C063430, 0x98C50006, 0x38C40007, 0x20C60003, 0x54C61838,
         0x7C063430, 0x98C50007, 0x38A50008, 0x38840008, 0x4200FF60, 0x7CC41850, 0x7CC903A6, 0x7C041800,
         0x40800020, 0x20640003, 0x54631838, 0x7C031C30, 0x98650000, 0x38A50001, 0x38840001, 0x4200FFE8,
         0x801F000C, 0x5400003A, 0x901F000C, 0x38610020, None, 0x38610020, None, 0x387E0000, 0x389C0000,
         0x399D0000, 0x7D8803A6, 0x4E800021, 0x38610020, None, 0x7F83E378, None, 0x800102FC, 0x83E102F4,
         0x83C102F0, 0x83A102EC, 0x838102E8, 0x382102F8, 0x7C0803A6, 0x4E800020),
        (0x7C0802A6, 0x7C660734, 0x90010004, 0x3C605555, 0x3806FFF6, 0x9421FD08, 0x38635556, 0x7C630096,
         0x93E102F4, 0x93C102F0, 0x93A102EC, 0x54600FFE, 0x7FC30214, (0x3C600000, 0xFFFF0000), 0x938102E8,
         0x3C008000, 0x57C53032, (0x38630000, 0xFFFF0000), 0x7FE32A14, 0x3B840000, 0x7C033430, None, 0x1CDE0014,
         0x3C60CC00, 0x38836800, 0x7C843214, 0x80040000, 0x700007F5, 0x60000008, 0x90040000, 0x801F0004,
         0x28000000, 0x7C1D0378, 0x41820174, 0x38A00000, 0x90BF0004, 0x801F000C, 0x540007BF, 0x4182012C,
         0x801F000C, 0x540007BD, 0x41820114, 0x809F0010, 0x2C040000, 0x41820108, 0x38036800, 0x80FF0014,
         0x7C603214, 0x80C30010, 0x408100F4, 0x2C040008, 0x3864FFF8, 0x408100BC, 0x38030007, 0x5400E8FE,
         0x2C030000, 0x7C0903A6, 0x408100A8, 0x20050003, 0x54031838, 0x38050001, 0x7CC81C30, 0x20000003,
         0x99070000, 0x54031838, 0x38050002, 0x7CC31C30, 0x20000003, 0x98670001, 0x54001838, 0x7CC00430,
         0x7D0500D0, 0x98070002, 0x55091838, 0x39050004, 0x7CCC4C30, 0x21080003, 0x99870003, 0x55091838,
         0x39050005, 0x7CCB4C30, 0x21080003, 0x99670004, 0x55091838, 0x7CCA4C30, 0x39050006, 0x99470005,
         0x21280003, 0x39050007, 0x55291838, 0x7CC94C30, 0x21080003, 0x99270006, 0x55081838, 0x7CC84430,
         0x99070007, 0x38E70008, 0x38A50008, 0x4200FF60, 0x7C052050, 0x7C052000, 0x7C0903A6, 0x40800020,
         0x20050003, 0x54001838, 0x7CC00430, 0x98070000, 0x38E70001, 0x38A50001, 0x4200FFE8, 0x801F000C,
         0x5400003A, 0x901F000C, 0x38610020, None, 0x38610020, None, 0x399D0000, 0x7D8803A6, 0x387E0000,
         0x389C0000, 0x4E800021, 0x38610020, None, 0x7F83E378, None, 0x800102FC, 0x83E102F4, 0x83C102F0,
         0x7C0803A6, 0x83A102EC, 0x838102E8, 0x382102F8, 0x4E800020),
        (0x7C0802A6, 0x7C660734, 0x90010004, 0x3C605555, 0x3806FFF6, 0x9421FD08, 0x38635556, 0x7C630096,
         0x93E102F4, 0x93C102F0, 0x93A102EC, 0x54600FFE, 0x7FC30214, (0x3C600000, 0xFFFF0000), 0x938102E8,
         0x3C008000, 0x57C53032, (0x38630000, 0xFFFF0000), 0x7FE32A14, 0x3B840000, 0x7C033430, None, 0x1CDE0014,
         0x3C60CC00, 0x38836800, 0x7C843214, 0x80040000, 0x700007F5, 0x60000008, 0x90040000, 0x801F0004,
         0x28000000, 0x7C1D0378, 0x41820174, 0x38A00000, 0x90BF0004, 0x801F000C, 0x540007BF, 0x4182012C,
         0x801F000C, 0x540007BD, 0x41820114, 0x809F0010, 0x2C040000, 0x41820108, 0x38036800, 0x80FF0014,
         0x7C603214, 0x80C30010, 0x408100F4, 0x2C040008, 0x3864FFF8, 0x408100BC, 0x38030007, 0x5400E8FE,
         0x2C030000, 0x7C0903A6, 0x408100A8, 0x20050003, 0x54031838, 0x38050001, 0x7CC81C30, 0x20000003,
         0x99070000, 0x54031838, 0x38050002, 0x7CC31C30, 0x20000003, 0x98670001, 0x54001838, 0x7CC00430,
         0x7D0500D0, 0x98070002, 0x55091838, 0x39050004, 0x7CCC4C30, 0x21080003, 0x99870003, 0x55091838,
         0x39050005, 0x7CCB4C30, 0x21080003, 0x99670004, 0x55091838, 0x7CCA4C30, 0x39050006, 0x99470005,
         0x21280003, 0x39050007, 0x55291838, 0x7CC94C30, 0x21080003, 0x99270006, 0x55081838, 0x7CC84430,
         0x99070007, 0x38E70008, 0x38A50008, 0x4200FF60, 0x7C052050, 0x7C052000, 0x7C0903A6, 0x40800020,
         0x20050003, 0x54001838, 0x7CC00430, 0x98070000, 0x38E70001, 0x38A50001, 0x4200FFE8, 0x801F000C,
         0x5400003A, 0x901F000C, 0x38610020, None, 0x38610020, None, 0x399D0000, 0x7D8803A6, 0x387E0000,
         0x389C0000, 0x4E800021, 0x38610020, None, 0x7F83E378, None, 0x800102FC, 0x83E102F4, 0x83C102F0,
         0x83A102EC, 0x838102E8, 0x382102F8, 0x7C0803A6, 0x4E800020),
        (0x7C0802A6, 0x7C660734, 0x90010004, 0x3C605555, 0x3806FFF6, 0x38635556, 0x9421FFD0, 0x7C630096,
         0x93E1002C, 0x93C10028, 0x93A10024, 0x54600FFE, 0x7FC30214, (0x3C600000, 0xFFFF0000), 0x93810020,
         0x1CBE0038, (0x38630000, 0xFFFF0000), 0x3C008000, 0x7FE32A14, 0x3BA40000, 0x7C033430, None, 0x1CDE0014,
         0x3C60CC00, 0x38836800, 0x7C843214, 0x80040000, 0x700007F5, 0x60000008, 0x90040000, 0x801F0004,
         0x28000000, 0x7C0C0378, 0x41820150, 0x38A00000, 0x90BF0004, 0x801F000C, 0x540007BF, 0x4182012C,
         0x801F000C, 0x540007BD, 0x41820114, 0x809F0010, 0x2C040000, 0x41820108, 0x38036800, 0x80FF0014,
         0x7C603214, 0x80C30010, 0x408100F4, 0x2C040008, 0x3864FFF8, 0x408100BC, 0x38030007, 0x5400E8FE,
         0x2C030000, 0x7C0903A6, 0x408100A8, 0x20050003, 0x54031838, 0x38050001, 0x7CC81C30, 0x20000003,
         0x99070000, 0x54031838, 0x38050002, 0x7CC31C30, 0x20000003, 0x98670001, 0x54001838, 0x7CC00430,
         0x7D0500D0, 0x98070002, 0x55091838, 0x39050004, 0x7CDC4C30, 0x21080003, 0x9B870003, 0x55091838,
         0x39050005, 0x7CCB4C30, 0x21080003, 0x99670004, 0x55091838, 0x7CCA4C30, 0x39050006, 0x99470005,
         0x21280003, 0x39050007, 0x55291838, 0x7CC94C30, 0x21080003, 0x99270006, 0x55081838, 0x7CC84430,
         0x99070007, 0x38E70008, 0x38A50008, 0x4200FF60, 0x7C052050, 0x7C052000, 0x7C0903A6, 0x40800020,
         0x20050003, 0x54001838, 0x7CC00430, 0x98070000, 0x38E70001, 0x38A50001, 0x4200FFE8, 0x801F000C,
         0x5400003A, 0x901F000C, 0x7D8803A6, 0x387E0000, 0x389D0000, 0x4E800021, 0x80010034, 0x83E1002C,
         0x83C10028, 0x7C0803A6, 0x83A10024, 0x83810020, 0x38210030, 0x4E800020),
        (0x9421FD10, 0x7C0802A6, 0x900102F4, 0x396102F0, None, 0x7C9B2378, 0x3803FFF6, 0x3C805555, 0x38845556,
         0x7C840096, 0x54800FFE, 0x7FA40214, 0x57A03032, (0x3C800000, 0xFFFF0000), (0x38840000, 0xFFFF0000),
         0x7FC40214, 0x3FE08000, 0x7FE31C30, None, 0x1C7D0014, 0x3C00CD00, 0x7C601A14, 0x80036800, 0x700007F5,
         0x60000008, 0x90036800, 0x839E0004, 0x2C1C0000, 0x41820190, 0x38000000, 0x901E0004, 0x801E000C,
         0x540007BF, 0x41820148, 0x801E000C, 0x540007BD, 0x41820130, 0x80BE0010, 0x2C850000, 0x41860124,
         0x809E0014, 0x80036810, 0x38600000, 0x40850114, 0x38E5FFF8, 0x2C050008, 0x408100DC, 0x39000000,
         0x41840014, 0x38DFFFFE, 0x7C053000, 0x41810008, 0x39000001, 0x2C080000, 0x418200BC, 0x38C70007,
         0x54C6E8FE, 0x7CC903A6, 0x2C070000, 0x408100A8, 0x20C30003, 0x54C61838, 0x7C063430, 0x98C40000,
         0x38C30001, 0x20C60003, 0x54C61838, 0x7C063430, 0x98C40001, 0x38C30002, 0x20C60003, 0x54C61838,
         0x7C063430, 0x98C40002, 0x7CC300D0, 0x54C61838, 0x7C063430, 0x98C40003, 0x38C30004, 0x20C60003,
         0x54C61838, 0x7C063430, 0x98C40004, 0x38C30005, 0x20C60003, 0x54C61838, 0x7C063430, 0x98C40005,
         0x38C30006, 0x20C60003, 0x54C61838, 0x7C063430, 0x98C40006, 0x38C30007, 0x20C60003, 0x54C61838,
         0x7C063430, 0x98C40007, 0x38840008, 0x38630008, 0x4200FF60, 0x7CC32850, 0x7CC903A6, 0x7C032800,
         0x40800020, 0x20A30003, 0x54A51838, 0x7C052C30, 0x98A40000, 0x38840001, 0x38630001, 0x4200FFE8,
         0x801E000C, 0x5400003A, 0x901E000C, 0x38610008, None, 0x38610008, None, 0x7FA3EB78, 0x7F64DB78,
         0x7F8CE378, 0x7D8903A6, 0x4E800421, 0x38610008, None, 0x7F63DB78, None, 0x396102F0, None, 0x800102F4,
         0x7C0803A6, 0x382102F0, 0x4E800020),
    ),
    # dvd.c's static stateBusy (the state machine's "issue the command" step), which the reference
    # pack doesn't name: the 2003-2005 SDK's build, the 2001-2002 SDKs' (Melee; Luigi's Mansion's
    # with a larger piece size: that lis masked) and Thousand-Year Door's (17 commands); its lis/addi
    # pairs and small data masked; runtime/hw/native_dvd.cpp, tools/native_layers.py LAYER_STATICS
    'stateBusy': (
        (0x7C0802A6, (0x3C800000, 0xFFFF0000), 0x90010004, (0x38040000, 0xFFFF0000), 0x7C671B78, 0x9421FFF8,
         (0x900D0000, 0xFFFF0000), 0x80030008, 0x2800000F, 0x418102D4, (0x3C600000, 0xFFFF0000), (0x38630000,
         0xFFFF0000), 0x5400103A, 0x7C03002E, 0x7C0903A6, 0x4E800420, 0x3C60CC00, 0x80036004, 0x38A36000,
         (0x3C600000, 0xFFFF0000), 0x90050004, 0x38000020, (0x38830000, 0xFFFF0000), 0x9007001C, 0x80670018,
         None, 0x480002A8, 0x80070014, 0x28000000, 0x4082003C, (0x3C600000, 0xFFFF0000), (0x808D0000,
         0xFFFF0000), (0x38030000, 0xFFFF0000), (0x900D0000, 0xFFFF0000), 0x38000000, 0x9004000C, 0x81840028,
         0x280C0000, 0x41820010, 0x7D8803A6, 0x38600000, 0x4E800021, None, 0x48000264, 0x3C60CC00, 0x38636000,
         0x80030004, (0x3C800000, 0xFFFF0000), 0x90030004, 0x80670020, 0x80070014, 0x7C030050, 0x7C002040, 0x40810008,
         0x48000008, 0x7C040378, 0x9087001C, (0x3C600000, 0xFFFF0000), (0x38C30000, 0xFFFF0000), 0x80A70020,
         0x80670018, 0x80070010, 0x7C632A14, 0x8087001C, 0x7CA02A14, None, 0x48000208, 0x3C60CC00, 0x80036004,
         0x38A36000, (0x3C600000, 0xFFFF0000), 0x90050004, (0x38830000, 0xFFFF0000), 0x80670010, None,
         0x480001E4, (0x3C600000, 0xFFFF0000), (0x38630000, 0xFFFF0000), None, 0x480001D4, (0x3C600000,
         0xFFFF0000), (0x38630000, 0xFFFF0000), None, 0x480001C4, 0x3C60CC00, 0x38636000, 0x80030004, 0x90030004,
         (0x800D0000, 0xFFFF0000), 0x2C000000, 0x41820024, (0x80AD0000, 0xFFFF0000), 0x38000000, (0x3C600000,
         0xFFFF0000), 0x9005001C, (0x38830000, 0xFFFF0000), 0x38600000, None, 0x48000188, (0x808D0000,
         0xFFFF0000), 0x38000001, (0x3C600000, 0xFFFF0000), 0x9004001C, (0x38C30000, 0xFFFF0000), 0x38600000,
         0x80870014, 0x80A70010, None, 0x48000160, 0x3C60CC00, 0x80036004, 0x38836000, (0x3C600000, 0xFFFF0000),
         0x90040004, (0x38C30000, 0xFFFF0000), 0x3C600001, 0x38800000, 0x38A00000, None, 0x48000134, 0x3C60CC00,
         0x80036004, 0x38836000, (0x3C600000, 0xFFFF0000), 0x90040004, 0x38000001, (0x38C30000, 0xFFFF0000),
         (0x900D0000, 0xFFFF0000), 0x38600000, 0x38800000, 0x38A00000, None, 0x48000100, 0x3C60CC00, 0x80036004,
         0x38A36000, (0x3C600000, 0xFFFF0000), 0x90050004, (0x38830000, 0xFFFF0000), 0x38600000, None,
         0x480000DC, 0x3C60CC00, 0x80036004, 0x38A36000, (0x3C600000, 0xFFFF0000), 0x90050004, (0x38830000,
         0xFFFF0000), 0x3C600001, None, 0x480000B8, 0x3C60CC00, 0x80036004, 0x38A36000, (0x3C600000, 0xFFFF0000),
         0x90050004, (0x38830000, 0xFFFF0000), 0x3C600002, None, 0x48000094, 0x3C60CC00, 0x80036004, 0x38A36000,
         (0x3C600000, 0xFFFF0000), 0x90050004, (0x38830000, 0xFFFF0000), 0x3C600003, None, 0x48000070,
         0x3C60CC00, 0x80036004, 0x38836000, (0x3C600000, 0xFFFF0000), 0x90040004, (0x38A30000, 0xFFFF0000),
         0x80670010, 0x80870014, None, 0x48000048, 0x3C60CC00, 0x80036004, 0x38A36000, (0x3C600000, 0xFFFF0000),
         0x90050004, 0x38000020, (0x38830000, 0xFFFF0000), 0x9007001C, 0x80670018, None, 0x4800001C, (0x818D0000,
         0xFFFF0000), (0x3C600000, 0xFFFF0000), (0x38830000, 0xFFFF0000), 0x7D8803A6, 0x38670000, 0x4E800021,
         0x8001000C, 0x38210008, 0x7C0803A6, 0x4E800020),
        (0x7C0802A6, (0x3C800000, 0xFFFF0000), 0x90010004, (0x38040000, 0xFFFF0000), 0x7C671B78, 0x9421FFF8,
         (0x900D0000, 0xFFFF0000), 0x80030008, 0x2800000F, 0x4181028C, (0x3C600000, 0xFFFF0000), (0x38630000,
         0xFFFF0000), 0x5400103A, 0x7C03002E, 0x7C0903A6, 0x4E800420, 0x3C60CC00, 0x80036004, 0x38A36000,
         (0x3C600000, 0xFFFF0000), 0x90050004, 0x38000020, (0x38830000, 0xFFFF0000), 0x9007001C, 0x80670018,
         None, 0x48000248, 0x3C60CC00, 0x38636000, 0x80030004, (0x3C800000, 0xFFFF0000), 0x90030004, 0x80670020, 0x80070014,
         0x7C030050, 0x7C002040, 0x40810008, 0x48000008, 0x7C040378, 0x9087001C, (0x3C600000, 0xFFFF0000),
         (0x38C30000, 0xFFFF0000), 0x80A70020, 0x80670018, 0x80070010, 0x7C632A14, 0x8087001C, 0x7CA02A14, None,
         0x480001EC, 0x3C60CC00, 0x80036004, 0x38A36000, (0x3C600000, 0xFFFF0000), 0x90050004, (0x38830000,
         0xFFFF0000), 0x80670010, None, 0x480001C8, (0x3C600000, 0xFFFF0000), (0x38630000, 0xFFFF0000), None,
         0x480001B8, (0x3C600000, 0xFFFF0000), (0x38630000, 0xFFFF0000), None, 0x480001A8, 0x3C60CC00,
         0x38636000, 0x80030004, 0x90030004, (0x800D0000, 0xFFFF0000), 0x2C000000, 0x41820024, (0x80AD0000,
         0xFFFF0000), 0x38000000, (0x3C600000, 0xFFFF0000), 0x9005001C, (0x38830000, 0xFFFF0000), 0x38600000,
         None, 0x4800016C, (0x808D0000, 0xFFFF0000), 0x38000001, (0x3C600000, 0xFFFF0000), 0x9004001C,
         (0x38C30000, 0xFFFF0000), 0x38600000, 0x80870014, 0x80A70010, None, 0x48000144, 0x3C60CC00, 0x80036004,
         0x38836000, (0x3C600000, 0xFFFF0000), 0x90040004, (0x38C30000, 0xFFFF0000), 0x3C600001, 0x38800000,
         0x38A00000, None, 0x48000118, 0x3C60CC00, 0x80036004, 0x38836000, (0x3C600000, 0xFFFF0000), 0x90040004,
         0x38000001, (0x38C30000, 0xFFFF0000), (0x900D0000, 0xFFFF0000), 0x38600000, 0x38800000, 0x38A00000,
         None, 0x480000E4, 0x3C60CC00, 0x80036004, 0x38A36000, (0x3C600000, 0xFFFF0000), 0x90050004, (0x38830000,
         0xFFFF0000), 0x38600000, None, 0x480000C0, 0x3C60CC00, 0x80036004, 0x38A36000, (0x3C600000, 0xFFFF0000),
         0x90050004, (0x38830000, 0xFFFF0000), 0x3C600001, None, 0x4800009C, 0x3C60CC00, 0x80036004, 0x38A36000,
         (0x3C600000, 0xFFFF0000), 0x90050004, (0x38830000, 0xFFFF0000), 0x3C600002, None, 0x48000078,
         0x3C60CC00, 0x80036004, 0x38A36000, (0x3C600000, 0xFFFF0000), 0x90050004, (0x38830000, 0xFFFF0000),
         0x3C600003, None, 0x48000054, 0x3C60CC00, 0x80036004, 0x38836000, (0x3C600000, 0xFFFF0000), 0x90040004,
         (0x38A30000, 0xFFFF0000), 0x80670010, 0x80870014, None, 0x4800002C, 0x3C60CC00, 0x80036004, 0x38A36000,
         (0x3C600000, 0xFFFF0000), 0x90050004, 0x38000020, (0x38830000, 0xFFFF0000), 0x9007001C, 0x80670018,
         None, 0x8001000C, 0x38210008, 0x7C0803A6, 0x4E800020),
        (0x7C0802A6, (0x3C800000, 0xFFFF0000), 0x90010004, (0x38040000, 0xFFFF0000), 0x7C671B78, 0x9421FFF8,
         (0x900D0000, 0xFFFF0000), 0x80030008, 0x28000010, 0x418102F4, (0x3C600000, 0xFFFF0000), (0x38630000,
         0xFFFF0000), 0x5400103A, 0x7C03002E, 0x7C0903A6, 0x4E800420, 0x3C60CC00, 0x80036004, 0x38A36000,
         (0x3C600000, 0xFFFF0000), 0x90050004, 0x38000020, (0x38830000, 0xFFFF0000), 0x9007001C, 0x80670018,
         None, 0x480002C8, 0x80070014, 0x28000000, 0x4082003C, (0x3C600000, 0xFFFF0000), (0x808D0000,
         0xFFFF0000), (0x38030000, 0xFFFF0000), (0x900D0000, 0xFFFF0000), 0x38000000, 0x9004000C, 0x81840028,
         0x280C0000, 0x41820010, 0x7D8803A6, 0x38600000, 0x4E800021, None, 0x48000284, 0x3C60CC00, 0x38636000,
         0x80030004, (0x3C800000, 0xFFFF0000), 0x90030004, 0x80670020, 0x80070014, 0x7C030050, 0x7C002040,
         0x40810008, 0x48000008, 0x7C040378, 0x9087001C, (0x3C600000, 0xFFFF0000), (0x38C30000, 0xFFFF0000),
         0x80A70020, 0x80670018, 0x80070010, 0x7C632A14, 0x8087001C, 0x7CA02A14, None, 0x48000228, 0x3C60CC00,
         0x80036004, 0x38A36000, (0x3C600000, 0xFFFF0000), 0x90050004, (0x38830000, 0xFFFF0000), 0x80670010,
         None, 0x48000204, (0x3C600000, 0xFFFF0000), (0x38630000, 0xFFFF0000), None, 0x480001F4, (0x3C600000,
         0xFFFF0000), (0x38630000, 0xFFFF0000), None, 0x480001E4, 0x3C60CC00, 0x38636000, 0x80030004, 0x90030004,
         (0x800D0000, 0xFFFF0000), 0x2C000000, 0x41820024, (0x80AD0000, 0xFFFF0000), 0x38000000, (0x3C600000,
         0xFFFF0000), 0x9005001C, (0x38830000, 0xFFFF0000), 0x38600000, None, 0x480001A8, (0x808D0000,
         0xFFFF0000), 0x38000001, (0x3C600000, 0xFFFF0000), 0x9004001C, (0x38C30000, 0xFFFF0000), 0x38600000,
         0x80870014, 0x80A70010, None, 0x48000180, 0x3C60CC00, 0x80036004, 0x38836000, (0x3C600000, 0xFFFF0000),
         0x90040004, (0x38C30000, 0xFFFF0000), 0x3C600001, 0x38800000, 0x38A00000, None, 0x48000154, 0x3C60CC00,
         0x80036004, 0x38836000, (0x3C600000, 0xFFFF0000), 0x90040004, 0x38000001, (0x38C30000, 0xFFFF0000),
         (0x900D0000, 0xFFFF0000), 0x38600000, 0x38800000, 0x38A00000, None, 0x48000120, 0x3C60CC00, 0x80036004,
         0x38A36000, (0x3C600000, 0xFFFF0000), 0x90050004, (0x38830000, 0xFFFF0000), 0x38600000, None,
         0x480000FC, 0x3C60CC00, 0x80036004, 0x38A36000, (0x3C600000, 0xFFFF0000), 0x90050004, (0x38830000,
         0xFFFF0000), 0x3C600001, None, 0x480000D8, 0x3C60CC00, 0x80036004, 0x38A36000, (0x3C600000, 0xFFFF0000),
         0x90050004, (0x38830000, 0xFFFF0000), 0x3C600002, None, 0x480000B4, 0x3C60CC00, 0x80036004, 0x38A36000,
         (0x3C600000, 0xFFFF0000), 0x90050004, (0x38830000, 0xFFFF0000), 0x3C600003, None, 0x48000090,
         0x3C60CC00, 0x80036004, 0x38836000, (0x3C600000, 0xFFFF0000), 0x90040004, (0x38A30000, 0xFFFF0000),
         0x80670010, 0x80870014, None, 0x48000068, 0x3C60CC00, 0x80036004, 0x38A36000, (0x3C600000, 0xFFFF0000),
         0x90050004, 0x38000020, (0x38830000, 0xFFFF0000), 0x9007001C, 0x80670018, None, 0x4800003C, 0x3C60CC00,
         0x80036004, 0x38836000, (0x3C600000, 0xFFFF0000), 0x90040004, (0x38630000, 0xFFFF0000), None,
         0x4800001C, (0x818D0000, 0xFFFF0000), (0x3C600000, 0xFFFF0000), (0x38830000, 0xFFFF0000), 0x7D8803A6,
         0x38670000, 0x4E800021, 0x8001000C, 0x38210008, 0x7C0803A6, 0x4E800020),
    ),
    # dvdlow.c's __DVDInterruptHandler in its three builds (runtime/hw/native_dvd.cpp kDvdIrq0-2):
    # named by its hash in most games, but not in Star Fox Adventures (its 2002 build at 802481C0)
    '__DVDInterruptHandler': (
        (0x7C0802A6, (0x3C600000, 0xFFFF0000), 0x90010004, 0x9421FD10, 0xBF6102DC, 0x3B840000, (0x3BC30000,
         0xFFFF0000), 0x3BA00000, (0x800D0000, 0xFFFF0000), 0x2C000000, 0x41820040, None, (0x908D0000,
         0xFFFF0000), 0x38000000, (0x906D0000, 0xFFFF0000), (0x900D0000, 0xFFFF0000), 0x801E00C4, 0x901E00B8,
         0x801E00C8, 0x901E00BC, 0x801E00CC, 0x901E00C0, (0x800D0000, 0xFFFF0000), 0x2C000001, 0x40820008,
         0x63BD0008, 0x38000000, (0x900D0000, 0xFFFF0000), 0x3C60CC00, (0x900D0000, 0xFFFF0000), 0x80036000,
         0x701F002A, 0x70030054, 0x57E0083C, 0x7C7B0038, 0x57600673, 0x41820008, 0x63BD0008, 0x576006F7,
         0x41820008, 0x63BD0001, 0x5760077B, 0x41820008, 0x63BD0002, 0x281D0000, 0x41820014, 0x38000000,
         (0x900D0000, 0xFFFF0000), 0x387E0068, None, 0x7F60FB78, 0x3FE0CC00, 0x901F6000, (0x800D0000,
         0xFFFF0000), 0x28000000, 0x418200A0, None, 0x3CA08000, (0x80ED0000, 0xFFFF0000), 0x80C500F8, 0x3CA01062,
         0x38A54DD3, (0x810D0000, 0xFFFF0000), 0x54C6F0BE, 0x7CA53016, 0x54A5D1BE, 0x1CA500C8, 0x7CC82010,
         0x7C671910, 0x38000000, 0x6C648000, 0x6C038000, 0x7C053010, 0x7C632110, 0x7C642110, 0x7C6300D1,
         0x4182004C, 0x3B7F6000, 0x841B0004, 0x5403077A, 0x54000F7A, 0x7C600038, 0x5400077B, 0x41820024,
         (0x818D0000, 0xFFFF0000), 0x280C0000, 0x41820010, 0x7D8803A6, 0x38600004, 0x4E800021, 0x38000000,
         (0x900D0000, 0xFFFF0000), 0x801B0000, 0x901B0000, 0x48000058, (0x800D0000, 0xFFFF0000), 0x2C000000,
         0x41820040, 0x3C60CC00, 0x38A36000, 0x84050004, 0x540407BC, 0x5403077A, 0x54000F7A, 0x7C630038,
         0x5460077B, 0x41820008, 0x63BD0004, 0x7C602378, 0x90050000, 0x38000000, (0x900D0000, 0xFFFF0000),
         0x48000010, 0x3C60CC00, 0x38000000, 0x90036004, 0x57A00739, 0x41820014, (0x800D0000, 0xFFFF0000),
         0x2C000000, 0x40820008, 0x57BD0776, 0x57A007FF, 0x41820080, (0x800D0000, 0xFFFF0000), 0x1C000014,
         0x7C7E002E, 0x2C030001, 0x40820030, (0x806D0000, 0xFFFF0000), 0x7CDE0214, 0x38030001, (0x900D0000,
         0xFFFF0000), 0x80660004, 0x80860008, 0x80A6000C, 0x80C60010, None, 0x38000001, 0x48000034, 0x2C030002,
         0x40820028, (0x806D0000, 0xFFFF0000), 0x7C9E0214, 0x38030001, (0x900D0000, 0xFFFF0000), 0x8064000C,
         0x80840010, None, 0x38000001, 0x48000008, 0x38000000, 0x2C000000, 0x41820018, 0x48000064, 0x3800FFFF,
         0x901E0000, 0x38000000, (0x900D0000, 0xFFFF0000), 0x38610010, None, 0x38610010, None, 0x281D0000,
         0x4182002C, (0x818D0000, 0xFFFF0000), 0x38000000, 0x280C0000, (0x900D0000, 0xFFFF0000), 0x41820010,
         0x7D8803A6, 0x387D0000, 0x4E800021, 0x38000000, (0x900D0000, 0xFFFF0000), 0x38610010, None, 0x7F83E378,
         None, 0xBB6102DC, 0x800102F4, 0x382102F0, 0x7C0803A6, 0x4E800020),
        (0x7C0802A6, (0x3C600000, 0xFFFF0000), 0x90010004, 0x9421FD18, 0x93E102E4, 0x93C102E0, (0x3BC30000,
         0xFFFF0000), 0x387E0068, 0x93A102DC, 0x3BA00000, 0x938102D8, 0x3B840000, None, (0x800D0000, 0xFFFF0000),
         0x2C000000, 0x41820040, None, (0x908D0000, 0xFFFF0000), 0x38000000, (0x906D0000, 0xFFFF0000),
         (0x900D0000, 0xFFFF0000), 0x801E00C4, 0x901E00B8, 0x801E00C8, 0x901E00BC, 0x801E00CC, 0x901E00C0,
         (0x800D0000, 0xFFFF0000), 0x2C000001, 0x40820008, 0x63BD0008, 0x38000000, (0x900D0000, 0xFFFF0000),
         0x3C60CC00, (0x900D0000, 0xFFFF0000), 0x80036000, 0x7004002A, 0x70030054, 0x5480083C, 0x7C630038,
         0x54600673, 0x41820008, 0x63BD0008, 0x546006F7, 0x41820008, 0x63BD0001, 0x5460077B, 0x41820008,
         0x63BD0002, 0x281D0000, 0x4182000C, 0x38000000, (0x900D0000, 0xFFFF0000), 0x7C602378, 0x3FE0CC00,
         0x901F6000, (0x800D0000, 0xFFFF0000), 0x28000000, 0x4182009C, None, 0x3CA08000, (0x80ED0000,
         0xFFFF0000), 0x80C500F8, 0x3CA01062, 0x38A54DD3, (0x810D0000, 0xFFFF0000), 0x54C6F0BE, 0x7CA53016,
         0x54A5D1BE, 0x1CA500C8, 0x7CC82010, 0x7C671910, 0x38000000, 0x6C648000, 0x6C038000, 0x7C053010,
         0x7C632110, 0x7C642110, 0x7C6300D1, 0x41820048, 0x841F6004, 0x5403077A, 0x54000F7A, 0x7C600038,
         0x5400077B, 0x41820024, (0x818D0000, 0xFFFF0000), 0x280C0000, 0x41820010, 0x7D8803A6, 0x38600004,
         0x4E800021, 0x38000000, (0x900D0000, 0xFFFF0000), 0x801F0000, 0x901F0000, 0x48000058, (0x800D0000,
         0xFFFF0000), 0x2C000000, 0x41820040, 0x3C60CC00, 0x38A36000, 0x84050004, 0x540407BC, 0x5403077A,
         0x54000F7A, 0x7C630038, 0x5460077B, 0x41820008, 0x63BD0004, 0x7C602378, 0x90050000, 0x38000000,
         (0x900D0000, 0xFFFF0000), 0x48000010, 0x3C60CC00, 0x38000000, 0x90036004, 0x57A00739, 0x41820014,
         (0x800D0000, 0xFFFF0000), 0x2C000000, 0x40820008, 0x57BD0776, 0x57A007FF, 0x41820080, (0x800D0000,
         0xFFFF0000), 0x1C000014, 0x7C7E002E, 0x2C030001, 0x40820030, (0x806D0000, 0xFFFF0000), 0x7CDE0214,
         0x38030001, (0x900D0000, 0xFFFF0000), 0x80660004, 0x80860008, 0x80A6000C, 0x80C60010, None, 0x38000001,
         0x48000034, 0x2C030002, 0x40820028, (0x806D0000, 0xFFFF0000), 0x7C9E0214, 0x38030001, (0x900D0000,
         0xFFFF0000), 0x8064000C, 0x80840010, None, 0x38000001, 0x48000008, 0x38000000, 0x2C000000, 0x41820018,
         0x48000064, 0x3800FFFF, 0x901E0000, 0x38000000, (0x900D0000, 0xFFFF0000), 0x38610010, None, 0x38610010,
         None, 0x281D0000, 0x4182002C, (0x818D0000, 0xFFFF0000), 0x38000000, 0x280C0000, (0x900D0000,
         0xFFFF0000), 0x41820010, 0x7D8803A6, 0x387D0000, 0x4E800021, 0x38000000, (0x900D0000, 0xFFFF0000),
         0x38610010, None, 0x7F83E378, None, 0x800102EC, 0x83E102E4, 0x83C102E0, 0x83A102DC, 0x838102D8,
         0x382102E8, 0x7C0803A6, 0x4E800020),
        (0x7C0802A6, (0x3C600000, 0xFFFF0000), 0x90010004, 0x9421FD18, 0x93E102E4, 0x93C102E0, (0x3BC30000,
         0xFFFF0000), 0x387E0068, 0x93A102DC, 0x3BA00000, 0x938102D8, 0x3B840000, None, (0x800D0000, 0xFFFF0000),
         0x2C000000, 0x41820040, None, (0x908D0000, 0xFFFF0000), 0x38000000, (0x906D0000, 0xFFFF0000),
         (0x900D0000, 0xFFFF0000), 0x801E00C4, 0x901E00B8, 0x801E00C8, 0x901E00BC, 0x801E00CC, 0x901E00C0,
         (0x800D0000, 0xFFFF0000), 0x2C000001, 0x40820008, 0x63BD0008, 0x38000000, (0x900D0000, 0xFFFF0000),
         0x3C60CC00, (0x900D0000, 0xFFFF0000), 0x80036000, 0x7004002A, 0x70030054, 0x5480083C, 0x7C630038,
         0x54600673, 0x41820008, 0x63BD0008, 0x546006F7, 0x41820008, 0x63BD0001, 0x5460077B, 0x41820008,
         0x63BD0002, 0x281D0000, 0x4182000C, 0x38000000, (0x900D0000, 0xFFFF0000), 0x7C602378, 0x3FE0CC00,
         0x901F6000, (0x800D0000, 0xFFFF0000), 0x28000000, 0x4182009C, None, 0x3CA08000, (0x80ED0000,
         0xFFFF0000), 0x80C500F8, 0x3CA01062, 0x38A54DD3, (0x810D0000, 0xFFFF0000), 0x54C6F0BE, 0x7CA53016,
         0x54A5D1BE, 0x1CA500C8, 0x7CC82010, 0x7C671910, 0x38000000, 0x6C648000, 0x6C038000, 0x7C053010,
         0x7C632110, 0x7C642110, 0x7C6300D1, 0x41820048, 0x841F6004, 0x5403077A, 0x54000F7A, 0x7C600038,
         0x5400077B, 0x41820024, (0x818D0000, 0xFFFF0000), 0x280C0000, 0x41820010, 0x7D8803A6, 0x38600004,
         0x4E800021, 0x38000000, (0x900D0000, 0xFFFF0000), 0x801F0000, 0x901F0000, 0x48000058, (0x800D0000,
         0xFFFF0000), 0x2C000000, 0x41820040, 0x3C60CC00, 0x38A36000, 0x84050004, 0x540407BC, 0x5403077A,
         0x54000F7A, 0x7C630038, 0x5460077B, 0x41820008, 0x63BD0004, 0x7C602378, 0x90050000, 0x38000000,
         (0x900D0000, 0xFFFF0000), 0x48000010, 0x3C60CC00, 0x38000000, 0x90036004, 0x57A00739, 0x41820014,
         (0x800D0000, 0xFFFF0000), 0x2C000000, 0x40820008, 0x57BD0776, 0x57A007FF, 0x41820080, (0x800D0000,
         0xFFFF0000), 0x1C000014, 0x7C7E002E, 0x2C030001, 0x40820030, (0x806D0000, 0xFFFF0000), 0x7CDE0214,
         0x38030001, (0x900D0000, 0xFFFF0000), 0x80660004, 0x80860008, 0x80A6000C, 0x80C60010, None, 0x38000001,
         0x48000034, 0x2C030002, 0x40820028, (0x806D0000, 0xFFFF0000), 0x7C9E0214, 0x38030001, (0x900D0000,
         0xFFFF0000), 0x8064000C, 0x80840010, None, 0x38000001, 0x48000008, 0x38000000, 0x2C000000, 0x41820018,
         0x48000064, 0x3800FFFF, 0x901E0000, 0x38000000, (0x900D0000, 0xFFFF0000), 0x38610010, None, 0x38610010,
         None, 0x281D0000, 0x4182002C, (0x818D0000, 0xFFFF0000), 0x38000000, 0x280C0000, (0x900D0000,
         0xFFFF0000), 0x41820010, 0x7D8803A6, 0x387D0000, 0x4E800021, 0x38000000, (0x900D0000, 0xFFFF0000),
         0x38610010, None, 0x7F83E378, None, 0x800102EC, 0x83E102E4, 0x83C102E0, 0x7C0803A6, 0x83A102DC,
         0x838102D8, 0x382102E8, 0x4E800020),
    ),
    # The Wii's IPC library reaches the IOS link's registers (0xCD000000) only through these two
    # accessors (ipcMain.c: __IPCRegs[reg]); the same 4 words in every Wii game seen. Not in the
    # reference pack (its libraries are the PREFIXES above); runtime/hw/native_ipc.cpp
    'IPCReadReg': (0x5460103A, 0x3C60CD00, 0x7C63002E, 0x4E800020),    # (slwi r0,r3,2; lis r3,0xCD00; lwzx r3,r3,r0)
    'IPCWriteReg': (0x5460103A, 0x3C60CD00, 0x7C83012E, 0x4E800020),   # (stwx r4,r3,r0)
    # its interrupt handlers (Brawl's build: Brawl, Mario Kart Wii, Black Knight; IpcReplyHandler also
    # Super Paper Mario, Zero Gravity, Excite Truck): the request queue's and the small-data
    # variables' addresses masked; runtime/hw/native_ipc.cpp
    # (three builds: Brawl's; the later one of Super Paper Mario, Zero Gravity, Excite Truck, which
    # notes a reboot request when it sends it; Donkey Kong Country Returns', a 48-entry queue)
    'IPCInterruptHandler': ((
        0x9421FFF0, 0x7C0802A6, 0x90010014, 0x93E1000C, 0x7C9F2378, 0x93C10008, 0x7C7E1B78, 0x38600001, None,
        0x70600014, 0x28000014, 0x40820010, 0x7FC3F378, 0x7FE4FB78, None, 0x38600001, None, 0x70600022, 0x28000022,
        0x40820148, 0x38600001, None, 0x546006B6, 0x38600001, 0x60040002, None, 0x3C004000, 0x3C60CD00, 0x90030030,
        (0x83ED0000, 0xFFFF0000), 0x2C1F0001, 0x40800010, 0x3BFF0001, (0x93ED0000, 0xFFFF0000), None, 0x2C1F0000,
        0x40810104, (0x800D0000, 0xFFFF0000), 0x2C000000, 0x41820038, (0x806D0000, 0xFFFF0000), 0x38000000,
        0x90030004, (0x806D0000, 0xFFFF0000), (0x900D0000, 0xFFFF0000), 0x3863002C, None, 0x38600001, None,
        0x546006B6, 0x38600001, 0x60040008, None, (0x3C800000, 0xFFFF0000), (0x38640000, 0xFFFF0000),
        (0x80840000, 0xFFFF0000), 0x80030004, 0x7C002040, 0x4080000C, 0x7C040050, 0x48000010, 0x7C040050,
        0x7C000034, 0x5400D97E, 0x2C000000, 0x40820090, (0x3C600000, 0xFFFF0000), (0x38630000, 0xFFFF0000),
        (0x80030000, 0xFFFF0000), 0x5400103A, 0x7C630214, (0x80830000, 0xFFFF0000), 0x2C040000, 0x41820070,
        (0x80040000, 0xFFFF0000), 0x2C000000, 0x41820010, (0x806D0000, 0xFFFF0000), (0x38030000, 0xFFFF0000),
        (0x900D0000, 0xFFFF0000), 0x3C848000, 0x38600000, None, (0x3CE00000, 0xFFFF0000), (0x806D0000, 0xFFFF0000),
        (0x38C70000, 0xFFFF0000), (0x80870000, 0xFFFF0000), 0x80A60008, (0x38030000, 0xFFFF0000),
        (0x900D0000, 0xFFFF0000), (0x38840000, 0xFFFF0000), 0x38050001, 0x38600001, 0x5400073E,
        (0x90870000, 0xFFFF0000), 0x90060008, None, 0x546006B6, 0x38600001, 0x60040001, None, 0x80010014,
        0x83E1000C, 0x83C10008, 0x7C0803A6, 0x38210010, 0x4E800020),
        (0x9421FFF0, 0x7C0802A6, 0x90010014, 0x93E1000C, 0x7C9F2378, 0x93C10008, 0x7C7E1B78, 0x38600001, None,
         0x70600014, 0x28000014, 0x40820010, 0x7FC3F378, 0x7FE4FB78, None, 0x38600001, None, 0x70600022, 0x28000022,
         0x40820154, 0x38600001, None, 0x546006B6, 0x38600001, 0x60040002, None, 0x3C004000, 0x3C60CD00, 0x90030030,
         (0x83ED0000, 0xFFFF0000), 0x2C1F0001, 0x40800010, 0x3BFF0001, (0x93ED0000, 0xFFFF0000), None, 0x2C1F0000,
         0x40810110, (0x800D0000, 0xFFFF0000), 0x2C000000, 0x41820038, (0x806D0000, 0xFFFF0000), 0x38000000, 0x90030004,
         (0x806D0000, 0xFFFF0000), (0x900D0000, 0xFFFF0000), 0x3863002C, None, 0x38600001, None, 0x546006B6, 0x38600001,
         0x60040008, None, (0x3C800000, 0xFFFF0000), (0x38640000, 0xFFFF0000), (0x80840000, 0xFFFF0000), 0x80030004,
         0x7C002040, 0x4080000C, 0x7C040050, 0x48000010, 0x7C040050, 0x7C000034, 0x5400D97E, 0x2C000000, 0x4082009C,
         (0x3C600000, 0xFFFF0000), (0x38630000, 0xFFFF0000), (0x80030000, 0xFFFF0000), 0x5400103A, 0x7C630214,
         (0x80830000, 0xFFFF0000), 0x2C040000, 0x4182007C, (0x80040000, 0xFFFF0000), 0x2C000000, 0x4182001C, (0x806D0000,
         0xFFFF0000), 0x38000001, (0x900D0000, 0xFFFF0000), 0x3803FFFF, (0x908D0000, 0xFFFF0000), (0x900D0000,
         0xFFFF0000), 0x3C848000, 0x38600000, None, (0x3CE00000, 0xFFFF0000), (0x806D0000, 0xFFFF0000), (0x38C70000,
         0xFFFF0000), (0x80870000, 0xFFFF0000), 0x80A60008, (0x38030000, 0xFFFF0000), (0x900D0000, 0xFFFF0000),
         (0x38840000, 0xFFFF0000), 0x38050001, 0x38600001, 0x5400073E, (0x90870000, 0xFFFF0000), 0x90060008, None,
         0x546006B6, 0x38600001, 0x60040001, None, 0x80010014, 0x83E1000C, 0x83C10008, 0x7C0803A6, 0x38210010, 0x4E800020),
        (0x9421FFF0, 0x7C0802A6, 0x90010014, 0x93E1000C, 0x7C9F2378, 0x93C10008, 0x7C7E1B78, 0x38600001, None,
         0x70600014, 0x28000014, 0x40820010, 0x7FC3F378, 0x7FE4FB78, None, 0x38600001, None, 0x70600022, 0x28000022,
         0x4082015C, 0x38600001, None, 0x546006B6, 0x38600001, 0x60040002, None, 0x3C60CD00, 0x3C004000, 0x90030030,
         (0x83ED0000, 0xFFFF0000), 0x2C1F0001, 0x40800010, 0x3BFF0001, (0x93ED0000, 0xFFFF0000), None, 0x2C1F0000,
         0x40810118, (0x800D0000, 0xFFFF0000), 0x2C000000, 0x41820038, (0x806D0000, 0xFFFF0000), 0x38000000, 0x90030004,
         (0x806D0000, 0xFFFF0000), (0x900D0000, 0xFFFF0000), 0x3863002C, None, 0x38600001, None, 0x546006B6, 0x38600001,
         0x60040008, None, (0x3C800000, 0xFFFF0000), (0x38640000, 0xFFFF0000), (0x80840000, 0xFFFF0000), 0x80030004,
         0x7C002040, 0x4080000C, 0x7C040050, 0x48000010, 0x7C040050, 0x7C000034, 0x5400D97E, 0x2C000000, 0x408200A4,
         (0x3C600000, 0xFFFF0000), (0x38630000, 0xFFFF0000), 0x80030008, 0x5400103A, 0x7C630214, 0x80830010, 0x2C040000,
         0x41820084, 0x80040028, 0x2C000000, 0x41820010, (0x806D0000, 0xFFFF0000), 0x3803FFFF, (0x900D0000, 0xFFFF0000),
         0x3C848000, 0x38600000, None, (0x3D000000, 0xFFFF0000), 0x3C60AAAB, (0x38E80000, 0xFFFF0000), (0x80880000,
         0xFFFF0000), 0x80C70008, 0x38A3AAAB, 0x38040001, (0x806D0000, 0xFFFF0000), 0x38C60001, (0x90080000, 0xFFFF0000),
         0x7C853016, 0x3803FFFF, (0x900D0000, 0xFFFF0000), 0x38600001, 0x5484D97E, 0x1C040030, 0x7C003050, 0x90070008,
         None, 0x546006B6, 0x38600001, 0x60040001, None, 0x80010014, 0x83E1000C, 0x83C10008, 0x7C0803A6, 0x38210010,
         0x4E800020)),
    # (two builds: the later one, Donkey Kong Country Returns', with words 19 and 20 swapped)
    'IpcReplyHandler': ((
        0x9421FD20, 0x7C0802A6, 0x38600002, 0x900102E4, 0x93E102DC, 0x93C102D8, 0x7C9E2378, 0x93A102D4,
         0x938102D0, None, 0x2C030000, 0x4182020C, 0x3FE38000, 0x38600001, None, 0x546006B6, 0x38600001,
         0x60040004, None, 0x3C004000, 0x3C60CD00, 0x90030030, 0x7FE3FB78, 0x38800020, None, 0x801F0008,
         0x2C000006, 0x41820054, 0x40800010, 0x2C000003, 0x41820014, 0x48000140, 0x2C000008, 0x40800138,
         0x48000070, 0x807F000C, 0x2C030000, 0x4182000C, 0x3C038000, 0x48000008, 0x38000000, 0x901F000C,
         0x809F0004, 0x2C040000, 0x4081010C, 0x807F000C, None, 0x48000100, 0x807F0018, 0x2C030000, 0x4182000C,
         0x3C038000, 0x48000008, 0x38000000, 0x901F0018, 0x807F0010, 0x809F0014, None, 0x807F0018, 0x809F001C,
         None, 0x480000C8, 0x807F0018, 0x2C030000, 0x4182000C, 0x3C638000, 0x48000008, 0x38600000, 0x907F0018,
         0x809F0010, 0x801F0014, 0x7C040214, 0x54041838, None, 0x3B800000, 0x3BA00000, 0x48000044, 0x807F0018,
         0x7C63E82E, 0x2C030000, 0x4182000C, 0x3C038000, 0x48000008, 0x38000000, 0x807F0018, 0x7C03E92E,
         0x807F0018, 0x7C83EA14, 0x7C63E82E, 0x80840004, None, 0x3B9C0001, 0x3BBD0008, 0x807F0010, 0x801F0014,
         0x7C030214, 0x7C1C0040, 0x4180FFB0, (0x800D0000, 0xFFFF0000), 0x2C000000, 0x4182002C, (0x800D0000,
         0xFFFF0000), 0x7C00F840, 0x40820020, (0x806D0000, 0xFFFF0000), 0x38000000, (0x900D0000, 0xFFFF0000),
         0x2C030001, 0x4080000C, 0x38030001, (0x900D0000, 0xFFFF0000), 0x801F0020, 0x2C000000, 0x41820048,
         0x38610008, None, 0x38610008, None, 0x819F0020, 0x807F0004, 0x809F0024, 0x7D8903A6, 0x4E800421,
         0x38610008, None, 0x7FC3F378, None, (0x806D0000, 0xFFFF0000), 0x7FE4FB78, None, 0x4800000C, 0x387F002C,
         None, 0x38600001, None, 0x546006B6, 0x38600001, 0x60040008, None, 0x809F0008, 0x7FE3FB78, None,
         0x800102E4, 0x83E102DC, 0x83C102D8, 0x83A102D4, 0x838102D0, 0x7C0803A6, 0x382102E0, 0x4E800020),
        (0x9421FD20, 0x7C0802A6, 0x38600002, 0x900102E4, 0x93E102DC, 0x93C102D8, 0x7C9E2378, 0x93A102D4,
         0x938102D0, None, 0x2C030000, 0x4182020C, 0x3FE38000, 0x38600001, None, 0x546006B6, 0x38600001,
         0x60040004, None, 0x3C60CD00, 0x3C004000, 0x90030030, 0x7FE3FB78, 0x38800020, None, 0x801F0008,
         0x2C000006, 0x41820054, 0x40800010, 0x2C000003, 0x41820014, 0x48000140, 0x2C000008, 0x40800138,
         0x48000070, 0x807F000C, 0x2C030000, 0x4182000C, 0x3C038000, 0x48000008, 0x38000000, 0x901F000C,
         0x809F0004, 0x2C040000, 0x4081010C, 0x807F000C, None, 0x48000100, 0x807F0018, 0x2C030000, 0x4182000C,
         0x3C038000, 0x48000008, 0x38000000, 0x901F0018, 0x807F0010, 0x809F0014, None, 0x807F0018, 0x809F001C,
         None, 0x480000C8, 0x807F0018, 0x2C030000, 0x4182000C, 0x3C638000, 0x48000008, 0x38600000, 0x907F0018,
         0x809F0010, 0x801F0014, 0x7C040214, 0x54041838, None, 0x3B800000, 0x3BA00000, 0x48000044, 0x807F0018,
         0x7C63E82E, 0x2C030000, 0x4182000C, 0x3C038000, 0x48000008, 0x38000000, 0x807F0018, 0x7C03E92E,
         0x807F0018, 0x7C83EA14, 0x7C63E82E, 0x80840004, None, 0x3B9C0001, 0x3BBD0008, 0x807F0010, 0x801F0014,
         0x7C030214, 0x7C1C0040, 0x4180FFB0, (0x800D0000, 0xFFFF0000), 0x2C000000, 0x4182002C, (0x800D0000,
         0xFFFF0000), 0x7C00F840, 0x40820020, (0x806D0000, 0xFFFF0000), 0x38000000, (0x900D0000, 0xFFFF0000),
         0x2C030001, 0x4080000C, 0x38030001, (0x900D0000, 0xFFFF0000), 0x801F0020, 0x2C000000, 0x41820048,
         0x38610008, None, 0x38610008, None, 0x819F0020, 0x807F0004, 0x809F0024, 0x7D8903A6, 0x4E800421,
         0x38610008, None, 0x7FC3F378, None, (0x806D0000, 0xFFFF0000), 0x7FE4FB78, None, 0x4800000C, 0x387F002C,
         None, 0x38600001, None, 0x546006B6, 0x38600001, 0x60040008, None, 0x809F0008, 0x7FE3FB78, None,
         0x800102E4, 0x83E102DC, 0x83C102D8, 0x83A102D4, 0x838102D0, 0x7C0803A6, 0x382102E0, 0x4E800020)),
    # Two static functions the reference pack can't name (their names have no library prefix;
    # tools/native_layers.py LAYER_STATICS gives them their layer): VI's getCurrentFieldEvenOdd
    # (vi.c; the current timing's address in small data, masked), the same in 22 GameCube games,
    # and the DVD library's Read (dvdlow.c: the DI read command and its timeout alarm; small-data
    # variables, the alarm's block and the timeout handler's address masked), the same in 21.
    # runtime/hw/native_vi.cpp, native_dvd.cpp
    'getCurrentFieldEvenOdd': (0x3C60CC00, 0x38E32000, 0xA407002C, 0x38832000, 0x5405057E, 0xA0070000, 0x7CA62B78,
                               0xA064002E, 0x5405057E, 0x7C062840, 0x5463057E, 0x4082FFE8, (0x80CD0000, 0xFFFF0000),
                               0x3805FFFF, 0x3883FFFF, 0xA066001A, 0x5405083C, 0xA0060018, 0x7C641B96, 0x7C651A14,
                               0x7C030040, 0x4080000C, 0x38600001, 0x4E800020, 0x38600000, 0x4E800020),
    'Read': ((0x7C0802A6, 0x90010004, 0x38000000, 0x9421FFD8, 0x93E10024, 0x93C10020, 0x3BC50000, 0x93A1001C,
             0x3BA40000, 0x93810018, 0x3B830000, (0x900D0000, 0xFFFF0000), 0x38000001, (0x90CD0000, 0xFFFF0000),
             (0x3CC00000, 0xFFFF0000), (0x3BE60000, 0xFFFF0000), (0x900D0000, 0xFFFF0000), None, (0x908D0000,
             0xFFFF0000), 0x3C80CC00, 0x3C0000A0, (0x906D0000, 0xFFFF0000), 0x38846000, 0x3C60A800, 0x90640008,
             0x57C3F0BE, 0x7C1D0040, 0x9064000C, 0x38000003, 0x93A40010, 0x93840014, 0x93A40018, (0x93AD0000,
             0xFFFF0000), 0x9004001C, 0x40810038, 0x3C608000, 0x800300F8, 0x387F0068, 0x5400F0BE, 0x1FC00014,
             None, (0x3C600000, 0xFFFF0000), (0x38E30000, 0xFFFF0000), 0x38DE0000, 0x387F0068, 0x38A00000, None,
             0x48000034, 0x3C608000, 0x800300F8, 0x387F0068, 0x5400F0BE, 0x1FC0000A, None, (0x3C600000,
             0xFFFF0000), (0x38E30000, 0xFFFF0000), 0x38DE0000, 0x387F0068, 0x38A00000, None, 0x8001002C,
             0x83E10024, 0x83C10020, 0x83A1001C, 0x83810018, 0x38210028, 0x7C0803A6, 0x4E800020),
             # (the 2001-2002 SDKs': its epilogue's mtlr first)
             (0x7C0802A6, 0x90010004, 0x38000000, 0x9421FFD8, 0x93E10024, 0x93C10020, 0x3BC50000, 0x93A1001C,
             0x3BA40000, 0x93810018, 0x3B830000, (0x900D0000, 0xFFFF0000), 0x38000001, (0x90CD0000, 0xFFFF0000),
             (0x3CC00000, 0xFFFF0000), (0x3BE60000, 0xFFFF0000), (0x900D0000, 0xFFFF0000), None, (0x908D0000,
             0xFFFF0000), 0x3C80CC00, 0x3C0000A0, (0x906D0000, 0xFFFF0000), 0x38846000, 0x3C60A800, 0x90640008,
             0x57C3F0BE, 0x7C1D0040, 0x9064000C, 0x38000003, 0x93A40010, 0x93840014, 0x93A40018, (0x93AD0000,
             0xFFFF0000), 0x9004001C, 0x40810038, 0x3C608000, 0x800300F8, 0x387F0068, 0x5400F0BE, 0x1FC00014,
             None, (0x3C600000, 0xFFFF0000), (0x38E30000, 0xFFFF0000), 0x38DE0000, 0x387F0068, 0x38A00000, None,
             0x48000034, 0x3C608000, 0x800300F8, 0x387F0068, 0x5400F0BE, 0x1FC0000A, None, (0x3C600000,
             0xFFFF0000), (0x38E30000, 0xFFFF0000), 0x38DE0000, 0x387F0068, 0x38A00000, None, 0x8001002C,
             0x83E10024, 0x83C10020, 0x7C0803A6, 0x83A1001C, 0x83810018, 0x38210028, 0x4E800020)),
}


def _word_is(w, want):
    """An EXACT code word: the word itself, None for any bl (a call, whose offset differs), or
    (value, mask) for a word whose other bits differ by game (an address's halves)."""
    if want is None:
        return w >> 26 == 18 and w & 1 == 1
    if isinstance(want, tuple):
        return w & want[1] == want[0]
    return w == want


def _exact(g, have):
    """{address: name} of EXACT's functions the game has once (and the hash didn't name)."""
    hits = {}
    for f in g.funcs:
        n = (f['end'] - f['start']) // 4
        for name, code in EXACT.items():
            for c in (code if isinstance(code[0], tuple) else (code,)):   # (one build's code, or several)
                # (n can be shorter: the analysis sometimes splits a function where a later part
                # of it is also reached from elsewhere; Star Fox Adventures' __DVDInterruptHandler
                # is 153 words of its 189 there. The code is still compared in full)
                if len(c) // 2 <= n <= len(c) and \
                        all(_word_is(g.dol.read32(f['start'] + 4 * i), w) for i, w in enumerate(c)):
                    hits.setdefault(name, []).append(f['start'])
    return {a[0]: name for name, a in hits.items() if len(a) == 1 and name not in have}


def _sda_holds_pe_base(g, d):
    """Whether some function stores the pixel engine's register base into small-data word d:
    "lis rB,0xCC00 (or 0xCD00) ... addi rS,rB,0x1000 ... stw rS,d(r13)" within a few
    instructions, as GXInit sets __peReg (it isn't in the DOL's initialised data)."""
    for f in g.funcs:
        ws = g.words(f['start'])
        for i, w in enumerate(ws):
            if w >> 26 != 36 or (w >> 16) & 31 != 13 or w & 0xFFFF != d:   # stw rS,d(r13)
                continue
            rs = (w >> 21) & 31
            for j in range(i - 1, max(-1, i - 9), -1):
                a = ws[j]
                if a >> 26 == 14 and (a >> 21) & 31 == rs and a & 0xFFFF == 0x1000:   # addi rS,rB,0x1000
                    rb = (a >> 16) & 31
                    if any(x >> 26 == 15 and (x >> 21) & 31 == rb and (x >> 16) & 31 == 0 and x & 0xFFFF in (0xCC00, 0xCD00)
                           for x in ws[max(0, j - 8):j]):   # lis rB,0xCC00
                        return True
                    break
    return False


def _pe_token(g, have):
    """{address: 'GXReadDrawSync'} for the game's one "lwz r3,d(r13); lhz r3,14(r3); blr" whose
    small-data word d holds the pixel engine's register base (__peReg, set to 0xCC001000 by
    GXInit: _sda_holds_pe_base): the PE's token register (0x0E), which is GXReadDrawSync. Too
    short for the hash, and its offset differs per game (Xenoblade Chronicles polls it some
    130,000 times in a 45 s boot, Call of Duty some 65,000; runtime/gx/native_gx.cpp)."""
    if 'GXReadDrawSync' in have:
        return {}
    hits = []
    for f in g.funcs:
        if (f['end'] - f['start']) // 4 != 3:
            continue
        w0, w1, w2 = (g.dol.read32(f['start'] + 4 * i) for i in range(3))
        if w0 >> 16 == 0x806D and w1 == 0xA063000E and w2 == 0x4E800020 and _sda_holds_pe_base(g, w0 & 0xFFFF):
            hits.append(f['start'])
    return {hits[0]: 'GXReadDrawSync'} if len(hits) == 1 else {}


def _breakpoints(g, names):
    """{address: name} for GXEnableBreakPt and GXDisableBreakPt, named by what they do (their
    code differs by SDK build and they call small helpers or not, so neither the hash nor one
    exact shape names them): with interrupts off (the first call is OSDisableInterrupts),
    GXEnableBreakPt(void* bp) writes bp's halves to the command processor's breakpoint registers
    (sth rA,60(rB) and sth rC,62(rB): CP 0x3C/0x3E, rA the argument or the register it was
    copied to) and keeps bp in a small-data word (__GXCurrentBP: stw rA,d(r13)); GXDisableBreakPt
    stores to that same word without touching 0x3C, and writes the CP control register (sth
    rX,2(rB)). Each only when the game has exactly one (runtime/gx/native_gx.cpp makes them
    native; Excite Truck writes the CP's control register some 32,000 times in 45 s through them).
    names: what the game's functions are named so far."""
    have = set(names.values())
    dis_ints = {a for a, n in names.items() if n == 'OSDisableInterrupts'}
    if not dis_ints or ('GXEnableBreakPt' in have and 'GXDisableBreakPt' in have):
        return {}

    def first_call_is_dis(start, ws):
        for i, w in enumerate(ws):
            if w >> 26 == 18 and w & 1:
                li = w & 0x03FFFFFC
                li = li - 0x04000000 if li & 0x02000000 else li
                return ((start + 4 * i + li) & 0xFFFFFFFF) in dis_ints
        return False

    enables, bp_word = [], {}
    for f in g.funcs:
        ws = g.words(f['start'])
        if len(ws) > 60 or not first_call_is_dis(f['start'], ws):
            continue
        # the argument and the registers it is copied to (or rD,r3,r3 / addi rD,r3,0)
        arg = {3}
        for w in ws:
            op = w >> 26
            if op == 31 and (w >> 1) & 0x3FF == 444 and (w >> 21) & 31 in arg and (w >> 21) & 31 == (w >> 11) & 31:
                arg.add((w >> 16) & 31)
            if op == 14 and w & 0xFFFF == 0 and (w >> 16) & 31 in arg:
                arg.add((w >> 21) & 31)
        lo = any(w >> 26 == 44 and w & 0xFFFF == 60 and (w >> 21) & 31 in arg for w in ws)
        hi = any(w >> 26 == 44 and w & 0xFFFF == 62 for w in ws)
        keep = [w & 0xFFFF for w in ws if w >> 26 == 36 and (w >> 16) & 31 == 13 and (w >> 21) & 31 in arg]
        if lo and hi and len(keep) == 1:
            enables.append(f['start'])
            bp_word[f['start']] = keep[0]
    out = {}
    if len(enables) != 1:
        return out
    if 'GXEnableBreakPt' not in have:
        out[enables[0]] = 'GXEnableBreakPt'
    d = bp_word[enables[0]]
    disables = []
    for f in g.funcs:
        ws = g.words(f['start'])
        if f['start'] == enables[0] or len(ws) > 40 or not first_call_is_dis(f['start'], ws):
            continue
        if any(w >> 26 == 44 and w & 0xFFFF in (60, 62) for w in ws):
            continue
        if any(w >> 26 == 36 and (w >> 16) & 31 == 13 and w & 0xFFFF == d for w in ws) and \
           any(w >> 26 == 44 and w & 0xFFFF == 2 for w in ws):
            disables.append(f['start'])
    if len(disables) == 1 and 'GXDisableBreakPt' not in have:
        out[disables[0]] = 'GXDisableBreakPt'
    return out


def _set_gp_fifo(g, names):
    """{address: 'GXSetGPFifo'} named by what it does when the hash didn't name it (Pokemon XD's
    turns the breakpoint off for a moment, unlike the 94-word build the hash knows; XD calls it
    for every display list it records, some 8,000 times in 45 s): with interrupts off (first call
    OSDisableInterrupts), it writes all fourteen halves of the command processor's FIFO
    registers (sth to 0x20-0x3A of a register base), keeps its argument in a small-data word
    (GPFifo: stw rA,d(r13), rA the argument or its copy) and compares another small-data word
    with that one (CPUFifo == GPFifo: lwz / lwz d / cmplw). Only when the game has exactly one."""
    if 'GXSetGPFifo' in names.values():
        return {}
    dis_ints = {a for a, n in names.items() if n == 'OSDisableInterrupts'}
    want = set(range(32, 60, 2))
    hits = []
    for f in g.funcs:
        ws = g.words(f['start'])
        if not 60 <= len(ws) <= 140:
            continue
        first = next((i for i, w in enumerate(ws) if w >> 26 == 18 and w & 1), None)
        if first is None:
            continue
        li = ws[first] & 0x03FFFFFC
        li = li - 0x04000000 if li & 0x02000000 else li
        if ((f['start'] + 4 * first + li) & 0xFFFFFFFF) not in dis_ints:
            continue
        if not want <= {w & 0xFFFF for w in ws if w >> 26 == 44}:
            continue
        arg = {3}
        for w in ws:
            if w >> 26 == 31 and (w >> 1) & 0x3FF == 444 and (w >> 21) & 31 in arg and (w >> 21) & 31 == (w >> 11) & 31:
                arg.add((w >> 16) & 31)
        keep = {w & 0xFFFF for w in ws if w >> 26 == 36 and (w >> 16) & 31 == 13 and (w >> 21) & 31 in arg}
        cmp = any(ws[i] >> 26 == 32 and (ws[i] >> 16) & 31 == 13 and ws[i] & 0xFFFF in keep and
                  ws[i + 1] >> 26 == 31 and (ws[i + 1] >> 1) & 0x3FF == 32
                  for i in range(len(ws) - 1))   # lwz r0,GPFifo(r13); cmplw
        if len(keep) == 1 and cmp:
            hits.append(f['start'])
    return {hits[0]: 'GXSetGPFifo'} if len(hits) == 1 else {}


def write_names(names, path):
    with open(path, 'w', encoding='utf-8', newline='\n') as fp:
        fp.write(''.join(f'{a:08X} {n}\n' for a, n in sorted(names.items())))


def make(hubs, refs, out=PACK):
    """The pack from reference games in hubs (each laid out games/<Name>/game/<ID>/sys/main.dol:
    a hub's games folder, or a folder of main.dol files copied out of discs that aren't
    installed)."""
    dols = {}
    for hub, name in [(h, n) for h in hubs for n in os.listdir(h)]:
        gd = os.path.join(hub, name, 'game')
        if os.path.isdir(gd):
            for gid in os.listdir(gd):
                p = os.path.join(gd, gid, 'sys', 'main.dol')
                if os.path.exists(p):
                    dols[gid] = p
    names_by_key, conflict, made_from = {}, set(), []
    work = os.path.join(os.path.dirname(TOOLS), 'out', 'sdk_lib_refs')
    os.makedirs(work, exist_ok=True)
    for spec in refs:
        label, gid, sym = spec.split('=', 2)
        if gid not in dols:
            sys.exit(f'sdk_libs: reference {label}: {gid} is in none of {", ".join(hubs)}')
        names = read_symbols(sym)
        fj = os.path.join(work, f'{gid}.functions.json')
        seeds = os.path.join(work, f'{gid}.seeds.json')
        json.dump(sorted(names), open(seeds, 'w'))
        subprocess.run([sys.executable, os.path.join(TOOLS, 'analyze.py'), dols[gid], '-', fj, seeds], check=True,
                       capture_output=True)
        g = sdk_find.Game(label, dols[gid], fj)
        n = 0
        for a, nm in names.items():
            if a not in g.index:
                continue
            k = g.key(a)
            if g.key_count(k) != 1:   # (code the game has more than once: no use as a reference)
                continue
            if names_by_key.get(k, nm) != nm:
                conflict.add(k)
            names_by_key[k] = nm
            n += 1
        made_from.append(f'{label} {gid}: {n} functions')
        print(f'sdk_libs: {label} ({gid}, {g.build or "no SDK string"}): {n} of {len(names)} library functions')
    pack = {k: v for k, v in sorted(names_by_key.items()) if k not in conflict}
    json.dump({'_comment': 'SDK library functions by the hash of their normalized code (tools/sdk_libs.py make; '
                           'tools/sdk_find.py code_hash): names only, no game code.',
               'references': made_from, 'functions': pack}, open(out, 'w'), indent=0)
    print(f'sdk_libs: {len(pack)} functions in {out} ({len(conflict)} hashes left out: two names)')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='cmd', required=True)
    f = sub.add_parser('find')
    f.add_argument('dol')
    f.add_argument('functions')
    f.add_argument('--out')
    m = sub.add_parser('make')
    m.add_argument('--hub', action='append', required=True, help='hub games folder (more than one: each)')
    m.add_argument('--ref', action='append', required=True)
    m.add_argument('--out', default=PACK)
    a = ap.parse_args()
    if a.cmd == 'make':
        make([os.path.abspath(h) for h in a.hub], a.ref, a.out)
        return 0
    names = find(a.dol, a.functions)
    if a.out:
        write_names(names, a.out)
    else:
        for ad, n in sorted(names.items()):
            print(f'{ad:08X} {n}')
    print(f'sdk_libs: {len(names)} library functions named', file=sys.stderr)
    return 0


if __name__ == '__main__':
    sys.exit(main())
