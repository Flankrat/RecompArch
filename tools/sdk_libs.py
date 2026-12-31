# SPDX-License-Identifier: GPL-3.0-or-later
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
import blood_library   # noqa: E402  (the slow part in Blood; falls back to what is here)
import blood_run   # noqa: E402
import native_layers   # noqa: E402
import sdk_find   # noqa: E402
from code_shape import CodeShape   # noqa: E402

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
    out.update(_without_dead_word(g, pack, set(out.values())))
    out.update(_exact(g, set(out.values())))
    out.update(_pe_token(g, set(out.values())))
    out.update(_breakpoints(g, out))
    out.update(_set_gp_fifo(g, out))
    out.update(_by_calls(g, out, _known_references(g)))
    return out


def _ends_in_a_dead_word(words):
    """Whether nothing runs a function's last word: a blr after a jump away (__OSReschedule,
    TRKResetBuffer) or a nop after an rfi (OSExceptionVector). The analysis counts it to the
    function since its version 5; the pack's hashes and EXACT's lengths were made without it."""
    if len(words) < 3:
        return False
    last, before = words[-1], words[-2]
    return (last == 0x4E800020 and (before == 0x4E800420 or before >> 26 == 18 and not before & 1)
            or last == 0x60000000 and before == 0x4C000064)


def _without_dead_word(g, pack, have):
    """{address: name} by the pack's hashes for functions that end in a dead word."""
    keys = {}
    for f in g.funcs:
        words = g.words(f['start'])
        if _ends_in_a_dead_word(words):
            keys.setdefault(sdk_find.code_hash(words[:-1]), []).append(f['start'])
    return {starts[0]: pack[k] for k, starts in keys.items()
            if k in pack and len(starts) == 1 and pack[k] not in have and not g.key_count(k)}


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


def _known_references(g):
    """{function start: who refers to it} when the Blood program can say (tools/native_layers.py asks for the same afterwards),
    else None. A program inside another one isn't in there."""
    if blood_run.program() is None or any(s.embedded for s in g.dol.text):
        return None
    return native_layers._uses(g.dol, g.funcs)[1]


def _calling(g, target, refs, right):
    """[start] of the functions that call target and for which right(start, targets of its calls in order).
    refs: _known_references, so that only those are looked at; None: every function is."""
    starts = [f['start'] for f in g.funcs]
    some = starts if refs is None else sorted(a for a in refs.get(target, ()) if isinstance(a, int))
    hits = [a for a in some if right(a, _bl_targets(g, a))]
    if blood_run.checking() and hits != [a for a in starts if right(a, _bl_targets(g, a))]:
        sys.exit('tools/sdk_libs.py: Blood and Python find different callers (RECOMP_BLOOD=check)')
    return hits


def _by_calls(g, names, refs=None):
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
    A target is named only when it has no name yet and the pattern holds exactly. refs: _known_references."""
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
        hits = _calling(g, ins, refs, lambda a, seq: free(a) and seq[:3] == [odi, ins, ori])
        if len(hits) == 1:
            out[hits[0]] = 'DSPAddTask'
    # OSFatal (OSFatal.c): stops the sound (__OSStopAudioSystem) and switches to its own fiber
    # (OSSwitchFiber) to draw the error screen; no other OS function does both. Its static
    # helpers (Halt, ConfigureVideo, which sets the video clock) then count as the OS's
    # (tools/native_layers.py library_helpers): Enter the Matrix's, unnamed in its SDK build
    stop, fib = by.get('__OSStopAudioSystem'), by.get('OSSwitchFiber')
    if 'OSFatal' not in by and None not in (stop, fib):
        hits = _calling(g, stop, refs, lambda a, seq: free(a) and stop in seq and fib in seq)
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
# functions, so the hash can't tell them apart: named by their own code instead (tools/code_shape.py:
# a hash that hides only the words listed with each build, one CodeShape per build), each only when the game has exactly one function with that code. The DSP library's mailbox
# checks differ only in the register they read (the SDK's dsp.c: 0xCC005000, the CPU's mail to
# the DSP, and 0xCC005004, the DSP's mail to the CPU), which the mask hides.
# The AI library's getters likewise: AIGetDMABytesLeft and AIGetDMALength differ only in the
# register (0xCC00503A, the blocks left; 0xCC005036, the length), both shifted to bytes
# (Brawl's, RVL SDK).
EXACT = {
    'DSPCheckMailToDSP': (CodeShape(4, '', 'ae4fc63c6f48b4aa4780f7d72d0d4be5'),),
    'DSPCheckMailFromDSP': (CodeShape(4, '', 'cf9ea172dbe050d433b32136a0bea65f'),),
    'AIGetDMABytesLeft': (CodeShape(4, '', '5f82456b08aeaed4607c4f1ded607206'),),
    'AIGetDMALength': (CodeShape(4, '', 'cf2a0ea4b7809acb9c10b4e51393d41e'),),
    # ((hi << 16) & mask) | (lo & 0xFFE0): too short to name by its hash (tools/native_layers.py
    # MIN_WORDS), so named by its code, in its two builds: the GameCube SDK's (base in a register,
    # mask 0x03FF0000: Chibi-Robo, TTYD, Star Fox Adventures) and the RVL SDK's (0x1FFF0000)
    # ARGetDMAStatus: (DSP control & 0x200) with interrupts off; its two calls
    # differ in every game. Rogue Leader's isn't named by its hash and polls it millions of
    # times from its own page-fault handler (its ARAM paging)
    'ARGetDMAStatus': (CodeShape(15, '4c 8c', '75dd595fd436c7cbd34a7e84d2bb4091'),),
    # DSPInit2: JAudio's own DSP boot (dspdriver), the hash's name in Pikmin and Luigi's Mansion;
    # Animal Crossing's is the same code scheduled differently, which the hash misses. Its
    # panic's message is an address of the game's (lis r4 / addi r3,r2 / addi r5,r4: masked).
    # native_init.cpp makes it native.
    'DSPInit2': (CodeShape(39, '6c 10c 22c 24c 27-29h 32c', '6d8b22985e6ca2fe08217b92d2a3a0a9'),),
    # GXGetGPStatus: the CP status into __GXData->cpStatus and five GXBools (lwz r9,__cpReg and
    # lwz r8,__GXData from r13 or r2, the field's offset: masked). Call of Duty 2's isn't named by
    # its hash; it polls it some 20 million times in a 30 s boot (runtime/gx/native_gx.cpp)
    'GXGetGPStatus': (
        CodeShape(20, '0-1s 3-4h 7h 10h 13h 16h', '7ea1233859a6d36f80f78c6a952238f2'),
        # an older GameCube SDK's build (Rogue Leader's): __GXData loaded again before each
        # field (into r8 once, then r3), 25 words; it polls it some 65,000 times in 45 s
        CodeShape(25, '0-1s 3h 4s 5h 8s 9h 12s 13h 16s 17h 20s 21h', 'dc788ccf7731bd1a6b7aaacbb402b6d7'),
    ),
    # GXSaveGPFifo: the GP's read pointer and distance from the CP into a FIFO object, and from the
    # PI its base, end and write pointer when linked (the GameCube SDK's; __cpReg, CPGPLinked and
    # __piReg in small data: masked). Not named by its hash; Pokemon XD calls it three times a frame
    'GXSaveGPFifo': (CodeShape(39, '5c 6h 12h 17h 20h 24h 28h 33c', '58f8af49c27691ebc969654e6b84f407'),),
    # __GXSaveCPUFifoAux (GXSaveCPUFifo's body after its GXFlush): the CPU's FIFO object's base,
    # end and write pointer from the PI, and its read pointer and distance from the CP when linked,
    # else the distance worked out (the GameCube SDK's; __piReg, CPGPLinked and __cpReg in small
    # data: masked). Not named by its hash; Pokemon XD calls it some 3,000 times a second
    # (two builds: the other one, Thousand-Year Door's, reads the CP's pointers through r5)
    '__GXSaveCPUFifoAux': (
        CodeShape(50, '5c 6h 10h 14h 19h 22h 28h 44c', '4af5b3101b9ddb663c084262c3dbc738'),
        CodeShape(50, '5c 6h 10h 14h 19h 22h 28h 44c', '30b151129158a0bdf58bf22f7711a2a7'),
    ),
    'AIGetDMAStartAddr': (
        CodeShape(7, '', '6eae839448740cee5e787fa3d4bfaeda'),
        CodeShape(6, '', 'e66820e4502edf4743ef101e9ab96961'),
    ),
    # The Wii SDK's __VIRetraceHandler (Brawl's build, 516 words; runtime/hw/native_vi_wii.inc
    # kRetraceWii3) is named by its hash, but Mario Kart Wii's has one more TV mode in its switch
    # (cmplwi r5,8 instead of 7: masked here), which the hash tells apart
    '__VIRetraceHandler': (
        CodeShape(516,
                  '4c 6h 9h 44c 46c 47h 62c 63h 69c 71c 73h 76h 77c 79c 80h 83h 86h 100h 106h 108-109h 112h '
                  '125h 142-143h 158c 159h 161h 165-168h 172h 177-180h 186h 187-188c 192c 193h 198c 199h 200c '
                  '201h 202n 204h 206h 215c 216h 222c 225c 229h 237h 241h 244h 247h 249h 258h 262h 265h 268h '
                  '270-273h 278h 306c 308c 310c 312c 314c 316c 318c 320c 321h 323-324h 328-329h 333c 334-335h '
                  '338h 339c 341c 343c 344h 350c 354-355h 367h 370h 376h 379h 383h 385-386h 389h 393h 395h '
                  '397-398h 402-404h 407c 409-414h 417h 420-421h 425h 427-431h 435-436h 442c 446-448h 454c '
                  '459-462h 465h 468-469h 472c 474-476h 479h 481h 482c 485-486h 497-501h 503h 505h 508-509h '
                  '511c', '9db718abe7b3c476de8086c536dbb436'),
        CodeShape(467,
                  '4c 6h 9h 44c 46c 47h 62c 63h 69c 71c 73h 76h 77c 79c 80h 83h 86h 100h 106h 108-109h 112h '
                  '125h 142-143h 158c 159h 161h 165-168h 172h 177-180h 186h 187-188c 192c 193h 198c 199h 200c '
                  '201h 204h 206h 215c 216h 222c 225c 232-233h 238-239h 241-244h 249h 275c 277c 279c 281c '
                  '283c 285c 287c 288h 290-291h 295-296h 300c 301-302h 305h 306c 308c 310c 311h 317c 321-322h '
                  '334h 337h 343h 346h 350h 352-353h 356h 360h 362h 364-365h 369-371h 374c 376-379h 382h '
                  '385-386h 390h 392-394h 398-399h 405c 409-410h 416c 420-422h 425h 428-429h 432c 434-436h '
                  '439h 441h 442c 445-446h 457-460h 462c', '8d04be71d46c015006bc4971ded3a25e'),
    ),
    # EXIBios.c's static TCIntrruptHandler (a transfer's completion interrupt), which the reference
    # pack doesn't name, in its five builds (Ecb's lis/addi masked): the 2003-2005 GameCube SDK's
    # (16 games), Melee's, the 2002 SDK's (Sunshine, SFA, ...), the first SDK's (Pikmin, Luigi's
    # Mansion, Rogue Leader) and the Wii SDK's; runtime/hw/native_exi.cpp, tools/native_layers.py
    # LAYER_STATICS
    'TCIntrruptHandler': (
        CodeShape(134, '16-17h 21c 114c 116c 123c 125c', 'f0ca563e65019076926aa459f60f3f8d'),
        CodeShape(134, '13h 17h 21c 114c 116c 123c 125c', '5cff0221f688d2c02fba19cade9c83c1'),
        CodeShape(134, '13h 17h 21c 114c 116c 123c 125c', '139f36ba2410cc877cbd711034c4a070'),
        CodeShape(125, '13h 16h 21c', '816ef7e9cd19958d83967609ac49d96e'),
        CodeShape(134, '4c 13-14h 18c 116c 118c 125c 127c 129c', 'c337bd8f9290fa97244d42a34cdfeea3'),
    ),
    # dvd.c's static stateBusy (the state machine's "issue the command" step), which the reference
    # pack doesn't name: the 2003-2005 SDK's build, the 2001-2002 SDKs' (Melee; Luigi's Mansion's
    # with a larger piece size: that lis masked) and Thousand-Year Door's (17 commands); its lis/addi
    # pairs and small data masked; runtime/hw/native_dvd.cpp, tools/native_layers.py LAYER_STATICS
    'stateBusy': (
        CodeShape(200,
                  '1h 3h 6h 10-11h 19h 22h 25c 30-33h 42c 47h 57-58h 65c 70h 72h 74c 76-77h 78c 80-81h 82c '
                  '88h 91h 93h 95h 97c 99h 101h 103h 107c 112h 114h 118c 123h 126-127h 131c 136h 138h 140c '
                  '145h 147h 149c 154h 156h 158c 163h 165h 167c 172h 174h 177c 182h 185h 188c 190-192h',
                  'c6d1790ea31b071ddcdd1884c53240ab'),
        CodeShape(176,
                  '1h 3h 6h 10-11h 19h 22h 25c 30h 40-41h 48c 53h 55h 57c 59-60h 61c 63-64h 65c 71h 74h 76h '
                  '78h 80c 82h 84h 86h 90c 95h 97h 101c 106h 109-110h 114c 119h 121h 123c 128h 130h 132c 137h '
                  '139h 141c 146h 148h 150c 155h 157h 160c 165h 168h 171c', '11b936ea0a9768a03b302b513d77434d'),
        CodeShape(208,
                  '1h 3h 6h 10-11h 19h 22h 25c 30-33h 42c 47h 57-58h 65c 70h 72h 74c 76-77h 78c 80-81h 82c '
                  '88h 91h 93h 95h 97c 99h 101h 103h 107c 112h 114h 118c 123h 126-127h 131c 136h 138h 140c '
                  '145h 147h 149c 154h 156h 158c 163h 165h 167c 172h 174h 177c 182h 185h 188c 193h 195h 196c '
                  '198-200h', '19bd4b73d7e1491b511c6f15cc780d97'),
    ),
    # dvdlow.c's __DVDInterruptHandler in its three builds (runtime/hw/native_dvd.cpp kDvdIrq0-2):
    # named by its hash in most games, but not in Star Fox Adventures (its 2002 build at 802481C0)
    '__DVDInterruptHandler': (
        CodeShape(184,
                  '1h 6h 8h 11c 12h 14-15h 22h 27h 29h 47h 49c 53h 56c 58h 62h 84h 91h 95h 111h 118h 124h '
                  '129h 132h 137c 142h 145h 148c 158h 160c 162c 165h 168h 174h 176c 178c',
                  '081bffaac0ec8d52b976355e13fdcf4f'),
        CodeShape(189,
                  '1h 6h 12c 13h 16c 17h 19-20h 27h 32h 34h 52h 56h 59c 61h 65h 86h 93h 97h 113h 120h 126h '
                  '131h 134h 139c 144h 147h 150c 160h 162c 164c 167h 170h 176h 178c 180c',
                  'fa9dd9b5e83fbb8bbe4207a57903cb22'),
        CodeShape(189,
                  '1h 6h 12c 13h 16c 17h 19-20h 27h 32h 34h 52h 56h 59c 61h 65h 86h 93h 97h 113h 120h 126h '
                  '131h 134h 139c 144h 147h 150c 160h 162c 164c 167h 170h 176h 178c 180c',
                  '574819539d13603390087ed3e25df194'),
        # (the first SDK's, Luigi's Mansion: kDvdIrq3, a second alarm cancelled, no StopAtNextInt)
        CodeShape(186,
                  '1h 6h 12c 14c 15h 18c 19h 21-22h 30h 49h 53h 56c 58h 62h 83h 90h 94h 110h 117h 123h 128h '
                  '131h 136c 141h 144h 147c 157h 159c 161c 164h 167h 173h 175c 177c',
                  'b927a2fe1da45f8ea4e07401bfdb8888'),
    ),
    # dvd.c's static cbForStateBusy (a command's end), which the reference pack doesn't name: the
    # 2003-2005 SDK's build (398 words), the 2001-2002 SDKs' (373) and the 2004-2005 one with a
    # 17th command (406); runtime/hw/native_dvd.cpp, tools/native_layers.py LAYER_STATICS
    'cbForStateBusy': (
        CodeShape(398,
                  '3h 6h 9h 14-15c 17c 19h 22h 27h 32c 33-34h 35c 38-39h 43-44h 48-49h 52h 54h 63h 70c 76h '
                  '78h 80h 81c 83h 93h 101h 112h 115h 117h 126h 133c 138-139h 142h 144h 146-147h 156h 163c '
                  '167h 177h 185h 190c 193h 203c 205h 211-212h 217h 222h 230h 233h 243h 246h 253c 255h 258h '
                  '268h 277c 280h 282h 284h 286h 289c 292h 301c 303h 306h 314c 316h 319h 324c 325-326h 327c '
                  '329h 332h 335h 338h 341h 346h 350h 353-354h 363h 370c 376h 379h 387c 389-390h 391c',
                  'f399539e1d7f42ec337cdd27f83ed705'),
        CodeShape(373,
                  '3h 6h 9h 14-15c 17c 19h 22h 27h 32c 33-34h 35c 38-39h 43-44h 48-49h 52h 54h 63h 70c 76h '
                  '78h 80h 81c 83h 86h 89h 92h 95h 106h 109h 111h 120h 127c 132-133h 136h 138h 140-141h 150h '
                  '157c 161h 164h 167h 170h 173h 178c 181h 191c 193h 196h 199h 202h 205h 208h 218h 221h 228c '
                  '230h 233h 243h 252c 255h 257h 259h 261h 264c 267h 276c 278h 281h 289c 291h 294h 299c '
                  '300-301h 302c 304h 307h 310h 313h 316h 321h 325h 328-329h 338h 345c 351h 354h 362c '
                  '364-365h 366c 370-371x', 'cfa8932a1bf808103f754462b37d6a41'),
        CodeShape(406,
                  '3h 6h 11-12c 14c 16h 19h 26c 27-28h 29c 32-33h 37-38h 42-43h 46h 48h 57h 64c 70h 72h 74h '
                  '75c 77h 87h 95h 106h 109h 111h 120h 127c 132-133h 136h 139-140h 148c 150h 153h 155h '
                  '157-158h 167h 174c 178h 188h 196h 201c 204h 214c 216h 222-223h 228h 233h 241h 244h 254h '
                  '257h 264c 266h 269h 279h 288c 291h 293h 295h 297h 300c 303h 312c 314h 317h 325c 327h 332c '
                  '333-334h 335c 337h 340h 343h 346h 349h 354h 358h 361-362h 371h 378c 384h 387h 395c '
                  '397-398h 399c', 'de8700ecafc213ec02bc2cdd9528e318'),
    ),
    # The Wii's IPC library reaches the IOS link's registers (0xCD000000) only through these two
    # accessors (ipcMain.c: __IPCRegs[reg]); the same 4 words in every Wii game seen. Not in the
    # reference pack (its libraries are the PREFIXES above); runtime/hw/native_ipc.cpp
    'IPCReadReg': (CodeShape(4, '', 'cbabbcabf0c883057e3316b1ad3cf6f5'),),
    'IPCWriteReg': (CodeShape(4, '', '8c0d989c794716e7177a77f633ed9b53'),),
    # its interrupt handlers (Brawl's build: Brawl, Mario Kart Wii, Black Knight; IpcReplyHandler also
    # Super Paper Mario, Zero Gravity, Excite Truck): the request queue's and the small-data
    # variables' addresses masked; runtime/hw/native_ipc.cpp
    # (four builds: Brawl's; the later one of Super Paper Mario, Zero Gravity, Excite Truck, which
    # notes a reboot request when it sends it; Donkey Kong Country Returns', a 48-entry queue;
    # Xenoblade Chronicles', Brawl's scheduled otherwise)
    'IPCInterruptHandler': (
        CodeShape(107,
                  '8c 14c 16c 21c 25c 29h 33h 34c 37h 40h 43-44h 46c 48c 52c 53-55h 66-68h 71h 74h 77-79h 82c '
                  '83-86h 88-90h 94h 96c 100c', '55e0e7c48f399713b8f6d86cd0a107ad'),
        CodeShape(110,
                  '8c 14c 16c 21c 25c 29h 33h 34c 37h 40h 43-44h 46c 48c 52c 53-55h 66-68h 71h 74h 77h 79h '
                  '81-82h 85c 86-89h 91-93h 97h 99c 103c', '0eb783d42ded8899d9854ddcd752e23e'),
        CodeShape(112,
                  '8c 14c 16c 21c 25c 29h 33h 34c 37h 40h 43-44h 46c 48c 52c 53-55h 66-67h 77h 79h 82c 83h '
                  '85-86h 90h 92h 95h 101c 105c', '4b313faabc1ce1a2a238a9df9d3499a1'),
        # (Xenoblade Chronicles': Brawl's steps with the acknowledgement's two lis swapped, words 26-27,
        # and the request sent at the end scheduled otherwise, words 83-95)
        CodeShape(107,
                  '8c 14c 16c 21c 25c 29h 33h 34c 37h 40h 43-44h 46c 48c 52c 53-55h 66-67h 77h 79h 82c 83-86h '
                  '90h 95h 96c 100c', '8be75d8552f33104d678765b4a6b3acb'),
    ),
    # (two builds: the later one, Donkey Kong Country Returns', with words 19 and 20 swapped)
    'IpcReplyHandler': (
        CodeShape(150,
                  '9c 14c 18c 24c 46c 57c 60c 73c 90c 98h 101h 104h 106h 110h 115c 117c 124c 126c 127h 129c '
                  '132c 134c 138c 141c', '04422283d70571b25834c53408aa79e7'),
        CodeShape(150,
                  '9c 14c 18c 24c 46c 57c 60c 73c 90c 98h 101h 104h 106h 110h 115c 117c 124c 126c 127h 129c '
                  '132c 134c 138c 141c', '71b1dc4d419f3a3ce258e82290b5c017'),
    ),
    # Two static functions the reference pack can't name (their names have no library prefix;
    # tools/native_layers.py LAYER_STATICS gives them their layer): VI's getCurrentFieldEvenOdd
    # (vi.c; the current timing's address in small data, masked), the same in 22 GameCube games,
    # and the DVD library's Read (dvdlow.c: the DI read command and its timeout alarm; small-data
    # variables, the alarm's block and the timeout handler's address masked), the same in 21.
    # runtime/hw/native_vi.cpp, native_dvd.cpp
    'getCurrentFieldEvenOdd': (CodeShape(26, '12h', '810e69654226583e57dadd7f15f62713'),),
    'Read': (
        CodeShape(68, '11h 13-16h 17c 18h 21h 32h 40c 41-42h 46c 53c 54-55h 59c', 'd59775524acb4cbb6697e1968f0e57c0'),
        # (the 2001-2002 SDKs': its epilogue's mtlr first)
        CodeShape(68, '11h 13-16h 17c 18h 21h 32h 40c 41-42h 46c 53c 54-55h 59c', 'ddc59dc66212146e763cc8cf8c0cedc5'),
        # (the first SDK's, Luigi's Mansion: no StopAtNextInt store, so li r0,1 at word 2 and
        # two words fewer)
        CodeShape(66, '11-14h 15c 16h 19h 30h 38c 39-40h 44c 51c 52-53h 57c', '2df47ee138c8677080a966087006865b'),
    ),
    # The GX library's performance counter readers (GXPerf.c), not named by the reference pack in
    # these builds: the pixel engine's six counters (GXReadPixMetric), the memory interface's ten
    # (GXReadMemMetric) and the vertex cache's three (GXReadVCacheMetric), each read as its high
    # half, low half, high half again until the high half holds still; the register bases
    # (__peReg, __memReg, __cpReg) from small data, masked. Batman Begins reads them every frame
    # (some 1,500 register reads a second), TimeSplitters Future Perfect the pixel ones;
    # runtime/gx/native_gx.cpp
    'GXReadPixMetric': (CodeShape(78, '0h 13h 26h 39h 52h 65h', '52a4955f713a2c0e414827efcf904815'),),
    'GXReadMemMetric': (CodeShape(133,
              '7h 19h 31h 43h 55h 67h 79h 91h 103h 115h', 'e8c330f09ca83e6a421ca7de24399624'),),
    'GXReadVCacheMetric': (CodeShape(37, '0h 12h 24h', 'c51e6cce1ad717afc60d080ce43dcb8f'),),
    # (and the memory interface's counters zeroed: GXClearMemMetric, Batman Begins every frame)
    'GXClearMemMetric': (CodeShape(42,
              '0h 3h 5h 7h 9h 11h 13h 15h 17h 19h 21h 23h 25h 27h 29h 31h 33h 35h 37h 39h',
              '2a6af3f0ef4585570d741fb0c9c4beb0'),),
    # (and the GP's two selected counters: GXReadGPMetric, Batman Begins every frame)
    'GXReadGPMetric': (CodeShape(106, '0h 41h 64h 68-69h', 'ee9dcdf1cea4ec43c99e1663d17174c1'),),
    # (and the selection of the GP's two counters: GXSetGPMetric, Batman Begins every frame. The
    # GameCube SDK build Pokemon XD, Thousand-Year Door, Chibi-Robo, Sonic Heroes, TimeSplitters
    # Future Perfect, the TMNT games, Call of Duty, Call of Duty 2 (all 15 programs), Need for
    # Speed Most Wanted and Spider-Man 2 share too (exact_scan.py: 28 hub programs, one each);
    # __GXData's five loads masked with their base register (r13 or r2, by game), __cpReg's
    # offset and the two jump tables' addresses masked)
    'GXSetGPMetric': (CodeShape(530,
              '0s 33s 65h 68s 73-74h 335s 340-341h 511h 515h 519h 523h 526s', '4ef71e6e8d7570f775b7bbe373c2516a'),),
    # GXRedirectWriteGatherPipe (GXFifo.c): GXFlush, WPAR to the command port, unlinked (CP control
    # bits 4, 2 and 3 off) if linked, the CPU FIFO object's write pointer from the PI, then the PI's
    # FIFO base 0, end 0x04000000 and write pointer = the caller's buffer; returns 0xCC008000.
    # GXRestoreWriteGatherPipe: 31 zero bytes into the pipe, WPAR again, the PI's FIFO registers
    # back from the CPU FIFO object, linked again (__GXWriteFifoIntReset(1, 1), interrupt enable,
    # link) if it was. __GXData, __cpReg, __piReg, CPUFifo and CPGPLinked in small data: masked.
    # Not named by their hash; Batman Begins skins its characters through them every frame (some
    # 190 CP and 240 PI register writes a second through its code; runtime/gx/native_gx.cpp)
    'GXRedirectWriteGatherPipe': (CodeShape(66,
              '8c 10-11c 16c 17h 20h 26h 35h 37h 39h 47h 50h 52h 54c 56c', 'd9dd0d33be9a23d4052fe22837b35218'),),
    'GXRestoreWriteGatherPipe': (CodeShape(104,
              '6c 41-42c 47c 48h 50h 54-55h 59-60h 66h 69h 78h 87h 93h 95c 97c',
              '8f54d29515e72d88a40e0d8522380366'),),
    # The GX library's CPU access to the embedded frame buffer (next to GXPokeAlphaMode and kin):
    # the EFB address 0xC8000000 | x << 2 | y << 12 (| 0x400000 for depth) built from x and y,
    # then one lwz or stw there. Too short for the reference pack's hash (named there in a few
    # builds only); the same code in every GameCube build of the hub (4x4 Evo 2, Enter the Matrix,
    # Star Fox Adventures, Clone Wars, Sunshine). 4x4 Evolution 2 pokes its "Licensed by
    # Nintendo" screen black with GXPokeARGB, 229,376 calls a frame; runtime/gx/native_gx.cpp
    'GXPeekARGB': (CodeShape(9, '', 'c79e5209bd8d0b7bf4704dc079360efd'),),
    'GXPokeARGB': (CodeShape(8, '', '889492c291fba6aca82ae3cb2082b005'),),
    'GXPeekZ': (CodeShape(10, '', '4179f6c83f043bd12a9e924212e93790'),),
    'GXPokeZ': (CodeShape(9, '', 'bad790d485b1ea9ff830abf51f9c76bf'),),
    # OSGetResetSwitchState: the first GameCube SDK's (OSResetSW.c; runtime/kernel/native_os.cpp
    # kResetSwitch0, the same words), which the hash names in Pikmin and Luigi's Mansion. Rogue
    # Leader's is the same code, but its analysis splits it into six pieces (a data word in its
    # rodata equals one of its branch targets), so the hash never sees it whole: named here
    # (EXACT_SPLIT). Each call reads the PI's interrupt cause register (2,048-4,095 in a 40 s boot)
    'OSGetResetSwitchState': (CodeShape(125,
              '6c 12h 15h 17h 21h 27c 28-29h 31h 33h 39c 41h 45h 68h 71h 73h 77c 78-79h 81h 83h 88c 90h '
              '94h 111h 113-114h 116c', 'affa094e870a68968b6f723aa1c072dc'),),
    # XDFifoWrapCheck: not an SDK function but Pokemon XD's own (Genius Sonority's CPU FIFO check:
    # "fifo wrap check flag failure!"), which reads the PI's CPU FIFO write pointer about 2,500
    # times a second; runtime/gx/native_gx.cpp does it natively. Its words are its own (its
    # messages, its record's fields), so no other game has them; small-data offsets, the
    # messages' address (lis/addi at words 2 and 6) and the calls masked, for the game's other
    # releases. tools/native_layers.py GAME_OWN gives it the graphics layer
    'XDFifoWrapCheck': (CodeShape(137,
              '2h 6h 9h 12h 18c 26-27c 29c 60c 65c 70c 75c 96c 98c 101c 128c', '0ed6bb9752405cb7b56d3657f023ab49'),),
    # GXEndDisplayList: the GameCube SDK's three builds (runtime/gx/native_gx.cpp makes them
    # native: each call reads the PI's CPU FIFO write pointer for its wrap bit, some 60 a second in
    # Thousand-Year Door). The hash names the first SDK's in Luigi's Mansion, Pikmin and Rogue
    # Leader only; the later ones (a 24-byte frame: Star Fox Adventures', and Thousand-Year Door's,
    # which calls GXFlush first) differ in __GXData's field offsets and the frame. Masked:
    # DisplayListFifo's address (lis/addi at words 1 and 5), small-data offsets, __GXData's
    # loads (r13 or r2) and its fields' offsets, the calls
    'GXEndDisplayList': (
        CodeShape(53,
                  '1h 5h 9s 10h 13c 14h 18c 19h 20c 21s 22h 25c 26s 28h 32c 33s 36c 37s 40h',
                  'c4a925e4b88dae4b7b17d05d44a3ec38'),
        CodeShape(53,
                  '1h 5h 9s 10h 13c 14h 18c 19h 20c 21s 22h 25c 26s 28h 32c 33s 36c 37s 40h',
                  'e5da9945d1bafedc39f07607e28106e7'),
        CodeShape(49,
                  '1h 5h 9c 10h 14c 15h 16c 17s 18h 21c 22s 24h 28c 29s 32c 33s 36h',
                  'ef31e7824eefb758d7833f6f5d431c9c'),
    ),
}

# EXACT names whose function the analysis may have split into small pieces (its code is still
# compared in full from the function's start, so the piece at the start is the function's
# entry): named whatever the first piece's length. The others need at least half their code in
# the first piece
EXACT_SPLIT = ('OSGetResetSwitchState',)


def _exact(g, have):
    """{address: name} of EXACT's functions the game has once (and the hash didn't name)."""
    hits = {}
    # (each build with the shortest function it may be: at least half its code. n can be shorter than
    # the code: the analysis sometimes splits a function where a later part of it is also reached from
    # elsewhere; Star Fox Adventures' __DVDInterruptHandler is 153 words of its 189 there. The code is
    # still compared in full. EXACT_SPLIT: any first piece of a split function, Rogue Leader's 25
    # words of 125)
    builds = [(1 if name in EXACT_SPLIT else c.words // 2, c, name) for name, code in EXACT.items() for c in code]
    found = blood_library.prints(g.dol, g.funcs, [(lo, c) for lo, c, _ in builds])
    if found is not None and None not in found[0]:
        for f, b in found[1]:
            hits.setdefault(builds[b][2], []).append(g.funcs[f]['start'])
        if not blood_run.checking():
            return _once(hits, have)
        by_blood, hits = hits, {}
    for f in g.funcs:
        n = (f['end'] - f['start']) // 4
        tail = [g.dol.read32(f['end'] - 4 * back) for back in (3, 2, 1)] if n >= 3 else []
        n -= _ends_in_a_dead_word(tail)
        for lo, c, name in builds:
            if lo <= n <= c.words and c.at(g.dol.words_at, f['start']):
                hits.setdefault(name, []).append(f['start'])
    if found is not None and None not in found[0] and hits != by_blood:
        sys.exit('tools/sdk_libs.py: Blood and Python find different functions (RECOMP_BLOOD=check)')
    return _once(hits, have)


def _once(hits, have):
    return {a[0]: name for name, a in hits.items() if len(a) == 1 and name not in have}


def _sda_holds_pe_base(g, d):
    """Whether some function stores the pixel engine's register base into small-data word d:
    "lis rB,0xCC00 (or 0xCD00) ... addi rS,rB,0x1000 ... stw rS,d(r13)" within a few
    instructions, as GXInit sets __peReg (it isn't in the DOL's initialised data)."""
    store = 0x900D0000 | d
    for f in g.funcs:
        ws = g.words(f['start'])
        for i, w in enumerate(ws):
            if w & 0xFC1FFFFF != store:   # stw rS,d(r13)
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
