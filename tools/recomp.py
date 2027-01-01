# SPDX-License-Identifier: GPL-3.0-or-later
"""Static recompiler of a GameCube/Wii game: every function of the selected game's releases
(the game is the one tools/game_config.py selects) translated from PowerPC into C++ for the
game's code library.

Usage: python tools/recomp.py GAMEID [GAMEID...]

Each GAMEID is a release (or another program on its disc) of that game, tools/regions.py; they
are generated together in the recipe's order, the first being the reference release, and the
C++ files go to <WORK>/generated/<game>/. Switches read while generating (any value turns the
feature off): RECOMP_NO_MMIO_LOWER, RECOMP_NO_STACK_FORWARD; RECOMP_GEN_IGNORE_DOLPHIN=DF_A,DF_B
generates as if Dolphin's settings did not set those flags.
"""
import bisect
import copy
import functools
import hashlib
import json
import os
import re
import struct
import sys
from collections import namedtuple
from concurrent.futures import ThreadPoolExecutor

import blood_lift   # the translator's hot part in Blood (falls back to FuncGen)
import region_map
from dol import Dol, Section
from game_addrs import release_addrs
from regions import REGIONS, ROOT, WORK, Executable, by_id
from game_config import CONFIG, GAME, load_hooks, load_stack_jumps
from ppc import decode
from pool import process_pool   # (threads on Android, tools/pool.py)

# C++ namespace of this game's recompiled code (fn_XXXXXXXX), so its names can't clash
# with another game's or the runtime's in a debugger or crash report
NS = f'ppc_{GAME}'

# base registers whose integer accesses go straight to memory: the stack pointer and the two
# small-data bases, which every known game keeps in MEM1 (R5.2.1)
FAST_PATH_BASE_REGISTERS = frozenset((1, 2, 13))

# Hardware register accesses lowered to the device (FuncGen.hw_target): the game's own code
# reaching a register through a base register it just built (lis rX,0xCC00; lwz rD,0x3004(rX))
# calls the runtime's accessor for that block directly (runtime/cpu/ppc_context.h PPC_HW,
# hw/mmio.cpp), counted as "lowered <block>" in native_report.txt instead of "hw <block>".
# The generated code still compares the address with the one the scan found, and takes the
# generic path when they differ (a way in the scan couldn't see), so the result is always the
# same as before. RECOMP_NO_MMIO_LOWER=1 while generating: every access stays generic as before.
MMIO_LOWER = not os.environ.get('RECOMP_NO_MMIO_LOWER')
# the blocks of the GameCube register space 0xCC00xxxx, by bits 12-15 of the address (hw/mmio.cpp
# Classify; 0x6xxx is four 1 KB blocks). 0x8xxx, the command port, has its own inline path
# (ppc_pipe_put); the Wii's 0xCD mirror and Hollywood registers and the EFB stay on the generic
# path, which classifies them (hw/mmio.cpp Classify).
HW_PAGES = {0x0: 'CP', 0x1: 'PE', 0x2: 'VI', 0x3: 'PI', 0x4: 'MI', 0x5: 'DSP'}
HW_PAGE6 = ('DI', 'SI', 'EXI', 'AI')
# the loads and stores lowered, with their size in bytes (byte, float, multiple and byte-reversed
# accesses stay generic: the hardware's registers are 16 and 32 bits wide)
HW_SIZES = {'lwz': 4, 'stw': 4, 'lhz': 2, 'lha': 2, 'sth': 2}

# Stack slot forwarding (FuncGen.find_forwards): CodeWarrior converts between ints and doubles
# through a stack slot: two stw then an lfd of the same 8 bytes (int to double: stw x^0x80000000
# and stw 0x43300000, then lfd and fsub of the magic 0x4330000080000000), or an stfd then an lwz
# of one of its words (double to int: fctiwz, stfd, lwz). On the host a load that is wider than
# the stores just before it can't take its value from them (store forwarding fails: the load
# waits until the stores reach the cache, ~15 cycles), so the load takes its value from the
# registers that were stored instead. The stores still happen: memory stays the same.
# RECOMP_NO_STACK_FORWARD=1 turns it off (to compare).
STACK_FORWARD = not os.environ.get('RECOMP_NO_STACK_FORWARD')
FWD_LOOKBACK = 48   # how far back (instructions) a load's stores are looked for
# the D-form stores by opcode: bytes written (stmw: computed; psq_st: up to 8)
DFORM_STORE_SIZES = {36: 4, 38: 1, 44: 2, 47: None, 52: 4, 54: 8, 60: 8}
# what ends a straight run of code (FuncGen.covering_stores): control may leave or come back
FWD_BARRIERS = {'b', 'bc', 'bclr', 'bcctr', 'sc', 'rfi', 'tw', 'twi', 'illegal'}


def stack_store(w, op):
    """The stack bytes [lo, hi) (offsets from r1) the instruction w (decoded op name op) writes:
    a D-form store through r1 without update. 'any' for any other store (through another
    register, indexed, an update form, dcbz...: it may write the stack too), None for an
    instruction that writes no memory."""
    if not (op.startswith('st') or op.startswith('psq_st') or op in ('dcbz', 'dcbz_l', 'dcbi', 'ecowx')):
        return None
    p, S, A = w >> 26, (w >> 21) & 31, (w >> 16) & 31
    if A != 1 or p not in DFORM_STORE_SIZES:
        return 'any'
    off = ((w & 0xFFFF) ^ 0x8000) - 0x8000
    size = DFORM_STORE_SIZES[p] or 4 * (32 - S)   # (stmw: rS..r31)
    return off, off + size


def hw_block(ea):
    """The hardware register block (PPC_HW_<name>) a constant address is in, or None when it
    isn't one the recompiler lowers (see HW_PAGES)."""
    if ea >> 16 != 0xCC00:
        return None
    page = (ea >> 12) & 0xF
    if page == 6:
        return HW_PAGE6[(ea >> 10) & 3]
    return HW_PAGES.get(page)


def gpr_writes(w):
    """The general registers the instruction word w can write (more than it does is fine: the
    constant pass, FuncGen.const_step, only knows less), or None when it can't be followed: a
    call (is_call, which const_step handles first), a system call, a trap, lmw/lswi/lswx, or
    anything not listed."""
    p, D, A = w >> 26, (w >> 21) & 31, (w >> 16) & 31
    if p in (7, 8, 12, 13, 14, 15):     # mulli subfic addic addic. addi addis: rD
        return {D}
    if 20 <= p <= 29:                   # rlwimi rlwinm rlwnm ori oris xori xoris andi. andis.: rA
        return {A}
    if p in (10, 11):                   # cmpli cmpi
        return set()
    if p in (32, 34, 40, 42):           # lwz lbz lhz lha: rD
        return {D}
    if p in (33, 35, 41, 43):           # their update forms: rD and rA
        return {D, A}
    if p in (36, 38, 44, 47, 48, 50, 52, 54, 56, 59, 60, 63):
        return set()                    # stores, stmw, float loads/stores and arithmetic, psq_l/psq_st
    if p in (37, 39, 45, 49, 51, 53, 55, 57, 61):
        return {A}                      # the update forms: rA
    if p == 4:                          # paired singles (FPRs); psq_lux/psq_stux update rA
        return {A}
    if p in (16, 18):                   # bc, b: a call (bl, bcl) ends the scan
        return None if w & 1 else set()
    if p == 19:                         # bclrl/bcctrl and rfi end it; bclr, crxor, isync... write none
        xo = (w >> 1) & 0x3FF
        return None if (w & 1 and xo in (16, 528)) or xo == 50 else set()
    if p == 31:                         # X-forms: rD or rA (stores: none); lswi/lswx/tw end it
        return None if (w >> 1) & 0x3FF in (4, 533, 597) else {D, A}
    return None


def is_call(w):
    """bl, bcl, bclrl or bcctrl: a call, after which the PowerPC EABI keeps r14-r31 (a callee that
    doesn't only costs the lowering: the generated code checks the address, FuncGen.hw_ldst)."""
    p = w >> 26
    return bool(w & 1) and (p in (16, 18) or (p == 19 and (w >> 1) & 0x3FF in (16, 528)))


# a code mod's hook (runtime/cpu/recomp_hooks.h): kind, module ("" for main.dol), function
# (address or name), hook name. A module's function is named <module>:<address or name>.
HOOK_RE = re.compile(r'RECOMP_HOOK_(BEFORE|AFTER|REPLACE)\s*\(\s*(?:([A-Za-z_][\w.]*)\s*:\s*)?'
                     r'(0[xX][0-9A-Fa-f]+|[A-Za-z_]\w*)\s*,\s*([A-Za-z_]\w*)\s*\)')

# special-purpose register numbers the generated code keeps in the context itself
LINK_REGISTER_SPR, COUNT_REGISTER_SPR, FIXED_POINT_EXCEPTION_REGISTER_SPR = 8, 9, 1
FIRST_QUANTIZATION_REGISTER_SPR = 912   # GQR0; GQR1-7 follow


_DOLPHIN_FLAGS = None


def dolphin_needs(game_id, flag):
    """Whether Dolphin's per-game settings say a game needs `flag` (DF_FPRF, DF_MMU...): the
    table the runtime ships, runtime/dolphin_game_flags.inc (tools/dolphin_flags.py), layered
    like Dolphin (first letter, first three characters, whole ID)."""
    global _DOLPHIN_FLAGS
    if _DOLPHIN_FLAGS is None:
        _DOLPHIN_FLAGS = {}
        path = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'runtime', 'dolphin_game_flags.inc')
        if os.path.exists(path):
            for line in open(path):
                m = re.match(r'\{ "(\w+)", ([^,]+), ([^}]+) \}', line)
                if m:
                    _DOLPHIN_FLAGS[m.group(1)] = (set(re.findall(r'DF_\w+', m.group(2))),
                                                  set(re.findall(r'DF_\w+', m.group(3))))
    # A test switch: RECOMP_GEN_IGNORE_DOLPHIN=DF_A,DF_B builds as if Dolphin didn't set those
    # (to compare a game with and without what a flag changes in the generated code)
    if flag in os.environ.get('RECOMP_GEN_IGNORE_DOLPHIN', '').split(','):
        return False
    need = False
    for n in (1, 3, 6):
        sets, needs = _DOLPHIN_FLAGS.get(game_id[:n], (set(), set()))
        if flag in sets:
            need = flag in needs
    return need


def low_dcbz_hack(game_id):
    """dcbz into the first 32 KiB of MEM1 (0x80000000-0x80007FFF) is skipped (Dolphin's
    LowDCBZHack, for Cars 2 and Disney Infinity): those games clear cache lines there that the
    console's data cache never wrote back, which on an emulator without a data cache zeroes the
    OS globals for real."""
    return dolphin_needs(game_id, 'DF_LOW_DCBZ')


def needs_fprf(game_id):
    """The game reads the FPSCR FPRF flags its floating-point results set (F-Zero GX, Star
    Fox Assault). Setting them costs a little on every float operation, so only those games
    get it."""
    return dolphin_needs(game_id, 'DF_FPRF')


def needs_div_by_zero(game_id):
    """The game relies on what a floating-point division by zero does to FPSCR (Dolphin's
    DivByZeroExceptions: True Crime: New York City, Call of Duty: Finest Hour): ZX set, with the
    ZE enable bit the result isn't written, and with MSR FE0/FE1 on too the game's program
    exception handler runs (runtime/cpu/ppc_context.h ppc_zero_divide)."""
    return dolphin_needs(game_id, 'DF_DIV_BY_ZERO')


def needs_accurate_nans(game_id):
    """The game needs the PowerPC's NaN results (Dolphin's AccurateNaNs: Dragon Ball: Revenge of
    King Piccolo, Jeep Thrills): which NaN operand comes through and the positive default NaN,
    where the PC's floating point differs (runtime/cpu/ppc_context.h ppc_nan_result)."""
    return dolphin_needs(game_id, 'DF_ACCURATE_NANS')


def find_unwinders(dol, funcs, fall_through=False):
    """Functions that can return past their caller: ones without a frame of their own (no
    stwu r1, nor addi r1,r1,-N) that pop one (addi r1,r1,+N then blr), or branch (not call)
    to such a one. On the hardware their blr goes to the LR the popped frame saved: the
    return address of the function that pushed that frame, not the instruction after their
    own call.

    Star Fox Adventures' hand-written renderer (80006C6C) pushes a 252-byte frame and calls
    a routine of its own (80006E34, which keeps its LR in r29). That routine can give up
    with "b 80007D74", which ends in the shared epilogue 80007F1C: registers restored,
    "addi r1,r1,252", blr. That leaves 80006C6C's frame and returns straight to its caller.
    Recompiled, the host call to the routine came back into 80006C6C, whose own "b
    80007F1C" then popped the frame a second time: r1 was 252 bytes off, and the game
    crashed soon after, reading its registers back from the wrong place.

    After a call to one of these, FuncGen.call returns too when LR isn't the call's own
    return address (that is, the callee returned above it), so execution goes on where the
    hardware would go. Returns the set of function starts.

    fall_through: a function that runs off its end into the next one (its last word not a b,
    blr, bctr or rfi) counts as branching there too (Animal Crossing's NES main loop
    8003ADAC goes on into 8003AE0C that way, which ends the frame with the shared epilogue).
    Only FuncGen.find_table_calls uses that wider set (FuncGen.call keeps the plain one)."""
    starts = {f['start'] for f in funcs}
    info = {f['start']: _frame_facts(dol, f, starts, fall_through) for f in funcs}
    unwinders = {s for s, (push, pop, _) in info.items() if pop and not push}
    grew = True
    while grew:
        grew = False
        for s, (push, _, tails) in info.items():
            if s not in unwinders and not push and tails & unwinders:
                unwinders.add(s)
                grew = True
    return unwinders


def _frame_facts(dol, f, starts, fall_through):
    """(makes a frame, pops one, the other functions it branches to) of one function, for find_unwinders."""
    push = pop = False
    tails = set()
    for a in range(f['start'], f['end'], 4):
        w = dol.read32(a)
        if w is None:
            break
        op, d, A = w >> 26, (w >> 21) & 31, (w >> 16) & 31
        if op == 37 and d == 1 and A == 1:                                  # stwu r1,-N(r1)
            push = True
        elif op == 31 and d == 1 and A == 1 and ((w >> 1) & 0x3FF) == 183:  # stwux r1,r1,rB
            push = True
        elif op == 14 and d == 1 and A == 1 and 0 < (w & 0xFFFF) < 0x8000:  # addi r1,r1,+N
            pop = True
        elif op == 14 and d == 1 and A == 1 and w & 0x8000:                 # addi r1,r1,-N
            push = True   # (a frame made by hand: the debugger's context save)
        elif op in (16, 18) and not w & 1:                                  # b / bc (no link)
            disp = ((w & 0x03FFFFFC) ^ 0x02000000) - 0x02000000 if op == 18 else ((w & 0xFFFC) ^ 0x8000) - 0x8000
            t = (disp if w & 2 else a + disp) & 0xFFFFFFFF
            if t in starts and not (f['start'] <= t < f['end']):
                tails.add(t)
    if fall_through and f['end'] in starts:
        # runs off its end into the next function unless its last word ends the flow
        # (b / ba, unconditional blr / bctr, rfi)
        w = dol.read32(f['end'] - 4)
        op, xo = (w >> 26, (w >> 1) & 0x3FF) if w is not None else (0, 0)
        if not (w is None or (op == 18 and not w & 1) or op == 19 and xo == 50
                or op == 19 and xo in (16, 528) and not w & 1 and (w >> 21) & 0x14 == 0x14):
            tails.add(f['end'])
    return push, pop, tails


class Unwinders:
    """`address in Unwinders(...)`: whether find_unwinders would give that function (without those in `besides`), from
    that function and the ones it branches to alone. The code generator asks about the few functions the Blood program
    leaves to it, and tools/hot_entry.py about those one function calls: looking through the whole program for them took
    most of the time a piece compiled while the game plays needs."""

    def __init__(self, dol, funcs, fall_through=False, besides=()):
        self._dol, self._fall_through, self._besides = dol, fall_through, besides
        self._funcs = {f['start']: f for f in funcs}
        self._facts, self._known = {}, {}

    def __contains__(self, address):
        if address not in self._funcs or address in self._besides:
            return False
        if address not in self._known:
            self._known[address] = self._reaches_one(address)
        return self._known[address]

    def _reaches_one(self, address):
        """Whether it pops a frame it didn't make, or goes on, through functions that make none, to one that does."""
        seen, left = {address}, [address]
        while left:
            start = left.pop()
            if start not in self._facts:
                self._facts[start] = _frame_facts(self._dol, self._funcs[start], self._funcs, self._fall_through)
            push, pop, tails = self._facts[start]
            if push:
                continue
            if pop:
                return True
            left += tails - seen
            seen |= tails
        return False


def needs_mmu(game_id):
    """The game pages memory with the MMU (Pokemon XD, Spider-Man 2, Clone Wars, TimeSplitters
    Future Perfect, Call of Duty 2): its data accesses go through ppc_mmu_ea, which looks
    addresses outside the usual BAT areas up in the game's own page table and raises a DSI
    for a missing page. Only those games pay for the check."""
    return dolphin_needs(game_id, 'DF_MMU')


def sets_page_table(region):
    """The game set up a page table of its own when it last ran (the program writes
    recomp_needs_mmu.txt into the installed game's data when it sees SDR1 set: cpu/cpu.cpp),
    so its accesses need translating (as needs_mmu) even when Dolphin's settings don't say MMU.
    Dolphin looks every access up in the page table anyway (Source/Core/Core/PowerPC/MMU.cpp:
    TranslateAddress tries the BATs, then TranslatePageAddress, in either mode). F-Zero GX maps
    its encrypted module's data at 0x23800000 this way; untranslated, those reads crashed.
    (Not found from an mtspr SDR1: nearly every game has one, the SDK's own.)
    Known up front, without that first run: a game that links the SDK's virtual memory
    library (VMInit / VMBASEInit, named by Dolphin's signature database in its
    sdk_names.txt) pages its memory through it (Crash Tag Team Racing, NFS Most Wanted)."""
    try:
        if os.path.exists(os.path.join(region.data_dir(), 'recomp_needs_mmu.txt')):
            return True
    except Exception:
        pass
    try:
        from game_config import game_file
        with open(game_file('sdk_names.txt'), encoding='utf-8') as fp:
            return any(re.search(r'\b(VMBASEInit|__VMBASESetupVMRegisters)\b', line) for line in fp)
    except Exception:
        return False


def h(v):
    return f'0x{v & 0xFFFFFFFF:X}'


def s32(v):
    # (shifted by 2^31, the signed range is 0 .. 2^32 - 1: wrap there, then shift back)
    return ((v + 0x80000000) & 0xFFFFFFFF) - 0x80000000


def rotate_mask(mask_begin, mask_end):
    """MASK(MB, ME): ones from bit mask_begin through bit mask_end, bit 0 the most significant;
    when mask_begin > mask_end the ones wrap around the word (R6.2.3)."""
    ones_from_begin = 0xFFFFFFFF >> mask_begin
    ones_to_end = (0xFFFFFFFF << (31 - mask_end)) & 0xFFFFFFFF
    if mask_begin <= mask_end:
        return ones_from_begin & ones_to_end
    return ones_from_begin | ones_to_end


# What FuncGen.gen() gives for one function: its display name (or None), the entry indices that
# get a loc_ label, and the entries (prologue, one per instruction word, the fall-through tail)
Body = namedtuple('Body', ('name', 'labels', 'entries'))


# the exact words some analyses look for: an unconditional blr, an unconditional bctr, and a
# blrl (a Gecko code's way of finding its own data)
PLAIN_BLR_WORD = 0x4E800020
PLAIN_BCTR_WORD = 0x4E800420
BLRL_WORD = 0x4E800021
WORD_MASK = 0xFFFFFFFF

# FPSCR: the exception bits mcrfs clears (FX, OX, UX, ZX, XX, the VX* causes) and the reserved
# bit 20 the mtfs* instructions leave clear (R6.9.9)
EXCEPTION_BITS_OF_FPSCR = 0x9FF80700
RESERVED_FPSCR_BIT = 0x800

# one instruction to translate: where it is (as the image has it), its word and decoding,
# whether it is the game's own (lowering and forwarding may touch it), the inserted code it
# belongs to (None outside codes) and its linker-filled kind (None when it is not one)
TranslationSite = namedtuple('TranslationSite',
                             'address word decoded own_instruction inserted_code linker_filled_kind')
# a Gecko insert-assembly code placed at an address of the function
InsertedCode = namedtuple('InsertedCode', 'cave words code_name guard insert_address')


def _indented(lines):
    """The lines one level deeper (inside a C++ block)."""
    return ['\t' + line for line in lines]


def _signed_halfword(value):
    """The low 16 bits of value as a signed number."""
    value &= 0xFFFF
    return value - 0x10000 if value & 0x8000 else value


class FuncGen:
    """Translates one guest function of a unit into C++ (gen() gives its Body). The analyses
    behind the translation are also queries of their own (find_switches, find_lr_jumps,
    find_table_calls, find_forwards, hw_target), and the static classifiers judge single words
    or runs of words without a unit."""

    def __init__(self, unit, func):
        self.unit = unit
        self.func = func
        self.start = func['start']
        self.end = func['end']
        self.word_count = max(0, (self.end - self.start) // 4)
        reader = unit.dol.read32
        self.words = [reader((self.start + 4 * position) & WORD_MASK) for position in range(self.word_count)]
        self.decoded = [decode(word if word is not None else 0) for word in self.words]
        # the five settings of section 3 (a module unit takes them from its release):
        # fprf sets FPSCR FPRF after float results (Release.fprf); div_zero sets FPSCR ZX on a
        # division by zero (Release.div_zero) and accurate_nans gives the PowerPC's NaN results
        # (Release.accurate_nans), and only the few games Dolphin's settings name get those two;
        # mmu translates data addresses through the game's page table (Release.mmu, needs_mmu);
        # low_dcbz skips a dcbz into low MEM1 (Release.low_dcbz, low_dcbz_hack)
        self.fprf, self.div_zero, self.accurate_nans, self.mmu, self.low_dcbz = (
            self._flag(name) for name in ('fprf', 'div_zero', 'accurate_nans', 'mmu', 'low_dcbz'))
        self.overrides = self._setting('overrides', None) or {}
        self.probes = self._setting('probes', None) or {}
        self.patches = self._setting('patches', None) or {}
        self.linker_filled = self._setting('dyn', None) or {}
        self.relocation_index = self._setting('reloc_k', None)
        self.stand_in_range = (self._setting('canon_lo', 0), self._setting('canon_hi', 0))
        # game options' writes into this function: {address: [(new word, option), ...]}
        # (Release.switched), compiled both ways
        self.switched = {address: list(alternatives)
                         for address, alternatives in (self._setting('switched', None) or {}).items()
                         if self._inside_function(address)}
        self.jump_tables = {int(address): list(targets)
                            for address, targets in (func.get('jt') or {}).items()}
        self.analysis_results = {}

    # ---------------------------------------------------------------- unit and addresses

    def _setting(self, name, default):
        """A unit attribute, or its default when the unit has none (R2.3.1)."""
        return getattr(self.unit, name, default)

    def _flag(self, name):
        """A section 3 setting: the unit's own, else its release's, else off."""
        for holder in (self.unit, getattr(self.unit, 'rel', None)):
            if holder is not None and hasattr(holder, name):
                return bool(getattr(holder, name))
        return False

    def _memo(self, key, builder):
        """An analysis result, computed the first time it is asked for."""
        if key not in self.analysis_results:
            self.analysis_results[key] = builder()
        return self.analysis_results[key]

    def _inside_function(self, address):
        return self.start <= address < self.end

    def _entry_index(self, address):
        return 1 + (address - self.start) // 4

    def _label(self, address):
        """The label of an instruction of the function (by its offset, R2.6.5)."""
        return f'loc_{address - self.start:X}'

    @staticmethod
    def _gecko_label(address):
        """The label of a word of an inserted code (by its cave address)."""
        return f'gecko_{address:X}'

    @staticmethod
    def _hex(value):
        """A number in the hex-literal convention merging offsets (R8.3)."""
        return h(value) + 'u'

    def _game_address(self, address):
        """A code address as the game sees it at run time (R4.15.1): a relocatable module's
        stand-in addresses move by its g_ppcModDelta entry."""
        low, high = self.stand_in_range
        if self.relocation_index is not None and low <= address < high:
            return f'({self._hex(address)} + g_ppcModDelta[{self.relocation_index}])'
        return self._hex(address)

    def _word_at(self, address):
        if self._inside_function(address):
            return self.words[(address - self.start) // 4]
        return self.unit.dol.read32(address & WORD_MASK)

    def _translate(self, address):
        translate = getattr(self.unit, 'translate', None)
        return translate(address) if translate is not None else address

    @staticmethod
    def _branch_target(address, decoded):
        """Where a b or bc goes (R4.6.1)."""
        displacement = decoded.li if decoded.op == 'b' else decoded.bd
        return ((0 if decoded.aa else address) + displacement) & WORD_MASK

    # ---------------------------------------------------------------- inserted codes and special words

    def _inserted_codes(self):
        """{address inside the function: [InsertedCode, ...]} in list order (R4.12)."""
        # Gecko C2 codes hooking an instruction of this function (Release.inserts): their
        # PowerPC is recompiled in place of that instruction, and their own branch targets are
        # labels inside that instruction's code (_gecko_label: gecko_<cave address>)
        def build():
            found = {}
            for address, codes in sorted((self._setting('inserts', None) or {}).items()):
                if self._inside_function(address):
                    found[address] = [InsertedCode(cave, list(words), code_name, guard, address)
                                      for cave, words, code_name, guard in codes]
            return found
        return self._memo('inserted codes', build)

    def _inserted_code_at(self, address):
        """The inserted code of this function whose cave holds address, or None."""
        for codes in self._inserted_codes().values():
            for code in codes:
                if code.cave <= address < code.cave + 4 * len(code.words):
                    return code
        return None

    def _call_target_code(self, target):
        """(inserted code, target) for a branch made from inside an inserted code: the cave
        that holds the target as written, else the one holding it once unit.translate has
        moved it (R4.12.2); the code is None when no cave holds either."""
        holder = self._inserted_code_at(target)
        if holder is None:
            target = self._translate(target)
            holder = self._inserted_code_at(target)
        return holder, target

    def _patch_sites(self):
        """The patch sites checked in this function (R4.14.1)."""
        # instructions the game patches while playing (tools/patch_sites.py), checked at run
        # time; not one the linker fills in (its value in memory isn't the built one)
        def build():
            inserted = self._inserted_codes()
            return {address for address in (self._setting('patch_sites', None) or ())
                    if self._inside_function(address) and address not in self.linker_filled
                    and address not in inserted}
        return self._memo('patch sites', build)

    def _stack_jumps(self):
        return {address for address in (self._setting('stack_jumps', None) or ())
                if self._inside_function(address)}

    def _game_own(self, address):
        """The instruction at address is the game's own word (R5.4.2 rule 4)."""
        return (self._inside_function(address) and address not in self._inserted_codes()
                and address not in self.switched and address not in self._patch_sites()
                and address not in self.linker_filled)

    def _local_calls(self):
        """[(call address, target)] of the local calls (R4.8.1)."""
        def build():
            calls = []
            inserted = self._inserted_codes()
            for position, decoded in enumerate(self.decoded):
                address = self.start + 4 * position
                if decoded.op not in ('b', 'bc') or not decoded.lk or address in inserted:
                    continue
                target = self._branch_target(address, decoded)
                if (self._inside_function(target) and target != address + 4
                        and not self.unit.is_func(target)):
                    calls.append((address, target))
            return calls
        return self._memo('local calls', build)

    def _constant_return_addresses(self):
        """Addresses inside the function that a constant built for mtlr points at (R4.8.2)."""
        def build():
            constants, found = {}, set()
            for word in self.words:
                word = word or 0
                primary, field_d, field_a = word >> 26, (word >> 21) & 31, (word >> 16) & 31
                immediate = word & 0xFFFF
                moves_to_lr = primary == 31 and (word >> 1) & 0x3FF == 467 and field_a == 8 \
                    and (word >> 11) & 31 == 0
                if primary == 15 and field_a == 0:
                    constants[field_d] = (immediate << 16) & WORD_MASK
                elif primary == 14 and field_a == field_d and field_d in constants:
                    constants[field_d] = (constants[field_d] + _signed_halfword(immediate)) & WORD_MASK
                elif primary == 24 and field_a == field_d and field_d in constants:
                    constants[field_d] |= immediate
                elif moves_to_lr:
                    value = constants.get(field_d)
                    if (value is not None and self._inside_function(value) and value != self.start
                            and self._inserted_code_at(value) is None):
                        found.add(value)
                elif primary in (16, 18, 36, 37, 38, 44):
                    pass
                else:
                    constants.pop(field_d, None)
            return found
        return self._memo('constant return addresses', build)

    def _local_return_points(self):
        return self._memo('local return points', lambda: frozenset(
            {call + 4 for call, _ in self._local_calls()} | self._constant_return_addresses()))

    def _save_context_return_points(self):
        """The instructions after a relative bl to the runtime's OSSaveContext (R4.2.1 item 4)."""
        def build():
            points = set()
            for position, decoded in enumerate(self.decoded):
                address = self.start + 4 * position
                if decoded.op == 'b' and decoded.lk and not decoded.aa:
                    target = self._branch_target(address, decoded)
                    if self.overrides.get(target) == 'OSSaveContext' and self._inside_function(address + 4):
                        points.add(address + 4)
            return frozenset(points)
        return self._memo('save-context return points', build)

    def _alternative_branch_targets(self):
        """Targets inside the function of the branches game options and code lists write."""
        targets = set()
        for address, alternatives in self.switched.items():
            for word, _option in alternatives:
                decoded = decode(word)
                if decoded.op in ('b', 'bc') and not decoded.lk:
                    target = self._branch_target(address, decoded)
                    if self._inside_function(target):
                        targets.add(target)
        return targets

    def _code_branch_targets(self):
        """(function addresses, cave addresses) the inserted codes' words branch or return to."""
        def build():
            function_targets, cave_targets = set(), set()
            for address, codes in self._inserted_codes().items():
                if self._inside_function(address + 4):
                    function_targets.add(address + 4)
                for code in codes:
                    for position, word in enumerate(code.words[:-1]):
                        word_address = code.cave + 4 * position
                        decoded = decode(word)
                        constant = self._code_constant_count_target(code, position)
                        if constant is not None and self._inside_function(constant):
                            function_targets.add(constant)
                        if decoded.op not in ('b', 'bc'):
                            continue
                        target = self._branch_target(word_address, decoded)
                        # (Addendum 5 F1: a bcl into its own code becomes an indirect call and
                        # asks for no label, neither at its target nor after it)
                        conditional_call_within_own_code = (
                            decoded.op == 'bc' and decoded.lk and target != word_address + 4
                            and self._call_target_code(target)[0] is code)
                        if conditional_call_within_own_code:
                            continue
                        if self._inserted_code_at(target) is not None:
                            cave_targets.add(target)
                            if decoded.lk:
                                cave_targets.add(word_address + 4)
                            continue
                        target = self._translate(target)
                        if self._inserted_code_at(target) is not None:
                            cave_targets.add(target)
                        elif not decoded.lk and self._inside_function(target):
                            function_targets.add(target)
            return function_targets, cave_targets
        return self._memo('code branch targets', build)

    def _label_addresses(self):
        """Every seen way into the function's code: the addresses that get labels (R4.2.1)."""
        def build():
            seen_label_addresses = set()
            for position, decoded in enumerate(self.decoded):
                address = self.start + 4 * position
                if decoded.op in ('b', 'bc') and not decoded.lk:
                    seen_label_addresses.add(self._branch_target(address, decoded))
            seen_label_addresses |= self._alternative_branch_targets()
            for targets in self.jump_tables.values():
                seen_label_addresses.update(targets)
            seen_label_addresses.update(site + 4 for site in self._patch_sites())
            seen_label_addresses |= self._save_context_return_points()
            seen_label_addresses.update(target for _, target in self._local_calls())
            seen_label_addresses |= self._local_return_points()
            seen_label_addresses |= self._code_branch_targets()[0]
            return frozenset(address for address in seen_label_addresses if self._inside_function(address))
        return self._memo('label addresses', build)

    # ---------------------------------------------------------------- task switches and code jumps

    def find_switches(self):
        """{address: 'blr' or 'bctr'} of the function's task switches (R4.10.1)."""
        def build():
            switches = {}
            if self.relocation_index is not None:
                return switches
            for position, word in enumerate(self.words):
                if word not in (PLAIN_BLR_WORD, PLAIN_BCTR_WORD):
                    continue
                address = self.start + 4 * position
                eight_before = [self.unit.dol.read32((address - 4 * back) & WORD_MASK) or 0
                                for back in range(8, 0, -1)]
                kind = FuncGen.task_switch_kind(eight_before, word)
                if kind is None:
                    own_before = [earlier or 0 for earlier in self.words[max(0, position - 32):position]]
                    kind = FuncGen.context_return_kind(own_before, word)
                if kind is not None:
                    switches[address] = kind
            return switches
        return self._memo('task switches', build)

    @staticmethod
    def _calls_or_returns(word):
        """bl/bcl, blrl, bctrl, or an unconditional blr/bctr (the code-jump search's stops)."""
        primary = word >> 26
        if primary in (16, 18):
            return bool(word & 1)
        if primary == 19 and (word >> 1) & 0x3FF in (16, 528):
            return bool(word & 1) or (word >> 21) & 0x14 == 0x14
        return False

    @staticmethod
    def _moved_to_link_register(word):
        """The register an mtlr word moves to LR, or None."""
        if word is None:
            return None
        decoded = decode(word)
        return decoded.rs if decoded.op == 'mtspr' and decoded.spr == LINK_REGISTER_SPR else None

    def _code_jump(self, address, judged_as_plain=False):
        """A blr that jumps to code just loaded (R4.10.2)."""
        if not judged_as_plain and self._word_at(address) != PLAIN_BLR_WORD:
            return False
        register = self._moved_to_link_register(self._word_at(address - 4))
        if not register:
            return False
        sync_word, isync_word = self._word_at(address - 12), self._word_at(address - 8)
        if (sync_word is not None and isync_word is not None and decode(sync_word).op == 'sync'
                and decode(isync_word).op == 'isync'):
            return True
        # The same with other code between the "sync; isync" and the "mtlr rN": the Ocarina of
        # Time MultiPack disc's exec loader (8130064C, code the game loads itself) syncs, then
        # clears 4 MB from its own load address with a dcbz/dcbf loop (itself, its stack and the
        # whole loader included) and jumps to the new program with "mtlr r31; blr". Compiled as a
        # return, that went back into the wiped loader's main loop, which called its next
        # function, now zeros (an "illegal instruction 00000000" FATAL). So: in the function's
        # last 24 words before the blr, an "mtlr rN" (N other than r0) right before it, no "mflr
        # rN" (that would be a saved return address: the same loader's 813001CC is "mflr r31;
        # bl; bl; mtlr r31; blr", a real return), and walking back from the mtlr an adjacent
        # "sync; isync" before any call or return.
        window = [self._word_at(probe) for probe in range(max(self.start, address - 96), address, 4)]
        if not window or any(word is None for word in window):
            return False
        for word in window:
            decoded = decode(word)
            if decoded.op == 'mfspr' and decoded.spr == LINK_REGISTER_SPR and decoded.rd == register:
                return False
        for position in range(len(window) - 2, 0, -1):
            if decode(window[position]).op == 'isync' and decode(window[position - 1]).op == 'sync':
                return True
            if self._calls_or_returns(window[position]):
                return False
        return False

    # ---------------------------------------------------------------- LR jumps and table calls

    def _lr_jump_skip(self):
        def build():
            # (a module's linker_filled is for all of its functions: mostly the longer list by far)
            filled = self.linker_filled
            if len(filled) > self.word_count:
                filled = filter(filled.__contains__, range(self.start, self.end, 4))
            return frozenset({*self.switched, *self._inserted_codes(), *self._patch_sites(),
                              *(address for address in filled if self._inside_function(address))})
        return self._memo('lr jump skip', build)

    def _lr_jump_targets(self):
        return self._memo('lr jump targets', lambda: frozenset(
            self._label_addresses() | self._local_return_points() | set(self._setting('hot_entries', None) or ())))

    def find_lr_jumps(self):
        """{blr address: kind} of the blrs that hand LR to the runtime (R7.3.4)."""
        def build():
            jumps = {}
            skip, targets = self._lr_jump_skip(), self._lr_jump_targets()
            stack_jumps, switches = self._stack_jumps(), self.find_switches()
            for position, decoded in enumerate(self.decoded):
                address = self.start + 4 * position
                if decoded.op != 'bclr' or decoded.lk or address in skip:
                    continue
                if address in stack_jumps or address in switches:
                    continue
                kind = FuncGen.lr_jump_kind(self.unit.dol.read32, self.start, address, targets, skip)
                if kind is None or kind[0] in ('load', 'computed'):
                    continue
                if kind[0] == 'const' and self._inside_function(kind[1]):
                    continue
                if self._code_jump(address, judged_as_plain=True):
                    continue
                jumps[address] = kind
            return jumps
        return self._memo('lr jumps', build)

    def find_table_calls(self):
        """The blrl addresses that call through a handler table (R4.9.4, R7.4.1)."""
        def build():
            calls = set()
            if self.start not in (self._setting('unwinders_ft', None) or ()):
                return calls
            skip, targets = self._lr_jump_skip(), self._lr_jump_targets()
            read32 = self.unit.dol.read32
            for position, decoded in enumerate(self.decoded):
                address = self.start + 4 * position
                if decoded.op != 'bclr' or not decoded.lk or address in skip:
                    continue
                def read_as_plain(probe, call_address=address):
                    return PLAIN_BLR_WORD if probe == call_address else read32(probe)
                kind = FuncGen.lr_jump_kind(read_as_plain, self.start, address, targets, skip)
                if kind is not None and kind[0] == 'table':
                    calls.add(address)
            return calls
        return self._memo('table calls', build)

    # ---------------------------------------------------------------- constants for lowering (R5.4.3)

    def _lowering_allowed(self):
        if self._inserted_codes() or self.find_switches():
            return False
        return any(word is not None and word >> 26 == 15 and (word >> 16) & 31 == 0 and word & 0xFFFF == 0xCC00
                   for word in self.words)

    def _flow_edge_targets(self, address, decoded):
        """The words control can go to from one word, inside or outside the function."""
        op = decoded.op
        leaves = ((op == 'b' and not decoded.lk) or op == 'rfi'
                  or (op in ('bclr', 'bcctr') and not decoded.lk and decoded.bo & 0x14 == 0x14))
        edge_targets = [] if leaves else [address + 4]
        if op in ('b', 'bc'):
            edge_targets.append(self._branch_target(address, decoded))
        if op == 'bcctr' and not decoded.lk and address in self.jump_tables:
            edge_targets.extend(self.jump_tables[address])
        return edge_targets

    def _constant_step(self, known, address, word, decoded):
        """The known register values after one word (R5.4.3 transfer)."""
        if not self._game_own(address):
            return {}
        if is_call(word):
            for register in (0,) + tuple(range(3, 13)):
                known.pop(register, None)
            return known
        written = gpr_writes(word)
        if written is None:
            return {}
        if not written:
            return known
        op, computed = decoded.op, None
        if op in ('addi', 'addis'):
            source = 0 if decoded.ra == 0 else known.get(decoded.ra)
            if source is not None:
                step = decoded.simm if op == 'addi' else decoded.uimm << 16
                computed = (decoded.rd, source + step)
        elif op in ('ori', 'oris'):
            source = known.get(decoded.rs)
            if source is not None:
                computed = (decoded.ra, source | (decoded.uimm if op == 'ori' else decoded.uimm << 16))
        elif op == 'or' and decoded.rs == decoded.rb:
            source = known.get(decoded.rs)
            if source is not None:
                computed = (decoded.ra, source)
        elif op in ('lwzu', 'lbzu', 'stwu', 'stbu', 'lhzu', 'lhau', 'sthu'):
            source = known.get(decoded.ra)
            if source is not None:
                computed = (decoded.ra, source + decoded.simm)
        for register in written:
            known.pop(register, None)
        if computed is not None:
            known[computed[0]] = computed[1] & WORD_MASK
        return known

    def _constants_before(self):
        """{address: {register: value}} known before each word of a function that may lower
        hardware accesses; {} for any other function."""
        def build():
            if not self._lowering_allowed():
                return {}
            assumes_nothing = ({self.start} | self._local_return_points() | self._save_context_return_points()
                               | {site + 4 for site in self._patch_sites()} | self._alternative_branch_targets())
            states = [None] * self.word_count
            pending = []
            for address in sorted(assumes_nothing):
                if self._inside_function(address):
                    states[(address - self.start) // 4] = {}
                    pending.append((address - self.start) // 4)
            fixed = set(pending)
            while pending:
                position = pending.pop()
                address = self.start + 4 * position
                after = self._constant_step(dict(states[position]), address, self.words[position] or 0,
                                            self.decoded[position])
                for edge_target in self._flow_edge_targets(address, self.decoded[position]):
                    if not self._inside_function(edge_target):
                        continue
                    edge_target_position = (edge_target - self.start) // 4
                    if edge_target_position in fixed:
                        continue
                    current = states[edge_target_position]
                    merged = dict(after) if current is None else {
                        register: value for register, value in current.items() if after.get(register) == value}
                    if merged != current:
                        states[edge_target_position] = merged
                        pending.append(edge_target_position)
            return {self.start + 4 * position: state for position, state in enumerate(states) if state}
        return self._memo('constants before', build)

    def hw_target(self, addr, op, base_reg, simm):
        """(block name, address) when the access at addr is lowered to its hardware block
        (R5.4.2), else None. op is the plain D form's name (Addendum A1)."""
        if not MMIO_LOWER or op not in HW_SIZES or base_reg in (0, 1, 2, 13):
            return None
        if not self._game_own(addr):
            return None
        base_value = self._constants_before().get(addr, {}).get(base_reg)
        if base_value is None:
            return None
        target = (base_value + simm) & WORD_MASK
        block = hw_block(target)
        if block is None or target % HW_SIZES[op]:
            return None
        return block, target

    # ---------------------------------------------------------------- stack slot forwarding (R5.5)

    def _forwarding_walk_label_addresses(self):
        return self._memo('forwarding walk label addresses', lambda: frozenset(
            self._label_addresses() | self._local_return_points() | self._save_context_return_points()
            | {site + 4 for site in self._patch_sites()} | {address + 4 for address in self._inserted_codes()}
            | self._stack_jumps()))

    def _forwarding_candidate(self, position):
        """(load kind, [(store address, part)]) when the load at position takes its value from
        the stores just before it, else None."""
        load_address = self.start + 4 * position
        load = self.decoded[position]
        offset, size = load.simm, (8 if load.op == 'lfd' else 4)
        needed = set(range(offset, offset + size))
        walk_label_addresses = self._forwarding_walk_label_addresses()
        if load_address in walk_label_addresses:
            return None
        participating = []
        probe, steps = load_address - 4, 0
        while needed:
            if probe < self.start or steps >= FWD_LOOKBACK:
                return None
            steps += 1
            word = self._word_at(probe)
            if word is None or not self._game_own(probe) or probe in self.patches:
                return None
            decoded = decode(word)
            if decoded.op in FWD_BARRIERS or is_call(word):
                return None
            written = gpr_writes(word)
            if written is None or 1 in written:
                return None
            stored = stack_store(word, decoded.op)
            if stored == 'any':
                return None
            if stored is not None:
                covered = needed & set(range(*stored))
                if covered:
                    participating.append((probe, stored[0], decoded.op))
                    needed -= covered
            if needed and probe in walk_label_addresses:
                return None
            probe -= 4
        if load.op == 'lfd':
            shape = sorted((low, op) for _, low, op in participating)
            if shape != [(offset, 'stw'), (offset + 4, 'stw')]:
                return None
            by_low = {low: store for store, low, _ in participating}
            return 'pair', [(by_low[offset], 'high'), (by_low[offset + 4], 'low')]
        if len(participating) != 1 or participating[0][2] != 'stfd':
            return None
        store, low, _ = participating[0]
        if low == offset:
            return 'word', [(store, 'high')]
        if low == offset - 4:
            return 'word', [(store, 'low')]
        return None

    def find_forwards(self):
        """{address: role}: ('st', slot, store op) for a store whose value is kept, ('ld', kind,
        parts) for a load that takes kept values (R5.5)."""
        def build():
            roles = {}
            if not STACK_FORWARD or self.find_switches() or self._inserted_codes():
                return roles
            slots = {}
            for position, decoded in enumerate(self.decoded):
                address = self.start + 4 * position
                if decoded.op not in ('lwz', 'lfd') or decoded.ra != 1:
                    continue
                if not self._game_own(address) or address in self.patches:
                    continue
                plan = self._forwarding_candidate(position)
                if plan is None:
                    continue
                kind, stores = plan
                parts = []
                for store, part in stores:
                    slot = slots.setdefault(store, len(slots))
                    roles[store] = ('st', slot, self.decoded[(store - self.start) // 4].op)
                    parts.append((slot, part))
                roles[address] = ('ld', kind, tuple(parts))
            return roles
        return self._memo('stack slot forwarding', build)

    # ---------------------------------------------------------------- static classifiers (section 7)

    @staticmethod
    def gpr_written(word, n):
        """Whether the word can change GPR n (R7.1.1; an over-cautious yes is allowed)."""
        primary, field_d, field_a = word >> 26, (word >> 21) & 31, (word >> 16) & 31
        extended, extended_xo = (word >> 1) & 0x3FF, (word >> 1) & 0x1FF
        if primary in (16, 17, 18, 19, 10, 11, 3, 2, 47, 48, 50, 52, 54, 36, 38, 44, 59, 63, 56, 60):
            return False
        if primary in (37, 39, 45, 49, 51, 53, 55, 57, 61):
            return n == field_a
        if primary == 4:
            return n == field_a if (word >> 1) & 0x3F in (38, 39) else False
        if primary == 46:
            return n >= field_d
        if primary in (7, 8, 12, 13, 14, 15, 32, 34, 40, 42):
            return n == field_d
        if primary in (33, 35, 41, 43):
            return n in (field_d, field_a)
        if primary in (20, 21, 23) or 24 <= primary <= 29:
            return n == field_a
        if primary == 31:
            if extended in (0, 32, 4, 86, 54, 278, 470, 1014, 982, 246, 598, 854, 150, 151, 215, 407,
                            662, 918, 663, 727, 695, 759, 983, 467, 144, 146, 210, 242, 306, 566, 370):
                return n == field_a if extended in (695, 759) else False
            if extended in (183, 247, 439):
                return n == field_a
            if extended in (597, 533):
                return True
            if extended in (28, 60, 444, 412, 124, 316, 284, 476, 24, 536, 792, 824, 26, 922, 954):
                return n == field_a
            if extended_xo in (266, 10, 138, 202, 234, 40, 8, 136, 200, 232, 104, 235, 75, 11, 491, 459):
                return n == field_d
            if extended in (23, 87, 279, 343, 534, 790, 20, 339, 83, 19, 371, 595, 659):
                return n == field_d
            if extended in (55, 119, 311, 375):
                return n in (field_d, field_a)
        return n in (field_d, field_a)

    @staticmethod
    def _walk_stops(read32, probe, targets, skip):
        """A straight-run walk ends at probe (a join or a skipped word), or its word when not."""
        if probe + 4 in targets or probe in skip:
            return None
        return read32(probe)

    @staticmethod
    def _register_made_from_stack(read32, start, register, address, targets, skip):
        """'May be made from r1' for register at address (R7.2.1)."""
        probe = address - 4
        while probe >= start:
            word = FuncGen._walk_stops(read32, probe, targets, skip)
            if word is None:
                return True
            decoded = decode(word)
            op = decoded.op
            if op in ('b', 'rfi') and not decoded.lk:
                return True
            if op in ('bclr', 'bcctr') and not decoded.lk and decoded.bo & 0x14 == 0x14:
                return True
            if op in ('b', 'bc', 'bclr', 'bcctr') and decoded.lk:
                return True
            if FuncGen.gpr_written(word, register):
                if op in ('addi', 'addis') and decoded.ra == 0:
                    return False
                if op in ('lwz', 'lwzu') and decoded.rd == register:
                    if decoded.ra == 1:
                        return True
                    return FuncGen._register_made_from_stack(read32, start, decoded.ra, probe, targets, skip)
                if op == 'addi':
                    return FuncGen._register_made_from_stack(read32, start, decoded.ra, probe, targets, skip)
                if (op == 'or' and decoded.rs == decoded.rb) or op in ('ori', 'oris'):
                    return FuncGen._register_made_from_stack(read32, start, decoded.rs, probe, targets, skip)
                return True
            probe -= 4
        return register == 1

    @staticmethod
    def _register_last_write(read32, start, register, address, targets, skip):
        """(address, word) of the last word before address that may write register, or None
        (R7.2.2)."""
        probe = address - 4
        while probe >= start:
            word = FuncGen._walk_stops(read32, probe, targets, skip)
            if word is None:
                return None
            decoded = decode(word)
            op = decoded.op
            if op == 'b' or op == 'rfi' or (op == 'bc' and decoded.lk):
                return None
            if op in ('bclr', 'bcctr') and (decoded.lk or decoded.bo & 0x14 == 0x14):
                return None
            if FuncGen.gpr_written(word, register):
                return probe, word
            probe -= 4
        return None

    @staticmethod
    def _small_table_index(read32, start, register, address, targets, skip):
        """Whether register holds a small table index at address (R7.2.3)."""
        last = FuncGen._register_last_write(read32, start, register, address, targets, skip)
        if last is None:
            return False
        write_address, word = last
        decoded = decode(word)
        if decoded.op != 'rlwinm' or decoded.ra != register:
            return False
        if not decoded.mb <= decoded.me <= 29:
            return False
        if decoded.mb >= 16:
            return True
        if decoded.sh > 8:
            return False
        source = FuncGen._register_last_write(read32, start, decoded.rs, write_address, targets, skip)
        if source is None:
            return False
        source_decoded = decode(source[1])
        return source_decoded.op in ('lbz', 'lbzu', 'lbzx', 'lbzux') and source_decoded.rd == decoded.rs

    @staticmethod
    def lr_jump_kind(read32, start, addr, targets=(), skip=()):
        """What LR holds when the blr at addr runs, judged from the code before it (R7.3)."""
        word = read32(addr)
        if word == PLAIN_BLR_WORD:
            return FuncGen._classify_plain_return(read32, start, addr, set(targets), set(skip))
        if word is None:
            return None
        decoded = decode(word)
        if decoded.op != 'bclr' or decoded.lk or not decoded.bo & 4:
            return None
        def substituted(probe):
            return PLAIN_BLR_WORD if probe == addr else read32(probe)
        kind = FuncGen._classify_plain_return(substituted, start, addr, set(targets), set(skip))
        return kind if kind is not None and kind[0] == 'table' else None

    @staticmethod
    def _classify_plain_return(read32, start, address, targets, skip):
        """The walk of R7.3.3 for a plain blr at address."""
        followed, adjustments = None, []
        probe = address - 4
        while probe >= start:
            word = FuncGen._walk_stops(read32, probe, targets, skip)
            if word is None:
                return None
            decoded = decode(word)
            op = decoded.op
            if (op == 'b' and not decoded.lk) or op == 'rfi':
                return None
            if op in ('bc', 'bclr', 'bcctr') and not decoded.lk and decoded.bo & 0x14 == 0x14:
                return None
            if op in ('lwz', 'lwzu') and decoded.rd == 1 and decoded.ra != 1:
                return None
            # after the mtlr: LR set again by the call. Before it: the callee may change a
            # volatile register, and its return point is a way in of its own (a longjmp-like
            # jump resumes there, Cpu_RunFromReturnPoint), so a value isn't followed past one
            if op in ('b', 'bc', 'bclr', 'bcctr') and decoded.lk:
                return None
            if followed is None:
                if op == 'mtspr' and decoded.spr == LINK_REGISTER_SPR:
                    followed = decoded.rs
                probe -= 4
                continue
            if op == 'mfspr' and decoded.spr == LINK_REGISTER_SPR and decoded.rd == followed:
                return None
            if not FuncGen.gpr_written(word, followed):
                probe -= 4
                continue
            source = None
            if op in ('addi', 'addis') and decoded.ra == 0:
                value = decoded.simm if op == 'addi' else decoded.uimm << 16
                for adjust in reversed(adjustments):
                    value = adjust(value)
                return 'const', value & WORD_MASK
            if op in ('addi', 'addis'):
                step = decoded.simm if op == 'addi' else decoded.uimm << 16
                adjustments.append(lambda value, step=step: value + step)
                source = decoded.ra
            elif op == 'ori':
                adjustments.append(lambda value, bits=decoded.uimm: value | bits)
                source = decoded.rs
            elif op == 'or' and decoded.rs == decoded.rb:
                source = decoded.rs
            elif op in ('lwz', 'lwzu', 'lwzx', 'lwzux', 'lmw'):
                indexed = op in ('lwzx', 'lwzux')
                if indexed and decoded.ra != 0:
                    for table, index in ((decoded.ra, decoded.rb), (decoded.rb, decoded.ra)):
                        if (table not in (0, 1)
                                and not FuncGen._register_made_from_stack(read32, start, table, probe, targets, skip)
                                and FuncGen._small_table_index(read32, start, index, probe, targets, skip)):
                            return 'table', table, index
                if decoded.ra == 1 or FuncGen._register_made_from_stack(read32, start, decoded.ra, probe,
                                                                        targets, skip):
                    return None
                return 'load', decoded.ra, (None if indexed else decoded.simm)
            elif decoded.ra == 1 and op in INTEGER_LOAD_FORMS:
                return None
            else:
                return 'computed', word
            followed = source
            if followed in (1, 2, 13):
                return None
            probe -= 4
        if followed is not None and 3 <= followed <= 10 and not adjustments:
            return 'entry', followed
        return None

    @staticmethod
    def _kept_words_after(words_before, ends_run):
        """The words after the last one ends_run accepts."""
        kept = list(words_before)
        for position in range(len(kept) - 1, -1, -1):
            if ends_run(kept[position]):
                return kept[position + 1:]
        return kept

    @staticmethod
    def _ends_flow(word):
        """An unconditional blr or bctr, or a b without link."""
        primary = word >> 26
        if primary == 18:
            return not word & 1
        return (primary == 19 and (word >> 1) & 0x3FF in (16, 528) and not word & 1
                and (word >> 21) & 0x14 == 0x14)

    @staticmethod
    def task_switch_kind(words_before, word):
        """'blr' / 'bctr' when the word ends a switch to another stack (R7.5.1), else None."""
        kinds = {PLAIN_BLR_WORD: 'blr', PLAIN_BCTR_WORD: 'bctr'}
        if word not in kinds:
            return None
        kept = FuncGen._kept_words_after(words_before, FuncGen._ends_flow)
        stack_loads = [position for position, earlier in enumerate(kept)
                       if earlier >> 26 == 32 and (earlier >> 21) & 31 == 1 and (earlier >> 16) & 31 != 1]
        if not stack_loads:
            return None
        for later in kept[stack_loads[-1] + 1:]:
            moves_stack = (later >> 26 in (14, 32) and (later >> 21) & 31 == 1 and (later >> 16) & 31 == 1)
            if moves_stack:
                return None
        wanted_spr = LINK_REGISTER_SPR if word == PLAIN_BLR_WORD else COUNT_REGISTER_SPR
        for earlier in kept:
            decoded = decode(earlier)
            if decoded.op == 'mtspr' and decoded.spr == wanted_spr and (
                    wanted_spr == COUNT_REGISTER_SPR or decoded.rs != 0):
                return kinds[word]
        return None

    @staticmethod
    def context_return_kind(words_before, word):
        """'blr' when the blr returns into a context whose stack was just loaded (R7.6.1)."""
        if word != PLAIN_BLR_WORD:
            return None
        kept = FuncGen._kept_words_after(
            words_before, lambda earlier: FuncGen._ends_flow(earlier) or earlier >> 26 == 16)
        stack_moves = [position for position, earlier in enumerate(kept)
                       if decode(earlier).op == 'or' and (earlier >> 16) & 31 == 1
                       and (earlier >> 21) & 31 == (earlier >> 11) & 31 != 1]
        if not stack_moves:
            return None
        loaded = set()
        for later in kept[stack_moves[-1] + 1:]:
            decoded = decode(later)
            if decoded.op == 'lwz' and decoded.ra == 1:
                if decoded.rd == 1:
                    return None
                loaded.add(decoded.rd)
            elif decoded.op == 'mtspr' and decoded.spr == LINK_REGISTER_SPR and decoded.rs != 0 \
                    and decoded.rs in loaded:
                return 'blr'
        return None

    # ---------------------------------------------------------------- the body

    def gen(self):
        """Translates the function: Body(display name, label indices, entries) (R2.8.1)."""
        for address in sorted(self._stack_jumps()):
            if self._word_at(address) != PLAIN_BLR_WORD:
                raise ValueError(f'stack jump at {address:08X} is not a plain blr: '
                                 f'{decode(self._word_at(address) or 0).op}')
        entries = [self._prologue_text()]
        falls_through = True
        for position in range(self.word_count):
            lines, falls_through = self._word_entry(position)
            entries.append(self._entry_text(lines))
        entries.append(self._entry_text(self._tail_call_lines(self.end) if falls_through else []))
        labels = frozenset(self._entry_index(address) for address in self._label_addresses())
        return Body(display_name(self.func), labels, entries)

    @staticmethod
    def _entry_text(lines):
        return '\n'.join('\t' + line for line in lines)

    def _prologue_text(self):
        """The call count first, then every variable later code may need (R4.1.2)."""
        # where the function returns to (incoming_lr): a hook at a patch site may return for
        # it, and code the game wrote over an instruction this function can't run (ppc_illegal)
        # runs in the interpreter until the function returns
        lines = [f'PPC_COUNT_CALL({self._hex(self.start)});',
                 '[[maybe_unused]] const uint32_t incoming_lr = ctx.lr;']
        # a task switch in here (find_switches): r1 on entry, and r1 just before the stack is
        # switched (PPC_STACK_SWITCH, runtime/cpu/ppc_context.h)
        if self.find_switches():
            lines += ['[[maybe_unused]] const uint32_t incoming_r1 = ctx.r[1];',
                      '[[maybe_unused]] uint32_t r1_before_switch = ctx.r[1];']
        # the slots of the stack loads that take their value from the stores just before them
        # (find_forwards: CodeWarrior's int <-> double conversions)
        slot_count = len({role[1] for role in self.find_forwards().values() if role[0] == 'st'})
        lines += [f'uint64_t slot_value_{slot} = 0; bool slot_ready_{slot} = false;' for slot in range(slot_count)]
        return self._entry_text(lines)

    def _word_entry(self, position):
        """The entry of one word of the function (R4.3.1)."""
        address = self.start + 4 * position
        codes = self._inserted_codes().get(address)
        if codes:
            return self._inserted_entry_lines(address, codes)
        lines, falls_through = self._own_word_lines(address)
        if address in self._patch_sites():
            lines = self._patch_site_lines(address) + lines
        return lines, falls_through

    def _own_word_lines(self, address):
        """The game's word at address, or its alternatives when options write others (R4.13)."""
        if address in self.switched:
            return self._alternative_lines(address)
        return self._instruction_lines(address)

    def _instruction_lines(self, address):
        """The image's own instruction: probe, patch, then its behaviour (R4.3.1 items 3-8)."""
        position = (address - self.start) // 4
        word = self.words[position]
        site = TranslationSite(address, word if word is not None else 0, self.decoded[position],
                               self._game_own(address), None, self.linker_filled.get(address))
        lines = []
        if address in self.probes:
            slot, register = self.probes[address]
            lines.append(f'g_tasProbe[{slot}] = ctx.r[{register}];')
        if address in self.patches:
            return lines + [self.patches[address]], True
        translated, falls_through = self._translate_site(site)
        return lines + translated, falls_through

    def _patch_site_lines(self, address):
        """The run-time check of a word plugin loaders patch while playing (R4.14.1)."""
        # a patch site (tools/patch_sites.py): when the word in memory isn't the one built
        # here, the interpreter runs it (a hook's branch) and the code goes on after it, or
        # returns if the patch returned (runtime/cpu/cpu.cpp ppc_patch_site). The word is
        # written in decimal: the release merge treats hex literals as addresses (LIT).
        word = self.words[(address - self.start) // 4] or 0
        here = self._game_address(address)
        return ([f'if (ld32n(base, {here}) != {word}u) {{',
                 f'\tif (ppc_patch_site(ctx, base, {here}, incoming_lr)) return;']
                + _indented(self._jump_to_function_address(address, address + 4)) + ['}'])

    def _guard_condition(self, guard):
        """The test of a game option or of a code-list condition (R4.12.1, R4.13.1)."""
        if isinstance(guard, (tuple, list)):
            if guard[0] == 'hook':
                return f'Gecko_HookOn({self._hex(guard[1])})'
            return f'PPC_OPTION_ON({guard[1]})'
        return f'PPC_OPTION_ON({guard})'

    def _alternative_lines(self, address):
        """Latest alternative first, each under its guard, then the game's own word (R4.13)."""
        lines, any_falls = [], False
        for word, option in reversed(self.switched[address]):
            opening = 'if' if not lines else '} else if'
            lines.append(f'{opening} ({self._guard_condition(option)}) {{')
            site = TranslationSite(address, word, decode(word), False, None, None)
            alternative, falls_through = self._translate_site(site)
            lines += _indented(alternative)
            any_falls = any_falls or falls_through
        own, falls_through = self._instruction_lines(address)
        lines += ['} else {'] + _indented(own) + ['}']
        return lines, any_falls or falls_through

    def _inserted_entry_lines(self, address, codes):
        """Guarded codes latest first, the unguarded one, else the game's word (R4.12.1)."""
        lines = []
        # (at most one unguarded code: tools/gecko.py keeps only the latest code with the same
        # switch)
        guarded = [code for code in codes if code.guard is not None]
        unguarded = [code for code in codes if code.guard is None]
        for code in reversed(guarded):
            lines += ([f'if ({self._guard_condition(code.guard)}) {{']
                      + _indented(self._inserted_code_lines(code)) + ['}'])
        if unguarded:
            return lines + self._inserted_code_lines(unguarded[0]), False
        own, falls_through = self._own_word_lines(address)
        return lines + own, falls_through

    def _inserted_code_lines(self, code):
        """One code's words at its cave; its last word goes back to the word after its
        address (R4.12.2)."""
        inserted_code_label_addresses = self._code_branch_targets()[1]
        lines = []
        for position, word in enumerate(code.words):
            word_address = code.cave + 4 * position
            if word_address in inserted_code_label_addresses:
                lines.append(f'{self._gecko_label(word_address)}: ;')
            if position == len(code.words) - 1:
                lines += self._jump_to_function_address(word_address, code.insert_address + 4)
                break
            site = TranslationSite(word_address, word, decode(word), False, code, None)
            lines += self._translate_site(site)[0]
        return lines

    # ---------------------------------------------------------------- dispatch

    def _translate_site(self, site):
        """The behaviour of one instruction: (lines, whether control can fall through)."""
        if site.linker_filled_kind is not None:
            if site.linker_filled_kind == 'rel24':
                return self._linker_filled_branch_lines(site)
            if site.decoded.op not in LINKER_FILLED_IMMEDIATE_FORMS:
                raise ValueError(f'linker-filled value at {site.address:08X} in {site.decoded.op}, '
                                 'which cannot read it from memory')
        translator = INSTRUCTION_TRANSLATORS.get(site.decoded.op)
        if translator is None:
            return self._illegal_lines(site)
        lines, falls_through = translator(self, site)
        if self.find_switches() and self._sets_stack_from_elsewhere(site.decoded):
            lines = ['r1_before_switch = ctx.r[1];'] + lines
        return lines, falls_through

    @staticmethod
    def _sets_stack_from_elsewhere(decoded):
        """lwz r1,d(rA) with rA != 1, or mr r1,rS with S != 1 (R4.10.4)."""
        if decoded.op == 'lwz':
            return decoded.rd == 1 and decoded.ra != 1
        return decoded.op == 'or' and decoded.ra == 1 and decoded.rs == decoded.rb and decoded.rs != 1

    def _illegal_lines(self, site):
        """A word that is not translated: the interpreter runs it (R4.16.1)."""
        return [f'if (ppc_illegal(ctx, base, {self._game_address(site.address)}, {site.word}u, incoming_lr)) '
                'return;'], True

    def _linker_filled_branch_lines(self, site):
        """A b/bl the module's linker fills in: its target read from memory (R4.15.2)."""
        decoded = site.decoded
        if decoded.op != 'b' or decoded.aa:
            raise ValueError(f'linker-filled branch at {site.address:08X} is not a relative b/bl: {decoded.op}')
        lines = ['{', f'\tconst uint32_t here = {self._game_address(site.address)};',
                 '\tconst uint32_t word = ld32n(base, here);',
                 '\tconst uint32_t target = here + (uint32_t)((int32_t)((word & 0x03FFFFFCu) << 6) >> 6);']
        if decoded.lk:
            return lines + ['\tctx.lr = here + 4u;', '\tPPC_CALL_INDIRECT(target);', '}'], True
        return lines + ['\tPPC_CALL_INDIRECT(target);', '\treturn;', '}'], False

    def _immediate_texts(self, site):
        """The instruction's 16-bit immediate in each form a translator needs; a linker-filled
        one is read from the instruction in memory at run time (R4.15.2)."""
        if site.linker_filled_kind is not None:
            halfword = f'ld16n(base, {self._game_address(site.address)} + 2u)'
            return {'signed': f'(uint32_t)(int32_t)(int16_t){halfword}', 'unsigned': halfword,
                    'shifted': f'({halfword} << 16)', 'signed_number': f'(int32_t)(int16_t){halfword}'}
        decoded = site.decoded
        return {'signed': self._hex(decoded.simm), 'unsigned': self._hex(decoded.uimm),
                'shifted': self._hex(decoded.uimm << 16), 'signed_number': str(decoded.simm)}

    # ---------------------------------------------------------------- jumps, calls and returns

    def _jump_to_function_address(self, source, target):
        """Control goes on at target: its label, else a tail call (R4.6.1); an interrupt check
        first when the jump goes backwards. (Also into another function: a loop can be spread
        over several, and one of its jumps goes backwards. One that waits for what an interrupt
        handler writes would never end.)"""
        check = ['PPC_CHECK_IRQ();'] if target <= source else []
        if self._inside_function(target):
            return check + [f'goto {self._label(target)};']
        return check + self._tail_call_lines(target)

    def _jump_lines(self, site, target):
        """A branch without link to target, from the function or from an inserted code."""
        if self._inserted_code_at(target) is None and site.inserted_code is not None:
            target = self._translate(target)
        if self._inserted_code_at(target) is not None:
            check = ['PPC_CHECK_IRQ();'] if target <= site.address else []
            return check + [f'goto {self._gecko_label(target)};']
        return self._jump_to_function_address(site.address, target)

    def _tail_call_lines(self, target):
        """Leaving the function for target; LR may bring control back to a local return point
        (R4.6.3)."""
        if self.unit.is_func(target):
            lines = [f'{self.unit.fname(target)}(ctx, base);']
        else:
            lines = [f'PPC_CALL_INDIRECT({self._game_address(target)});']
        return lines + self._return_point_lines(self._local_return_points(), self._label) + ['return;']

    def _return_point_lines(self, points, label_of):
        """Goes back to the return point LR names, when it names one (R4.8.3, R4.12.4)."""
        if not points:
            return []
        # Where control went back to is the LR its blr used, which is still in ctx.lr after the
        # call (blr leaves LR as it is), not the LR before the call: a routine that sets its own
        # return (it saved the caller's LR and restores it) goes back to the caller. Shaun
        # White's protection (fn_80022CE0) branched to its "checksum good" routine with LR still
        # at a get-PC bl's return point (80022D44); the routine returned to the real caller, but
        # the LR from before the call sent the code on at 80022D44, into the data after that bl,
        # and a checksum loop with the caller's r31 as its length read past the end of RAM
        # (fault at 0x88000000).
        lines = ['{', '\tconst uint32_t back = ctx.lr & ~3u;']
        lines += [f'\tif (back == {self._game_address(point)}) goto {label_of(point)};' for point in sorted(points)]
        return lines + ['}']

    def _code_return_points(self, code):
        """The return points of one inserted code's routine calls (R4.12.4)."""
        points = set()
        for position, word in enumerate(code.words[:-1]):
            decoded = decode(word)
            if decoded.op == 'b' and decoded.lk:
                target = self._branch_target(code.cave + 4 * position, decoded)
                holder = self._inserted_code_at(target)
                if holder is code and holder.words[(target - code.cave) // 4] != BLRL_WORD:
                    points.add(code.cave + 4 * position + 4)
        return points

    def _branch_condition(self, decoded, counts_ctr):
        """(lines run first, condition or None) of a conditional branch (R4.5.1)."""
        lines, tests = [], []
        if counts_ctr and not decoded.bo & 4:
            lines.append('ctx.ctr -= 1u;')
            tests.append('ctx.ctr == 0u' if decoded.bo & 2 else 'ctx.ctr != 0u')
        if not decoded.bo & 16:
            tests.append(f'ctx.cr[{decoded.bi}]' if decoded.bo & 8 else f'!ctx.cr[{decoded.bi}]')
        return lines, (' && '.join(tests) if tests else None)

    @staticmethod
    def _when(condition, lines, falls_when_taken):
        """lines run only when condition holds (always when it is None)."""
        if condition is None:
            return lines, falls_when_taken
        return [f'if ({condition}) {{'] + _indented(lines) + ['}'], True

    def _call_lines(self, site, target, call_rules):
        """A call to target with LR = the next word (R4.6.2 rules 2-4, R4.12.3)."""
        next_address = self._game_address(site.address + 4)
        if site.inserted_code is not None:
            holder, target = self._call_target_code(target)
            # A bcl into its own code is no routine call (Addendum 5 F1): LR gets the next
            # address and the target is reached through the indirect call, so its blr never
            # needs to find this site again.
            conditional_call_within_own_code = holder is site.inserted_code and site.decoded.op == 'bc'
            if conditional_call_within_own_code:
                return [f'ctx.lr = {next_address};', f'PPC_CALL_INDIRECT({self._game_address(target)});']
            if holder is not None:
                # a Gecko code finding its own data: "bl X" to a "blrl" at X comes straight
                # back with lr = X + 4, the data after it (the program puts the codes' words
                # at their cave addresses: PPCRegionCode caves)
                if holder is site.inserted_code and holder.words[(target - holder.cave) // 4] == BLRL_WORD:
                    return [f'ctx.lr = {self._hex(target + 4)};']
                return [f'ctx.lr = {next_address};', f'goto {self._gecko_label(target)};']
        elif (site.address, target) in self._local_calls():
            return [f'ctx.lr = {next_address};', f'goto {self._label(target)};']
        if self.unit.is_func(target):
            return self._call_by_name_lines(site, target, call_rules)
        return [f'ctx.lr = {next_address};', f'PPC_CALL_INDIRECT({self._game_address(target)});']

    def _call_by_name_lines(self, site, target, call_rules):
        """A call by name; a bl gets the call rules of R4.7."""
        next_address = self._game_address(site.address + 4)
        override = self.overrides.get(target) if call_rules else None
        if override in ('GameSetjmp', 'GameSetjmp2'):
            lines = self._host_setjmp_lines(site.address + 4, next_address, override)
        else:
            lines = [f'ctx.lr = {next_address};', f'{self.unit.fname(target)}(ctx, base);']
        if not call_rules:
            return lines
        if target in (self._setting('unwinders', None) or ()):
            lines.append(f'if (ctx.lr != {next_address}) return;')
        points = sorted(self._save_context_return_points())
        # On the hardware OSLoadContext never returns: the thread whose context it loads goes
        # on where its OSSaveContext returned, now with 1. The runtime's returns when this
        # thread is resumed and says so (ctx.resumed): go to that OSSaveContext's return point
        # (the nearest one before here) with r3 = 1.
        if override == 'OSLoadContext' and points:
            earlier = [point for point in points if point <= site.address + 4]
            resume = earlier[-1] if earlier else points[0]
            lines.append(f'if (ctx.resumed) {{ ctx.resumed = 0; ctx.r[3] = 1; goto {self._label(resume)}; }}')
        return lines

    def _host_setjmp_lines(self, return_address, next_address, override):
        """A call of the game's own setjmp through a host setjmp in this frame (R4.7.3)."""
        # A game's own setjmp, which its task switch uses (runtime/kernel/threads.cpp): it
        # returns again, with longjmp's value, when a longjmp names its buffer. Natively that
        # takes a host setjmp here, in this function's frame (alive until it returns):
        # ppc_host_setjmp (runtime/cpu/ppc_context.h; the runtime jumps back with
        # ppc_host_longjmp). The runtime's override gets its buffer through f0 (r0 = "SJMP"
        # says it is one); both are volatile across a call, and put back after it.
        buffer = f'host_jump_buffer_{return_address:X}'
        return [f'PPCHostJmpBuf {buffer};', f'ctx.lr = {next_address};',
                f'if (ppc_host_setjmp(&{buffer}) == 0) {{',
                '\tconst uint32_t saved_r0 = ctx.r[0];', '\tconst uint64_t saved_f0 = ctx.f[0].u64;',
                '\tctx.r[0] = 0x534A4D50u;', f'\tctx.f[0].u64 = (uint64_t)(uintptr_t)&{buffer};',
                f'\tovr_{override}(ctx, base);', '\tctx.r[0] = saved_r0;', '\tctx.f[0].u64 = saved_f0;', '}']

    def _translate_branch(self, site):
        """b, ba, bl, bla (R4.6.1-2)."""
        decoded = site.decoded
        target = self._branch_target(site.address, decoded)
        if not decoded.lk:
            return self._jump_lines(site, target), False
        if target == site.address + 4:
            return [f'ctx.lr = {self._game_address(target)};'], True
        return self._call_lines(site, target, call_rules=True), True

    def _translate_branch_conditional(self, site):
        """bc and bcl (R4.5, R4.6)."""
        decoded = site.decoded
        target = self._branch_target(site.address, decoded)
        first, condition = self._branch_condition(decoded, counts_ctr=True)
        if decoded.lk:
            if target == site.address + 4:
                taken = [f'ctx.lr = {self._game_address(target)};']
            else:
                taken = self._call_lines(site, target, call_rules=False)
            lines, _ = self._when(condition, taken, True)
            return first + lines, True
        lines, falls_through = self._when(condition, self._jump_lines(site, target), False)
        return first + lines, falls_through

    def _return_lines(self, site):
        """What a blr without link does once taken (R4.9.1)."""
        address = site.address
        if site.inserted_code is not None:
            return self._return_point_lines(self._code_return_points(site.inserted_code),
                                            self._gecko_label) + ['return;']
        # a game's own task switch (hooks.json "stack_jumps"): r1 and LR were just loaded with a
        # new task's stack and entry; or a jump to code just loaded (_code_jump). A native
        # return can't get there: the runtime runs it on a host fiber of its own
        # (runtime/kernel/threads.cpp)
        if address in self._stack_jumps() or self._code_jump(address):
            return ['ovr_GameStackJump(ctx, base);', 'return;']
        if self.find_switches().get(address) == 'blr':
            return self._task_switch_lines(site, 'blr')[0]
        # LR isn't this function's return address here (find_lr_jumps): the code goes on
        # there, as the CPU would, until it comes back to the address this function returns to
        # (runtime/cpu/cpu.cpp ppc_lr_jump); then this returns too
        if address in self.find_lr_jumps():
            return ['ppc_lr_jump(ctx, base, incoming_lr);', 'return;']
        return self._return_point_lines(self._local_return_points(), self._label) + ['return;']

    def _translate_branch_to_link_register(self, site):
        """bclr and bclrl (R4.9.1, R4.9.4)."""
        decoded = site.decoded
        first, condition = self._branch_condition(decoded, counts_ctr=True)
        if not decoded.lk:
            lines, falls_through = self._when(condition, self._return_lines(site), False)
            return first + lines, falls_through
        next_address = self._game_address(site.address + 4)
        call = ['{', '\tconst uint32_t target = ctx.lr & ~3u;', f'\tctx.lr = {next_address};',
                '\tPPC_CALL_INDIRECT(target);']
        # a call to a handler from a table in a function that can itself return past its
        # caller (find_table_calls: Animal Crossing's NES main loop, whose 6502 instruction
        # handlers never come back; they go on to the next instruction and, at the end of the
        # frame, to the epilogue). A callee that comes back with another LR finished that way:
        # return too, as after a bctrl and a call to an unwinder
        if site.inserted_code is None and site.address in self.find_table_calls():
            call.append(f'\tif (ctx.lr != {next_address}) return;')
        lines, _ = self._when(condition, call + ['}'], True)
        return first + lines, True

    def _code_constant_count_target(self, code, position):
        """The constant an inserted code puts in CTR right before an unconditional bctr at
        position (lis, ori, mtctr of one register), after translate; else None (R4.9.2)."""
        if position < 3 or code.words[position] != PLAIN_BCTR_WORD:
            return None
        high, low, move = (decode(word) for word in code.words[position - 3:position])
        if not (high.op == 'addis' and high.ra == 0 and low.op == 'ori' and low.ra == low.rs == high.rd
                and move.op == 'mtspr' and move.spr == COUNT_REGISTER_SPR and move.rs == high.rd):
            return None
        return self._translate(((high.uimm << 16) | low.uimm) & WORD_MASK)

    def _translate_branch_to_count_register(self, site):
        """bcctr and bcctrl (R4.9.2, R4.9.5, R4.10.4)."""
        decoded = site.decoded
        first, condition = self._branch_condition(decoded, counts_ctr=False)
        next_address = self._game_address(site.address + 4)
        # bctrl used as a jump: a plugin "calls" the rest of a function it hooked, whose
        # epilogue returns to that function's caller, not here. The lr it leaves says so:
        # return too (runtime/cpu/cpu.cpp ppc_patch_site)
        if decoded.lk:
            call = ['{', '\tconst uint32_t target = ctx.ctr & ~3u;', f'\tctx.lr = {next_address};',
                    '\tPPC_CALL_INDIRECT(target);', f'\tif (ctx.lr != {next_address}) return;', '}']
            lines, _ = self._when(condition, call, True)
            return first + lines, True
        code = site.inserted_code
        if code is not None and condition is None:
            constant = self._code_constant_count_target(code, (site.address - code.cave) // 4)
            if constant is not None and (self._inside_function(constant) or self.unit.is_func(constant)):
                return ([f'ctx.ctr = {self._game_address(constant)};']
                        + self._jump_to_function_address(site.address, constant)), False
        if code is None and self.find_switches().get(site.address) == 'bctr':
            return self._task_switch_lines(site, 'bctr')
        if code is None and site.address in self.jump_tables:
            taken = self._jump_table_lines(site)
        else:
            taken = ['PPC_CALL_INDIRECT(ctx.ctr & ~3u);', 'return;']
        lines, falls_through = self._when(condition, taken, False)
        return first + lines, falls_through

    def _jump_table_lines(self, site):
        """A switch over CTR's offset from the function start (R4.9.2 item 2)."""
        lines = [f'switch ((ctx.ctr & ~3u) - {self._game_address(self.start)}) {{']
        seen = set()
        for target in self.jump_tables[site.address]:
            offset = (target - self.start) & WORD_MASK
            if offset in seen:
                continue
            seen.add(offset)
            reached = self._jump_to_function_address(site.address, target)
            lines.append(f'case {self._hex(offset)}: ' + ' '.join(reached))
        return lines + ['default: PPC_CALL_INDIRECT(ctx.ctr & ~3u); return;', '}']

    def _task_switch_lines(self, site, kind):
        """A switch to another task's stack through the runtime (R4.10.4)."""
        # the runtime parks this host fiber and goes on on the one of the stack r1 now holds
        # (runtime/kernel/threads.cpp GameStackSwitch); when one comes back here, this returns
        # (how 1) or goes on after the bctr (how 0)
        record = f'task_switch_{site.address:X}'
        if kind == 'blr':
            target, resume = 'ctx.lr & ~3u', '0u'
        else:
            target, resume = 'ctx.ctr & ~3u', self._game_address(site.address + 4)
        lines = [f'PPCStackSwitch {record} = {{ {target}, r1_before_switch, {resume}, incoming_r1, incoming_lr, '
                 '1u, 0u, 0u };', f'PPC_STACK_SWITCH({record});']
        if kind == 'blr':
            return ['{'] + _indented(lines + ['return;']) + ['}'], False
        lines.append(f'if ({record}.how != 0u) return;')
        lines = ['{'] + _indented(lines) + ['}']
        if self._inside_function(site.address + 4):
            return lines, True
        return lines + self._tail_call_lines(site.address + 4), False

    def _translate_system_call(self, site):
        return [f'ppc_sc(ctx, base, {self._game_address(site.address)});'], True

    def _translate_return_from_interrupt(self, site):
        return ['ppc_rfi(ctx, base);', 'return;'], False

    def _translate_trap(self, site):
        decoded = site.decoded
        second = (f'ctx.r[{decoded.rb}]' if decoded.op == 'tw' else self._immediate_texts(site)['signed'])
        return [f'ppc_trap(ctx, base, {self._game_address(site.address)}, {decoded.to}, ctx.r[{decoded.ra}], '
                f'{second});'], True

    # ---------------------------------------------------------------- integer instructions (6.1-6.5)

    @staticmethod
    def _record(decoded, register_text):
        """The CR0 update of an Rc = 1 integer form."""
        return [f'PPC_CR0({register_text});'] if decoded.rc else []

    def _translate_immediate_arithmetic(self, site):
        """addi, addis, addic, addic., subfic, mulli (R6.1.1)."""
        decoded, immediate = site.decoded, self._immediate_texts(site)
        op, destination, source = decoded.op, f'ctx.r[{decoded.rd}]', f'ctx.r[{decoded.ra}]'
        if op in ('addi', 'addis'):
            value = immediate['signed'] if op == 'addi' else immediate['shifted']
            return [f'{destination} = {source} + {value};' if decoded.ra else f'{destination} = {value};'], True
        if op == 'mulli':
            return [f'{destination} = (uint32_t)((int64_t)(int32_t){source} * {immediate["signed_number"]});'], True
        left = f'(uint64_t)(uint32_t)~{source} + 1u' if op == 'subfic' else f'(uint64_t){source}'
        lines = ['{', f'\tconst uint64_t total = {left} + {immediate["signed"]};',
                 '\tctx.xer_ca = (uint8_t)(total >> 32);', f'\t{destination} = (uint32_t)total;']
        if op == 'addic.':
            lines.append(f'\tPPC_CR0({destination});')
        return lines + ['}'], True

    def _overflow_lines(self, exact_text, result_text):
        """OE = 1: OV from whether the exact result fits, SO kept set (R6.1.3)."""
        return [f'\tctx.xer_ov = (uint8_t)({exact_text} != {result_text});', '\tctx.xer_so |= ctx.xer_ov;']

    def _translate_carrying_arithmetic(self, site):
        """add, subf, neg and their carrying and extended forms (R6.1.2, R6.1.3)."""
        decoded = site.decoded
        left_kind, right_kind, carry_kind, sets_carry = CARRYING_ARITHMETIC_FORMS[decoded.op]
        left = {'rA': f'ctx.r[{decoded.ra}]', 'not rA': f'~ctx.r[{decoded.ra}]'}[left_kind]
        right = {'rB': f'ctx.r[{decoded.rb}]', 'all ones': '0xFFFFFFFFu', 'zero': '0u'}[right_kind]
        carry = {'none': '0u', 'one': '1u', 'carry': '(uint32_t)ctx.xer_ca'}[carry_kind]
        destination = f'ctx.r[{decoded.rd}]'
        if not sets_carry and not decoded.oe:
            simple = {'add': f'{left} + {right}', 'subf': f'{right} - ctx.r[{decoded.ra}]',
                      'neg': f'0u - ctx.r[{decoded.ra}]'}[decoded.op]
            return [f'{destination} = {simple};'] + self._record(decoded, destination), True
        lines = ['{', f'\tconst uint32_t left = {left}, right = {right}, carry_in = {carry};',
                 '\tconst uint64_t total = (uint64_t)left + right + carry_in;']
        if sets_carry:
            lines.append('\tctx.xer_ca = (uint8_t)(total >> 32);')
        if decoded.oe:
            lines.append('\tconst int64_t exact = (int64_t)(int32_t)left + (int32_t)right + (int64_t)carry_in;')
            lines += self._overflow_lines('exact', '(int64_t)(int32_t)(uint32_t)total')
        lines += [f'\t{destination} = (uint32_t)total;'] + _indented(self._record(decoded, destination))
        return lines + ['}'], True

    def _translate_multiply_divide(self, site):
        """mullw, mulhw, mulhwu, divw, divwu (R6.1.2, R6.1.3)."""
        decoded = site.decoded
        op, destination = decoded.op, f'ctx.r[{decoded.rd}]'
        first, second = f'ctx.r[{decoded.ra}]', f'ctx.r[{decoded.rb}]'
        if op == 'mulhw':
            lines = [f'{destination} = (uint32_t)((uint64_t)((int64_t)(int32_t){first} * (int32_t){second}) >> 32);']
            return lines + self._record(decoded, destination), True
        if op == 'mulhwu':
            lines = [f'{destination} = (uint32_t)(((uint64_t){first} * {second}) >> 32);']
            return lines + self._record(decoded, destination), True
        if op == 'mullw':
            lines = ['{', f'\tconst int64_t product = (int64_t)(int32_t){first} * (int32_t){second};']
            if decoded.oe:
                lines += self._overflow_lines('product', '(int64_t)(int32_t)product')
            lines.append(f'\t{destination} = (uint32_t)product;')
        else:
            lines = ['{', f'\tconst uint32_t dividend = {first}, divisor = {second};']
            if decoded.oe:
                failing = ('divisor == 0u || (dividend == 0x80000000u && divisor == 0xFFFFFFFFu)'
                           if op == 'divw' else 'divisor == 0u')
                lines += [f'\tctx.xer_ov = (uint8_t)({failing});', '\tctx.xer_so |= ctx.xer_ov;']
            lines.append(f'\t{destination} = ppc_{op}(dividend, divisor);')
        return lines + _indented(self._record(decoded, destination)) + ['}'], True

    def _translate_logical_immediate(self, site):
        """ori, oris, xori, xoris, andi., andis. (R6.2.1)."""
        decoded, immediate = site.decoded, self._immediate_texts(site)
        op = decoded.op
        if (op == 'ori' and decoded.ra == decoded.rs == 0 and decoded.uimm == 0
                and site.linker_filled_kind is None):
            return [], True
        value = immediate['shifted'] if op.rstrip('.').endswith('is') else immediate['unsigned']
        operator = {'o': '|', 'x': '^', 'a': '&'}[op[0]]
        destination = f'ctx.r[{decoded.ra}]'
        lines = [f'{destination} = ctx.r[{decoded.rs}] {operator} {value};']
        return lines + (self._record(decoded, destination) if op.endswith('.') else []), True

    def _translate_logical_register(self, site):
        """and ... eqv, extsb, extsh, cntlzw; mr (R6.2.1)."""
        decoded = site.decoded
        destination = f'ctx.r[{decoded.ra}]'
        if decoded.op == 'or' and decoded.rs == decoded.rb:
            value = f'ctx.r[{decoded.rs}]'
        else:
            value = LOGICAL_REGISTER_FORMS[decoded.op].format(source=f'ctx.r[{decoded.rs}]',
                                                              other=f'ctx.r[{decoded.rb}]')
        return [f'{destination} = {value};'] + self._record(decoded, destination), True

    def _translate_shift(self, site):
        """slw, srw, sraw, srawi (R6.2.1)."""
        decoded = site.decoded
        op, destination, source = decoded.op, f'ctx.r[{decoded.ra}]', f'ctx.r[{decoded.rs}]'
        if op == 'sraw':
            lines = [f'{destination} = ppc_sraw(ctx, {source}, ctx.r[{decoded.rb}]);']
        elif op == 'srawi':
            if decoded.sh == 0:
                lines = ['ctx.xer_ca = 0;', f'{destination} = {source};']
            else:
                lines = ['{', f'\tconst uint32_t value = {source};',
                         f'\tctx.xer_ca = (uint8_t)((value >> 31) & (uint32_t)((value & '
                         f'{self._hex((1 << decoded.sh) - 1)}) != 0u));',
                         f'\t{destination} = (uint32_t)((int32_t)value >> {decoded.sh});', '}']
        else:
            direction = '<<' if op == 'slw' else '>>'
            lines = ['{', f'\tconst uint32_t amount = ctx.r[{decoded.rb}] & 63u;',
                     f'\t{destination} = amount < 32u ? {source} {direction} amount : 0u;', '}']
        return lines + self._record(decoded, destination), True

    def _translate_rotate(self, site):
        """rlwinm, rlwnm, rlwimi (R6.2.2)."""
        decoded = site.decoded
        mask = rotate_mask(decoded.mb, decoded.me)
        destination, source = f'ctx.r[{decoded.ra}]', f'ctx.r[{decoded.rs}]'
        if decoded.op == 'rlwnm':
            rotated = f'ppc_rotl32({source}, ctx.r[{decoded.rb}] & 31u)'
        else:
            rotated = f'ppc_rotl32({source}, {decoded.sh})' if decoded.sh else source
        if decoded.op == 'rlwimi':
            value = f'({rotated} & {self._hex(mask)}) | ({destination} & {self._hex(~mask & WORD_MASK)})'
        elif mask == WORD_MASK:
            value = rotated
        else:
            value = f'{rotated} & {self._hex(mask)}'
        return [f'{destination} = {value};'] + self._record(decoded, destination), True

    def _translate_compare(self, site):
        """cmp, cmpi, cmpl, cmpli (R6.3.1)."""
        decoded = site.decoded
        signed = decoded.op in ('cmp', 'cmpi')
        if decoded.op in ('cmp', 'cmpl'):
            other = f'ctx.r[{decoded.rb}]'
        else:
            immediate = self._immediate_texts(site)
            other = immediate['signed_number'] if signed else immediate['unsigned']
        macro = 'PPC_CMPS' if signed else 'PPC_CMPU'
        return [f'{macro}({decoded.crfd}, ctx.r[{decoded.ra}], {other});'], True

    def _translate_condition_register(self, site):
        """cr* logical, mcrf, mcrxr, mfcr, mtcrf (R6.4.1)."""
        decoded = site.decoded
        op = decoded.op
        if op in CONDITION_REGISTER_LOGICAL_FORMS:
            value = CONDITION_REGISTER_LOGICAL_FORMS[op].format(first=f'ctx.cr[{decoded.crba}]',
                                                                second=f'ctx.cr[{decoded.crbb}]')
            return [f'ctx.cr[{decoded.crbd}] = (uint8_t)({value});'], True
        if op == 'mcrf':
            if decoded.crfd == decoded.crfs:
                return [], True
            return [f'memcpy(&ctx.cr[{4 * decoded.crfd}], &ctx.cr[{4 * decoded.crfs}], 4);'], True
        if op == 'mcrxr':
            field = 4 * decoded.crfd
            return [f'ctx.cr[{field}] = ctx.xer_so; ctx.cr[{field + 1}] = ctx.xer_ov; '
                    f'ctx.cr[{field + 2}] = ctx.xer_ca; ctx.cr[{field + 3}] = 0;',
                    'ctx.xer_so = 0; ctx.xer_ov = 0; ctx.xer_ca = 0;'], True
        if op == 'mfcr':
            return [f'ctx.r[{decoded.rd}] = ppc_get_cr(ctx);'], True
        if decoded.crm == 0xFF:
            return [f'ppc_set_cr(ctx, ctx.r[{decoded.rs}]);'], True
        return [f'ppc_mtcrf(ctx, ctx.r[{decoded.rs}], {self._hex(decoded.crm)});'], True

    def _translate_special_register(self, site):
        """mfspr, mtspr, mftb, mfmsr, mtmsr (R6.5.1)."""
        decoded = site.decoded
        op = decoded.op
        if op == 'mfmsr':
            return [f'ctx.r[{decoded.rd}] = ctx.msr;'], True
        if op == 'mtmsr':
            return [f'ppc_mtmsr(ctx, base, ctx.r[{decoded.rs}]);'], True
        if op == 'mftb':
            return [f'ctx.r[{decoded.rd}] = ppc_mftb(ctx, {decoded.tbr});'], True
        number = decoded.spr
        quantization = number - FIRST_QUANTIZATION_REGISTER_SPR
        held = {LINK_REGISTER_SPR: 'ctx.lr', COUNT_REGISTER_SPR: 'ctx.ctr'}.get(number)
        if held is None and 0 <= quantization < 8:
            held = f'ctx.gqr[{quantization}]'
        if op == 'mfspr':
            if held is None:
                held = ('ppc_get_xer(ctx)' if number == FIXED_POINT_EXCEPTION_REGISTER_SPR
                        else f'ppc_mfspr(ctx, {number})')
            return [f'ctx.r[{decoded.rd}] = {held};'], True
        value = f'ctx.r[{decoded.rs}]'
        if held is not None:
            return [f'{held} = {value};'], True
        if number == FIXED_POINT_EXCEPTION_REGISTER_SPR:
            return [f'ppc_set_xer(ctx, {value});'], True
        return [f'ppc_mtspr(ctx, base, {number}, {value});'], True

    def _translate_segment_register(self, site):
        """mfsr, mtsr, mfsrin, mtsrin: per thread, or shared pseudo SPRs when paging (R6.5.2)."""
        # The paging games (needs_mmu) use the CPU's segment registers, shared by every thread
        # (runtime/cpu/cpu.cpp g_cpuSr), as pseudo SPRs 0x10000 + n: a thread started after the
        # game set them must translate with them too (TimeSplitters: Future Perfect).
        # ppc_mtspr also empties the translation cache. Other games keep ctx.sr as before.
        decoded = site.decoded
        op = decoded.op
        number = str(decoded.sr) if op in ('mfsr', 'mtsr') else f'(ctx.r[{decoded.rb}] >> 28)'
        if op.startswith('mf'):
            value = f'ppc_mfspr(ctx, 0x10000u + {number})' if self.mmu else f'ctx.sr[{number}]'
            return [f'ctx.r[{decoded.rd}] = {value};'], True
        if self.mmu:
            return [f'ppc_mtspr(ctx, base, 0x10000u + {number}, ctx.r[{decoded.rs}]);'], True
        return [f'ctx.sr[{number}] = ctx.r[{decoded.rs}];'], True

    # ---------------------------------------------------------------- memory (5, 6.6, 6.7)

    def _effective_address_line(self, site, indexed, updates):
        """ea = (rA|0) + d or (rA|0) + rB; update forms always use rA (R5.1.1)."""
        decoded = site.decoded
        base_text = f'ctx.r[{decoded.ra}] + ' if decoded.ra or updates else ''
        if indexed:
            return f'ea = {base_text}ctx.r[{decoded.rb}];'
        return f'ea = {base_text}{self._immediate_texts(site)["signed"]};'

    def _access_path(self, kind, base_register, updates, generic_only=False):
        """'fast' (r1/r2/r13 integer access), 'paged' (translated) or 'generic' (R5.2, R5.3)."""
        if (not generic_only and kind in INTEGER_VALUE_KINDS and base_register in FAST_PATH_BASE_REGISTERS
                and not (updates and base_register == 0)):
            return 'fast'
        return 'paged' if self.mmu else 'generic'

    @staticmethod
    def _value_bits(kind):
        return {'u8': 8, 'u16': 16, 's16': 16, 'u16r': 16, 'u32': 32, 'u32r': 32, 'fint': 32}.get(kind)

    def _load_text(self, kind, path, address='ea'):
        bits = self._value_bits(kind)
        if path == 'fast':
            return f'ld{bits}n(base, {address})'
        if kind in ('f32', 'f64'):
            name = {'f32': 'f32', 'f64': '64'}[kind]
            return (f'ppc_mmu_ld{name}(ctx, base, {address})' if path == 'paged'
                    else f'ld{name}(base, {address})')
        if path == 'paged':
            if bits == 8:
                return f'ld8(base, ppc_mmu_ea(ctx, base, {address}, 0))'
            # a paging game's: one over a page end in translated memory is split
            # (runtime/cpu/ppc_context.h ppc_mmu_split)
            return f'ppc_mmu_ld{bits}(ctx, base, {address})'
        return f'ld{bits}(base, {address})'

    def _store_line(self, kind, path, value, address='ea'):
        bits = self._value_bits(kind)
        if path == 'fast':
            return f'st{bits}n(base, {address}, {value});'
        if kind in ('f32', 'f64'):
            name = {'f32': 'f32', 'f64': '64'}[kind]
            return (f'ppc_mmu_st{name}(ctx, base, {address}, {value});' if path == 'paged'
                    else f'st{name}(base, {address}, {value});')
        if path == 'paged':
            if bits == 8:
                return f'st8(base, ppc_mmu_ea(ctx, base, {address}, 1), {value});'
            return f'ppc_mmu_st{bits}(ctx, base, {address}, {value});'
        return f'st{bits}(base, {address}, {value});'

    @staticmethod
    def _load_destination_line(kind, register, value):
        if kind == 's16':
            return f'ctx.r[{register}] = (uint32_t)(int32_t)(int16_t){value};'
        if kind == 'u16r':
            return f'ctx.r[{register}] = ppc_bswap16((uint16_t){value});'
        if kind == 'u32r':
            return f'ctx.r[{register}] = ppc_bswap32({value});'
        if kind == 'f32':
            return (f'{{ const double single_value = (double){value}; ctx.f[{register}].f64 = single_value; '
                    f'ctx.f[{register}].ps1 = single_value; }}')
        if kind == 'f64':
            return f'ctx.f[{register}].u64 = {value};'
        return f'ctx.r[{register}] = {value};'

    @staticmethod
    def _store_source_text(kind, register):
        return {'u16r': f'ppc_bswap16((uint16_t)ctx.r[{register}])', 'u32r': f'ppc_bswap32(ctx.r[{register}])',
                'f32': f'(float)ctx.f[{register}].f64', 'f64': f'ctx.f[{register}].u64',
                'fint': f'(uint32_t)ctx.f[{register}].u64'}.get(kind, f'ctx.r[{register}]')

    def _translate_memory_access(self, site):
        """Integer and floating-point loads and stores of every form (R6.6.1-2, R6.6.5)."""
        decoded = site.decoded
        op = decoded.op
        indexed = op in INDEXED_ACCESS_FORMS or op in INDEXED_ONLY_ACCESS_KINDS
        if op in INDEXED_ONLY_ACCESS_KINDS:
            plain, updates = op, False
            kind, direction = INDEXED_ONLY_ACCESS_KINDS[op]
        else:
            plain, updates = INDEXED_ACCESS_FORMS.get(op) or (D_FORM_UPDATE_FORMS.get(op, op), op in D_FORM_UPDATE_FORMS)
            kind, direction = D_FORM_ACCESS_KINDS[plain]
        register = decoded.rd
        if updates or not indexed:
            base_register = decoded.ra if decoded.ra or updates else None
        else:
            base_register = decoded.ra or decoded.rb
        path = self._access_path(kind, base_register, updates, generic_only=op in ('eciwx', 'ecowx'))
        lines = [self._effective_address_line(site, indexed, updates)]
        lowered = None
        if not indexed and site.own_instruction and plain in LOWERED_ACCESS_FORMS:
            lowered = self.hw_target(site.address, plain, decoded.ra, decoded.simm)
        role = self.find_forwards().get(site.address) if site.own_instruction else None
        if direction == 'load':
            generic = self._load_destination_line(kind, register, self._load_text(kind, path))
            if lowered is not None:
                block, expected = lowered
                hardware = f'PPC_HW->read{self._value_bits(kind)}[PPC_HW_{block}](ea)'
                lines += [f'if (ea == {self._hex(expected)}) {self._load_destination_line(kind, register, hardware)}',
                          f'else {generic}']
            elif role is not None and role[0] == 'ld':
                lines += self._forwarded_load_lines(role, kind, register, generic)
            else:
                lines.append(generic)
        else:
            value = self._store_source_text(kind, register)
            generic = self._store_line(kind, path, value)
            if lowered is not None:
                block, expected = lowered
                bits = self._value_bits(kind)
                passed = f'{value} & 0xFFFFu' if bits == 16 else value
                lines += [f'if (ea == {self._hex(expected)}) PPC_HW->write{bits}[PPC_HW_{block}](ea, {passed});',
                          f'else {generic}']
            else:
                lines.append(generic)
                if role is not None and role[0] == 'st':
                    lines.append(f'slot_value_{role[1]} = {value}; slot_ready_{role[1]} = true;')
        if updates:
            lines.append(f'ctx.r[{decoded.ra}] = ea;')
        return lines, True

    def _forwarded_load_lines(self, role, kind, register, generic):
        """A load that takes the values its stores kept, when they all ran (R5.5.4)."""
        _, shape, parts = role
        ready = ' && '.join(f'slot_ready_{slot}' for slot, _ in parts)
        # a paging game: the stack stores and loads that don't go through the page table
        # (st32n/ld32n) see the same bytes as those that do only where its translation is the
        # address itself (ppc_mmu_ea: MEM1/MEM2's cached 0x8/0x9)
        if self.mmu:
            ready += ' && (ea >> 28 == 8u || ea >> 28 == 9u)'
        if shape == 'pair':
            (high, _), (low, _) = parts
            value = f'(slot_value_{high} << 32) | (uint32_t)slot_value_{low}'
        else:
            slot, part = parts[0]
            value = f'(uint32_t)(slot_value_{slot} >> 32)' if part == 'high' else f'(uint32_t)slot_value_{slot}'
        return [f'if ({ready}) {self._load_destination_line(kind, register, value)}', f'else {generic}']

    def _translate_multiple_word(self, site):
        """lmw, stmw: one word per register from rD/rS to r31 (R5.1.2, R6.6.3)."""
        decoded = site.decoded
        path = self._access_path('u32', decoded.ra if decoded.ra else None, False)
        lines = [self._effective_address_line(site, False, False)]
        for step, register in enumerate(range(decoded.rd, 32)):
            address = 'ea' if step == 0 else f'ea + {4 * step}u'
            if decoded.op == 'lmw':
                lines.append(f'ctx.r[{register}] = {self._load_text("u32", path, address)};')
            else:
                lines.append(self._store_line('u32', path, f'ctx.r[{register}]', address))
        return lines, True

    def _translate_string(self, site):
        """lswi, lswx, stswi, stswx through the runtime (R6.6.3)."""
        decoded = site.decoded
        op = decoded.op
        base_text = f'ctx.r[{decoded.ra}]' if decoded.ra else '0u'
        lines = [f'ea = {base_text} + ctx.r[{decoded.rb}];' if op.endswith('x') else f'ea = {base_text};']
        if self.mmu:
            lines.append(f'ea = ppc_mmu_ea(ctx, base, ea, {1 if op.startswith("st") else 0});')
        count = f', {decoded.nb}' if op.endswith('i') else ''
        lines.append(f'ppc_{op}(ctx, base, ea, {decoded.rd}{count});')
        return lines, True

    def _translate_reservation(self, site):
        """lwarx, stwcx. (R6.6.4)."""
        decoded = site.decoded
        path = 'paged' if self.mmu else 'generic'
        lines = [self._effective_address_line(site, True, False)]
        if decoded.op == 'lwarx':
            return lines + ['ctx.reserve = 1; ctx.reserve_addr = ea;',
                            f'ctx.r[{decoded.rd}] = {self._load_text("u32", path)};'], True
        store = self._store_line('u32', path, f'ctx.r[{decoded.rs}]')
        return lines + [f'if (ctx.reserve && ctx.reserve_addr == ea) {{ {store} ctx.reserve = 0; ctx.cr[2] = 1; }}',
                        'else ctx.cr[2] = 0;', 'ctx.cr[0] = 0; ctx.cr[1] = 0; ctx.cr[3] = ctx.xer_so;'], True

    def _translate_paired_access(self, site):
        """psq_l, psq_st and their update and indexed forms (R6.6.6)."""
        decoded = site.decoded
        op = decoded.op
        indexed, updates = op.endswith('x'), op in ('psq_lu', 'psq_stu', 'psq_lux', 'psq_stux')
        base_text = f'ctx.r[{decoded.ra}] + ' if decoded.ra or updates else ''
        if indexed:
            lines = [f'ea = {base_text}ctx.r[{decoded.rb}];']
            w_bit, quantization = decoded.indexed_pair_width_bit, decoded.indexed_quantizer_index
        else:
            lines = [f'ea = {base_text}{self._hex(decoded.pair_load_store_displacement)};']
            w_bit, quantization = decoded.pair_width_bit, decoded.quantizer_index
        # (ppc_mmu_psq_* translate the address themselves)
        helper = ('ppc_mmu_psq_' if self.mmu else 'ppc_psq_') + ('load' if op.startswith('psq_l') else 'store')
        lines.append(f'{helper}(ctx, base, ea, {w_bit}, {quantization}, {decoded.rd});')
        if updates:
            lines.append(f'ctx.r[{decoded.ra}] = ea;')
        return lines, True

    def _translate_cache(self, site):
        """icbi, dcbf, dcbi, dcbz, dcbz_l, tlbie, tlbia and the no-operations (R6.7)."""
        decoded = site.decoded
        op = decoded.op
        if op in NO_OPERATION_FORMS:
            return [], True
        if op in ('tlbie', 'tlbia'):
            return (['ppc_tlbie(ctx);'] if self.mmu else []), True
        # dcbf makes changed code live, as Dolphin's dcbf drops its JIT blocks there (runtime
        # ppc_context.h ppc_dcbf: Monster House / Scooby-Doo load code and only dcbf it). Not
        # for the paging games (needs_mmu): their virtual addresses would have to be
        # translated, which can page-fault; none of them is known to need it
        if op == 'dcbf' and self.mmu:
            return [], True
        lines = [self._effective_address_line(site, True, False)]
        if op in ('dcbz', 'dcbz_l'):
            target = 'ppc_mmu_ea(ctx, base, ea, 1)' if self.mmu else 'ea'
            clear = f'ppc_dcbz(base, {target});'
            # (low_dcbz_hack: not into 0x80000000-0x80007FFF, as Dolphin's interpreter)
            lines.append(f'if (ea - 0x80000000u >= 0x8000u) {clear}' if self.low_dcbz else clear)
        else:
            # (icbi: changed code made live, the runtime looks for a patch, cpu.cpp ppc_icbi)
            lines.append(f'ppc_{op}(base, ea);')
        return lines, True

    # ---------------------------------------------------------------- floating point (6.9)

    def _floating_result_lines(self, site, operands, expression, nan_operands, single, negate,
                               zero_divide_test, both_slots, classification):
        """One scalar floating result: NaN rule, negation, single rounding, the division by
        zero check, the write, FPRF and CR1 (R6.9.1-R6.9.6, R6.9.10)."""
        decoded = site.decoded
        destination = decoded.rd
        lines = ['{'] + [f'\tconst double {name} = ctx.f[{register}].f64;' for name, register in operands]
        result = [f'double value = {expression};']
        nan_rule_applies = bool(nan_operands) and (self.accurate_nans or decoded.op in EVERY_MODE_NAN_RULE_FORMS)
        if nan_rule_applies:
            padded = list(nan_operands) + [nan_operands[-1]] * (3 - len(nan_operands))
            result.append(f'if (value != value) value = ppc_nan_result(value, {", ".join(padded)});')
        elif decoded.op in PLAIN_VARIANT_NAN_FORMS:
            result.append(_plain_variant_nan_line('value', nan_operands))
        if negate:
            # only the fused forms negate; a NaN result keeps its sign in every mode (Addendum 4 D1)
            result.append('if (value == value) value = -value;')
        if single:
            result.append('value = (double)(float)value;')
        result.append(f'ctx.f[{destination}].f64 = value;')
        if both_slots:
            result.append(f'ctx.f[{destination}].ps1 = value;')
        # FPRF after the result, for games that read it (needs_fprf): single results are
        # classified as floats (a tiny single is subnormal), like Dolphin's UpdateFPRFSingle
        if self.fprf and classification:
            result.append(f'PPC_FPRF_{classification}(value);')
        # a division by zero (needs_div_by_zero): FPSCR ZX, and with ZE the result isn't
        # written, as Dolphin's fdivx / fresx / frsqrtex (b zero, a a number other than zero:
        # 0/0 and NaN/0 are invalid operations, not divisions by zero)
        if self.div_zero and zero_divide_test:
            result = ([f'if (!({zero_divide_test}) || ppc_zero_divide(ctx, base, '
                       f'{self._game_address(site.address)})) {{'] + _indented(result) + ['}'])
        lines += _indented(result)
        if decoded.rc:
            lines.append('\tPPC_CR1();')
        return lines + ['}'], True

    def _translate_scalar_floating(self, site):
        """The arithmetic of R6.9.2 and the fused forms of R6.9.3."""
        decoded = site.decoded
        expression, used, nan_order, single, negate = SCALAR_FLOATING_FORMS[decoded.op]
        registers = {'first': decoded.fra, 'second': decoded.frb, 'third': decoded.frc}
        operands = [(name, registers[name]) for name in ('first', 'second', 'third') if name in used]
        zero_divide_test = None
        if decoded.op in ('fdiv', 'fdivs'):
            zero_divide_test = 'second == 0.0 && first == first && first != 0.0'
        elif decoded.op in ('fres', 'frsqrte'):
            zero_divide_test = 'second == 0.0'
        classification = 'D' if decoded.op == 'frsqrte' or not single else 'S'
        both_slots = single and decoded.op != 'frsqrte'
        # ppc_fres already gives a single value; rounding it again would lose NaN payload bits (Addendum 4 D3)
        rounds_to_single = single and decoded.op != 'fres'
        return self._floating_result_lines(site, operands, expression, nan_order, rounds_to_single, negate,
                                           zero_divide_test, both_slots, classification)

    def _translate_floating_move(self, site):
        """fmr, fneg, fabs, fnabs on ps0's bits; fsel (R6.9.1)."""
        decoded = site.decoded
        destination = f'ctx.f[{decoded.rd}]'
        if decoded.op == 'fsel':
            line = (f'{destination}.f64 = ctx.f[{decoded.fra}].f64 >= 0.0 ? ctx.f[{decoded.frc}].f64 '
                    f': ctx.f[{decoded.frb}].f64;')
        else:
            change = {'fmr': '', 'fneg': ' ^ 0x8000000000000000ull', 'fabs': ' & 0x7FFFFFFFFFFFFFFFull',
                      'fnabs': ' | 0x8000000000000000ull'}[decoded.op]
            line = f'{destination}.u64 = ctx.f[{decoded.frb}].u64{change};'
        return [line] + (['PPC_CR1();'] if decoded.rc else []), True

    def _translate_floating_conversion(self, site):
        """fctiw, fctiwz (R6.9.7)."""
        decoded = site.decoded
        helper = 'ppc_fctiw(ctx, ' if decoded.op == 'fctiw' else 'ppc_fctiwz('
        lines = [f'ctx.f[{decoded.rd}].u64 = {helper}ctx.f[{decoded.frb}].f64);']
        return lines + (['PPC_CR1();'] if decoded.rc else []), True

    def _translate_floating_compare(self, site):
        """fcmpu, fcmpo and the paired-single compares (R6.9.8, R6.10.2)."""
        decoded = site.decoded
        slot = 'ps1' if decoded.op.endswith('1') else 'f64'
        return [f'PPC_FCMP({decoded.crfd}, ctx.f[{decoded.fra}].{slot}, ctx.f[{decoded.frb}].{slot});'], True

    def _translate_fpscr_move(self, site):
        """mffs, mtfsf, mtfsfi, mtfsb0, mtfsb1, mcrfs (R6.9.9)."""
        decoded = site.decoded
        op = decoded.op
        if op == 'mcrfs':
            shift = 28 - 4 * decoded.crfs
            field = 4 * decoded.crfd
            lines = ['{', f'\tconst uint32_t copied = (ctx.fpscr >> {shift}) & 15u;']
            lines += [f'\tctx.cr[{field + bit}] = (uint8_t)((copied >> {3 - bit}) & 1u);' for bit in range(4)]
            lines += [f'\tctx.fpscr = FloatRules::ExceptionSummary(ctx.fpscr & ~((15u << {shift}) & '
                      f'{self._hex(EXCEPTION_BITS_OF_FPSCR)}));', '}']
            return lines, True
        if op == 'mffs':
            lines = [f'ctx.f[{decoded.rd}].u64 = 0xFFF8000000000000ull | ctx.fpscr;']
        elif op == 'mtfsf':
            lines = [f'ppc_mtfsf(ctx, {self._hex(decoded.fm)}, (uint32_t)ctx.f[{decoded.frb}].u64);',
                     'ctx.fpscr = FloatRules::ExceptionSummary(ctx.fpscr & ~0x800u);']
        elif op == 'mtfsfi':
            shift = 28 - 4 * decoded.crfd
            value = (site.word >> 12) & 15
            lines = [f'ctx.fpscr = FloatRules::ExceptionSummary(((ctx.fpscr & ~(15u << {shift})) | '
                     f'({value}u << {shift})) & ~0x800u);']
        else:
            bit = f'(0x80000000u >> {decoded.crbd})'
            if op == 'mtfsb0':
                lines = [f'ctx.fpscr = FloatRules::ExceptionSummary(ctx.fpscr & ~({bit} | 0x800u));']
            elif (0x80000000 >> decoded.crbd) & EXCEPTION_BITS_OF_FPSCR:
                lines = [f'ctx.fpscr = FloatRules::SetException(ctx.fpscr, {bit}) & ~0x800u;']
            else:
                lines = [f'ctx.fpscr = FloatRules::ExceptionSummary((ctx.fpscr | {bit}) & ~0x800u);']
        return lines + (['PPC_CR1();'] if decoded.rc else []), True

    # ---------------------------------------------------------------- paired singles (6.10)

    def _translate_paired_single(self, site):
        """Paired-single arithmetic, selects, moves and merges, per slot (R6.10.1, R6.10.3)."""
        decoded = site.decoded
        slot0, slot1, nan_orders, rounded, negate, arithmetic = PAIRED_SINGLE_FORMS[decoded.op]
        registers = {'first': decoded.fra, 'second': decoded.frb, 'third': decoded.frc}
        text = slot0 + ' ' + slot1 + ' ' + ' '.join(' '.join(order) for order in nan_orders if order)
        lines = ['{']
        for name, register in registers.items():
            for slot, field in (('0', 'f64'), ('1', 'ps1')):
                if name + slot in text:
                    lines.append(f'\tconst double {name}{slot} = ctx.f[{register}].{field};')
        lines += [f'\tdouble slot0 = {slot0};', f'\tdouble slot1 = {slot1};']
        nan_rule_applies = self.accurate_nans or decoded.op in EVERY_MODE_NAN_RULE_FORMS
        for slot, order in (('slot0', nan_orders[0]), ('slot1', nan_orders[1])):
            if nan_rule_applies and order:
                padded = list(order) + [order[-1]] * (3 - len(order))
                lines.append(f'\tif ({slot} != {slot}) {slot} = ppc_nan_result({slot}, {", ".join(padded)});')
            elif order and decoded.op in PLAIN_VARIANT_NAN_FORMS:
                lines.append('\t' + _plain_variant_nan_line(slot, order))
            if negate:
                lines.append(f'\tif ({slot} == {slot}) {slot} = -{slot};')
            if rounded:
                lines.append(f'\t{slot} = (double)(float){slot};')
        # a division by zero in either slot (needs_div_by_zero): FPSCR ZX, as Dolphin's ps_div,
        # ps_res and ps_rsqrte (which write their results whatever ZE says)
        if self.div_zero:
            test = None
            if decoded.op == 'ps_div':
                test = ('(second0 == 0.0 && first0 == first0 && first0 != 0.0) || '
                        '(second1 == 0.0 && first1 == first1 && first1 != 0.0)')
            elif decoded.op in ('ps_res', 'ps_rsqrte'):
                test = 'second0 == 0.0 || second1 == 0.0'
            if test:
                lines.append(f'\tif ({test}) ppc_zero_divide(ctx, base, {self._game_address(site.address)});')
        lines += [f'\tctx.f[{decoded.rd}].f64 = slot0;', f'\tctx.f[{decoded.rd}].ps1 = slot1;']
        # the arithmetic ones set FPRF from the first result, as Dolphin does (needs_fprf)
        if self.fprf and arithmetic:
            lines.append('\tPPC_FPRF_S(slot0);')
        if decoded.rc:
            lines.append('\tPPC_CR1();')
        return lines + ['}'], True


# ---------------------------------------------------------------- translation tables

# integer loads (an LR walk stops at one through r1, R7.3.3)
INTEGER_LOAD_FORMS = frozenset(('lbz', 'lbzu', 'lbzx', 'lbzux', 'lhz', 'lhzu', 'lhzx', 'lhzux', 'lha', 'lhau',
                                'lhax', 'lhaux', 'lwz', 'lwzu', 'lwzx', 'lwzux', 'lhbrx', 'lwbrx', 'lwarx',
                                'lmw', 'lswi', 'lswx', 'eciwx'))
# the D-form loads and stores: (value kind, direction); their update forms by name
D_FORM_ACCESS_KINDS = {
    'lbz': ('u8', 'load'), 'lhz': ('u16', 'load'), 'lha': ('s16', 'load'), 'lwz': ('u32', 'load'),
    'stb': ('u8', 'store'), 'sth': ('u16', 'store'), 'stw': ('u32', 'store'),
    'lfs': ('f32', 'load'), 'lfd': ('f64', 'load'), 'stfs': ('f32', 'store'), 'stfd': ('f64', 'store'),
}
D_FORM_UPDATE_FORMS = {name + 'u': name for name in D_FORM_ACCESS_KINDS}
# accesses that only have an indexed form
INDEXED_ONLY_ACCESS_KINDS = {
    'lhbrx': ('u16r', 'load'), 'lwbrx': ('u32r', 'load'), 'sthbrx': ('u16r', 'store'),
    'stwbrx': ('u32r', 'store'), 'stfiwx': ('fint', 'store'), 'eciwx': ('u32', 'load'), 'ecowx': ('u32', 'store'),
}
INTEGER_VALUE_KINDS = frozenset(('u8', 'u16', 's16', 'u32', 'u16r', 'u32r'))
# the accesses lowered to a hardware block when their address is known (R5.4.2)
LOWERED_ACCESS_FORMS = frozenset(('lwz', 'lhz', 'lha', 'stw', 'sth'))
# instructions a linker-filled immediate may sit in (R4.15.2)
LINKER_FILLED_IMMEDIATE_FORMS = frozenset(
    ('addi', 'addis', 'ori', 'xori', 'andi.', 'oris', 'xoris', 'andis.', 'addic', 'addic.', 'subfic', 'mulli',
     'cmpi', 'cmpli', 'lmw', 'stmw') + tuple(D_FORM_ACCESS_KINDS) + tuple(D_FORM_UPDATE_FORMS))
# XO arithmetic: (first operand, second operand, carry in, writes CA) (R6.1.2)
CARRYING_ARITHMETIC_FORMS = {
    'add': ('rA', 'rB', 'none', False), 'addc': ('rA', 'rB', 'none', True), 'adde': ('rA', 'rB', 'carry', True),
    'addme': ('rA', 'all ones', 'carry', True), 'addze': ('rA', 'zero', 'carry', True),
    'subf': ('not rA', 'rB', 'one', False), 'subfc': ('not rA', 'rB', 'one', True),
    'subfe': ('not rA', 'rB', 'carry', True), 'subfme': ('not rA', 'all ones', 'carry', True),
    'subfze': ('not rA', 'zero', 'carry', True), 'neg': ('not rA', 'zero', 'one', False),
}
LOGICAL_REGISTER_FORMS = {
    'and': '{source} & {other}', 'andc': '{source} & ~{other}', 'or': '{source} | {other}',
    'orc': '{source} | ~{other}', 'xor': '{source} ^ {other}', 'nand': '~({source} & {other})',
    'nor': '~({source} | {other})', 'eqv': '~({source} ^ {other})',
    'extsb': '(uint32_t)(int32_t)(int8_t){source}', 'extsh': '(uint32_t)(int32_t)(int16_t){source}',
    'cntlzw': 'ppc_cntlzw({source})',
}
CONDITION_REGISTER_LOGICAL_FORMS = {
    'crand': '{first} & {second}', 'cror': '{first} | {second}', 'crxor': '{first} ^ {second}',
    'crnand': '({first} & {second}) ^ 1', 'crnor': '({first} | {second}) ^ 1',
    'creqv': '({first} ^ {second}) ^ 1', 'crandc': '{first} & ({second} ^ 1)', 'crorc': '{first} | ({second} ^ 1)',
}
NO_OPERATION_FORMS = frozenset(('dcbst', 'dcbt', 'dcbtst', 'sync', 'isync', 'eieio', 'tlbsync'))
# forms whose NaN result follows R6.9.6 whatever the game's accurate_nans setting (Addendum 4 D1, D2)
EVERY_MODE_NAN_RULE_FORMS = frozenset(
    [prefix + fused + suffix for prefix in ('f', 'fn') for fused in ('madd', 'msub') for suffix in ('', 's')]
    + [prefix + fused for prefix in ('ps_', 'ps_n') for fused in ('madd', 'msub')]
    + ['ps_madds0', 'ps_madds1', 'ps_muls0', 'ps_muls1'])
# add, sub, mul, div and sum forms outside accurate_nans: the same NaN on every machine
PLAIN_VARIANT_NAN_FORMS = frozenset(
    [operation + precision_suffix for operation in ('fadd', 'fsub', 'fmul', 'fdiv') for precision_suffix in ('', 's')]
    + ['ps_' + operation for operation in ('add', 'sub', 'mul', 'div', 'sum0', 'sum1')])


def _plain_variant_nan_line(result, operands):
    """Add, sub, mul, div and sum forms: frA's NaN first, the same NaN everywhere."""
    preferred_operand, other_operand = operands
    return f'if ({result} != {result}) {result} = ppc_plain_variant_nan({preferred_operand}, {other_operand});'


def _scalar_forms():
    """{op: (expression, operands used, NaN operand order, single, negated)} (R6.9.2-3, R6.9.6)."""
    forms = {}
    for name, expression, used, order in (
            ('fadd', 'first + second', 'first second', ('first', 'second')),
            ('fsub', 'first - second', 'first second', ('first', 'second')),
            ('fmul', 'first * third', 'first third', ('first', 'third')),
            ('fdiv', 'first / second', 'first second', ('first', 'second'))):
        forms[name] = (expression, used, order, False, False)
        forms[name + 's'] = (expression, used, order, True, False)
    fused = ('first', 'second', 'third')
    for name, double_expression, single_helper in (('madd', 'fma(first, third, second)', 'ppc_madd_single'),
                                                   ('msub', 'fma(first, third, -second)', 'ppc_msub_single')):
        single_expression = f'{single_helper}(first, third, second)'
        for negate in (False, True):
            prefix = 'fn' if negate else 'f'
            forms[prefix + name] = (double_expression, 'first second third', fused, False, negate)
            forms[prefix + name + 's'] = (single_expression, 'first second third', fused, True, negate)
    forms['frsp'] = ('second', 'second', ('second',), True, False)
    forms['fres'] = ('ppc_fres(second)', 'second', (), True, False)
    forms['frsqrte'] = ('ppc_frsqrte(second)', 'second', (), False, False)
    return forms


SCALAR_FLOATING_FORMS = _scalar_forms()


def _paired_forms():
    """{op: (slot 0, slot 1, (NaN order slot 0, slot 1), rounded, negated, arithmetic)} (R6.10.1)."""
    forms = {}
    for name, operator in (('add', '+'), ('sub', '-'), ('div', '/')):
        forms['ps_' + name] = (f'first0 {operator} second0', f'first1 {operator} second1',
                               (('first0', 'second0'), ('first1', 'second1')), True, False, True)
    forms['ps_mul'] = ('first0 * third0', 'first1 * third1',
                       (('first0', 'third0'), ('first1', 'third1')), True, False, True)
    for scaled in ('0', '1'):
        # the NaN choice sees the chosen C slot after its 25-bit rounding (Addendum 4 D2)
        scaled_operand = f'FloatRules::Force25Bit(third{scaled})'
        forms['ps_muls' + scaled] = (f'first0 * third{scaled}', f'first1 * third{scaled}',
                                     (('first0', scaled_operand), ('first1', scaled_operand)), True, False, True)
        forms['ps_madds' + scaled] = (f'ppc_madd_single(first0, third{scaled}, second0)',
                                      f'ppc_madd_single(first1, third{scaled}, second1)',
                                      (('first0', 'second0', f'third{scaled}'),
                                       ('first1', 'second1', f'third{scaled}')), True, False, True)
    for name, helper in (('madd', 'ppc_madd_single'), ('msub', 'ppc_msub_single')):
        for negate in (False, True):
            forms[('ps_n' if negate else 'ps_') + name] = (
                f'{helper}(first0, third0, second0)', f'{helper}(first1, third1, second1)',
                (('first0', 'second0', 'third0'), ('first1', 'second1', 'third1')), True, negate, True)
    forms['ps_sum0'] = ('first0 + second1', 'third1', (('first0', 'second1'), ()), True, False, True)
    forms['ps_sum1'] = ('third0', 'first0 + second1', ((), ('first0', 'second1')), True, False, True)
    forms['ps_sel'] = ('first0 >= 0.0 ? third0 : second0', 'first1 >= 0.0 ? third1 : second1',
                       ((), ()), False, False, False)
    forms['ps_res'] = ('ppc_fres(second0)', 'ppc_fres(second1)', ((), ()), False, False, True)
    forms['ps_rsqrte'] = ('ppc_frsqrte(second0)', 'ppc_frsqrte(second1)', ((), ()), True, False, True)
    for name, change in (('mr', '{}'), ('neg', '-{}'), ('abs', 'fabs({})'), ('nabs', '-fabs({})')):
        forms['ps_' + name] = (change.format('second0'), change.format('second1'), ((), ()), False, False, False)
    for name, first_slot, second_slot in (('00', 'first0', 'second0'), ('01', 'first0', 'second1'),
                                          ('10', 'first1', 'second0'), ('11', 'first1', 'second1')):
        forms['ps_merge' + name] = (first_slot, second_slot, ((), ()), False, False, False)
    return forms


PAIRED_SINGLE_FORMS = _paired_forms()


def _instruction_translators():
    """mnemonic -> FuncGen translator, for every instruction section 6 translates."""
    families = (
        (FuncGen._translate_branch, ('b',)),
        (FuncGen._translate_branch_conditional, ('bc',)),
        (FuncGen._translate_branch_to_link_register, ('bclr',)),
        (FuncGen._translate_branch_to_count_register, ('bcctr',)),
        (FuncGen._translate_system_call, ('sc',)),
        (FuncGen._translate_return_from_interrupt, ('rfi',)),
        (FuncGen._translate_trap, ('tw', 'twi')),
        (FuncGen._translate_immediate_arithmetic, ('addi', 'addis', 'addic', 'addic.', 'subfic', 'mulli')),
        (FuncGen._translate_carrying_arithmetic, tuple(CARRYING_ARITHMETIC_FORMS)),
        (FuncGen._translate_multiply_divide, ('mullw', 'mulhw', 'mulhwu', 'divw', 'divwu')),
        (FuncGen._translate_logical_immediate, ('ori', 'oris', 'xori', 'xoris', 'andi.', 'andis.')),
        (FuncGen._translate_logical_register, tuple(LOGICAL_REGISTER_FORMS)),
        (FuncGen._translate_shift, ('slw', 'srw', 'sraw', 'srawi')),
        (FuncGen._translate_rotate, ('rlwinm', 'rlwnm', 'rlwimi')),
        (FuncGen._translate_compare, ('cmp', 'cmpi', 'cmpl', 'cmpli')),
        (FuncGen._translate_condition_register,
         tuple(CONDITION_REGISTER_LOGICAL_FORMS) + ('mcrf', 'mcrxr', 'mfcr', 'mtcrf')),
        (FuncGen._translate_special_register, ('mfspr', 'mtspr', 'mftb', 'mfmsr', 'mtmsr')),
        (FuncGen._translate_segment_register, ('mfsr', 'mtsr', 'mfsrin', 'mtsrin')),
        (FuncGen._translate_memory_access, tuple(D_FORM_ACCESS_KINDS) + tuple(D_FORM_UPDATE_FORMS)
         + tuple(INDEXED_ACCESS_FORMS) + tuple(INDEXED_ONLY_ACCESS_KINDS)),
        (FuncGen._translate_multiple_word, ('lmw', 'stmw')),
        (FuncGen._translate_string, ('lswi', 'lswx', 'stswi', 'stswx')),
        (FuncGen._translate_reservation, ('lwarx', 'stwcx.')),
        (FuncGen._translate_paired_access, ('psq_l', 'psq_lu', 'psq_lx', 'psq_lux', 'psq_st', 'psq_stu',
                                             'psq_stx', 'psq_stux')),
        (FuncGen._translate_cache, ('icbi', 'dcbf', 'dcbi', 'dcbz', 'dcbz_l', 'tlbie', 'tlbia')
         + tuple(NO_OPERATION_FORMS)),
        (FuncGen._translate_scalar_floating, tuple(SCALAR_FLOATING_FORMS)),
        (FuncGen._translate_floating_move, ('fmr', 'fneg', 'fabs', 'fnabs', 'fsel')),
        (FuncGen._translate_floating_conversion, ('fctiw', 'fctiwz')),
        (FuncGen._translate_floating_compare, ('fcmpu', 'fcmpo', 'ps_cmpu0', 'ps_cmpo0', 'ps_cmpu1', 'ps_cmpo1')),
        (FuncGen._translate_fpscr_move, ('mffs', 'mtfsf', 'mtfsfi', 'mtfsb0', 'mtfsb1', 'mcrfs')),
        (FuncGen._translate_paired_single, tuple(PAIRED_SINGLE_FORMS)),
    )
    return {mnemonic: translator for translator, mnemonics in families for mnemonic in mnemonics}


# Read-only test probes and instruction patches of the selected game (recipes/<console>/<game>/hooks.json):
# a probe stores one register in g_tasProbe[slot] (usually the address of an object) before its
# instruction runs, telemetry that TAS scripts read (see docs/tas.md); it leaves guest state alone;
# patches replace an instruction with C++ (runtime-configurable tweaks).
PROBES, PATCHES = load_hooks()
# "blr"s that start a task on a new stack (hooks.json "stack_jumps"; FuncGen.insn)
STACK_JUMPS = load_stack_jumps()

# the indexed loads and stores: their D-form counterpart and whether they update rA
INDEXED_ACCESS_FORMS = {
    indexed: (plain, indexed.endswith('ux'))
    for plain in ('lbz', 'lhz', 'lha', 'lwz', 'stb', 'sth', 'stw', 'lfs', 'lfd', 'stfs', 'stfd')
    for indexed in (plain + 'x', plain + 'ux')
}
INSTRUCTION_TRANSLATORS = _instruction_translators()


def func_names(m, var, funcs):
    """Appends to m a PPCFuncName table named var with the functions in funcs (functions.json
    entries) that have a name ("name" from the recipe's symbols, or "sym"; else the SDK name
    Dolphin's signature database gave it, "sig", so a game without symbols, such as an
    experimental one, still has its SDK functions named), sorted by start, and returns its
    initializer ("var, count", or "nullptr, 0" when none has a name). The program puts these
    names in crash and hang reports (runtime/cpu/cpu.cpp)."""
    named = sorted((f['start'], f.get('end') or f['start'] + 4, display_name(f)) for f in funcs if display_name(f))
    if not named:
        return 'nullptr, 0'
    m.append(f'static const PPCFuncName {var}[] = {{\n')
    m += [f'\t{{ 0x{s:08X}u, 0x{e:08X}u, {c_str(n)} }},\n' for s, e, n in named]
    m.append('};\n\n')
    return f'{var}, {len(named)}'


def c_str(s):
    """A C++ string literal for s (UTF-8): quotes, backslashes and non-ASCII bytes escaped
    (octal, which can't run into the next character like \\x can), one literal per line of s
    (adjacent literals join; MSVC limits one literal's length)."""
    if not s:
        return '""'
    parts = []
    for line in s.encode('utf-8').split(b'\n'):
        esc = ''.join(chr(b) if 32 <= b < 127 and b not in (34, 92) else f'\\{b:03o}' for b in line)
        parts.append(esc)
    lines = [p + '\\n' for p in parts[:-1]] + ([parts[-1]] if parts[-1] else [])
    return ' '.join(f'"{p}"' for p in lines)


def write_if_changed(path, text):
    """Writes text (one string, or its pieces) to path unless the file already holds exactly that text (its
    timestamp then stays, so the build keeps the compiled object); True when it wrote (R2.5.3)."""
    data = text.encode('utf-8') if isinstance(text, str) else b''.join([piece.encode('utf-8') for piece in text])
    try:
        with open(path, 'rb') as existing:
            if os.fstat(existing.fileno()).st_size == len(data) and existing.read() == data:
                return False
    except OSError:
        pass   # (not there yet, or not readable)
    folder = os.path.dirname(path)
    if folder:
        os.makedirs(folder, exist_ok=True)
    with open(path, 'wb') as target:
        target.write(data)
    return True


# How many generated files are written at a time: most of the time goes to the system (opening and closing
# them, and on Windows its virus scanner), not to Python
WRITERS = 4


class CodeFile:
    """One generated file of functions while Generator.write puts it together: its pieces, joined only when it is
    written, and what they call and how big each function is, noted as they are added (searching the finished files for
    it took most of the writing time)."""

    def __init__(self, first):
        self.name = f'ppc_recomp.{first[3:]}.cpp'   # fn_80005780 -> ppc_recomp.80005780.cpp
        self.pieces, self.size = [], 0
        self.starts = []        # where each function's definition begins
        self.called, self.overrides = set(), set()      # the names in its text

    def add(self, pieces, start):
        """A function: its text in pieces that each end with a line, and where in it the definition begins."""
        self.starts.append(self.size + start)
        for piece in pieces:
            self.pieces.append(piece)
            self.size += len(piece)
            self.called.update(FN_NAME.findall(piece))
            self.overrides |= overrides_called(piece)

    def cost(self):
        """What it takes to compile it, for the order: compile time grows faster than a function's size (the
        optimizer on one huge function), so the squares of the functions' sizes."""
        return sum((b - a) ** 2 for a, b in zip(self.starts, [*self.starts[1:], self.size]))


OVERRIDE_CALL = re.compile(r'ovr_(?<!\wovr_)(\w+)')


def overrides_called(text):
    """The runtime's overrides a piece of generated code calls, by name."""
    found = set(OVERRIDE_CALL.findall(text))
    if 'PPC_STACK_SWITCH(' in text:   # (ppc_context.h's macro calls ovr_GameStackSwitch)
        found.add('GameStackSwitch')
    return found


class Release:
    """One release of the game as the recompiler sees it: its program image and functions, the
    runtime's overrides, its modules, Gecko codes, game options and code mods."""

    _staged = None   # (staged_info)

    def __init__(self, region, modules=None):
        """modules: only these modules (names) are read, for the code of one function (tools/hot_entry.py), without what
        only the files of a whole build need: the code mods' hooks and main.dol's changes. None: everything."""
        wanted = lambda name: modules is None or name in modules
        self.region, self.index, self.fprf = region, REGIONS.index(region), needs_fprf(region.game_id)
        self.div_zero = needs_div_by_zero(region.game_id)
        self.accurate_nans = needs_accurate_nans(region.game_id)
        self.low_dcbz = low_dcbz_hack(region.game_id)
        self.dol = Dol(region.dol())
        self.mmu = needs_mmu(region.game_id) or sets_page_table(region)
        with open(region.out('functions.json'), encoding='utf-8') as listing:
            self.funcs = json.load(listing)
        self.main_funcs = [(entry['start'], entry['end']) for entry in self.funcs]
        # return points longjmp-like jumps reached while the game was played (tools/
        # build_generated.py: out/<id>/return_points.json): each gets a continuation (write)
        rp_path = region.out('return_points.json')
        self.return_points = set(json.load(open(rp_path))) if os.path.exists(rp_path) else set()
        override_list = region.out('overrides.txt')
        overrides = []
        if os.path.exists(override_list):
            with open(override_list, encoding='utf-8') as listing:
                overrides = listing.read().split()
        # (the recipe's column, with what this release's own SDK search found that it lacks)
        # (the release's game addresses, the runtime's table; with the ready native layers'
        # functions for what is bound by name below: overrides and code mods' hooks, which the
        # runtime's table doesn't list, game_addrs.release_addrs native=True)
        self.addrs = release_addrs(region)
        self.bind_addrs = release_addrs(region, native=True)
        # (0: a name this release doesn't have; a release's other program has only the SDK's)
        at = {name: a for name, _, a in self.bind_addrs if a}
        overrides_by_address = {}
        for override_name in overrides:
            if override_name in at:
                overrides_by_address[at[override_name]] = override_name
        patches_by_address = {}
        for patch_name, patch_text in PATCHES.items():
            if patch_name in at:
                patches_by_address[at[patch_name]] = patch_text
        probes_by_address = {}
        for probe_name, probe_value in PROBES.items():
            if probe_name in at:
                probes_by_address[at[probe_name]] = probe_value
        self.overrides = overrides_by_address
        self.patches = patches_by_address
        self.probes = probes_by_address
        self.stack_jumps = {at[n] for n in STACK_JUMPS if n in at}
        self.inserts = self.load_inserts()
        # functions that can return past their caller (find_unwinders), but not the ones the
        # runtime overrides (their LR afterwards is the runtime's business: OSLoadContext)
        # (worked out as FuncGen asks, below: the Blood lifter finds its own)
        # the same, counting a function that runs into the next one: a bclrl through a handler
        # table in one of these returns too when its callee comes back with another LR
        # (FuncGen.find_table_calls): unwinders_ft
        # the HOME menu module linked at a fixed address: one more text section of the image,
        # its functions after main.dol's
        self.rso_funcs = []
        self.rso = None
        module_info_path = region.out('rso_info.json')
        if os.path.exists(module_info_path):
            with open(region.out('rso_info.json'), encoding='utf-8') as info:
                self.rso = json.load(info)
            with open(region.out('rso_image.bin'), 'rb') as image:
                home_menu_image = image.read()
            self.dol.sections = self.dol.sections + [Section('text', 7, 0, self.rso['text'], home_menu_image)]
            self.dol.text = text_sections(self.dol.sections)
            with open(region.out('rso_functions.json'), encoding='utf-8') as listing:
                self.rso_funcs = json.load(listing)
            self.funcs = self.funcs + self.rso_funcs
        self.starts = {entry['start'] for entry in self.funcs}
        # Optional: modules that take turns at one place (recipe "modules", tools/modules.py),
        # each recompiled on its own; their functions are keyed (module index, start)
        listed = region.modules()
        self.mods = [ModuleUnit(self, i, m['name']) for i, m in enumerate(listed) if wanted(m['name'])]
        # Optional: modules recompiled for any load address (tools/rel_modules.py), after them
        # (same function keys); k: each one's g_ppcModDelta entry
        idx = region.out('relmods', 'index.json')
        names = json.load(open(idx)) if os.path.exists(idx) else []
        self.relmods = [RelModuleUnit(self, len(listed) + k, n, k) for k, n in enumerate(names) if wanted(n)]
        self.mods += self.relmods
        for address, override_name in sorted(self.overrides.items()):
            if address not in self.starts:
                sys.exit(f'{region.game_id}: override {override_name} is bound to {address:08X}, '
                         'which is not the start of a function')
        self.names = {}
        # code mods (tools/stage.py): their C++ hooks, the changes to main.dol the program
        # applies when it loads it, and which mods (with which content) this build has
        staged = self.staged_info()
        # game options (tools/stage.py load_options): their instructions, and the table the
        # program reads (write_release)
        self.switched = self.load_switched(staged)
        # instructions the game patches while playing (plugin hooks): checked at run time
        # (FuncGen.plain), in main.dol and in the modules recompiled for any load address
        import patch_sites
        ps = patch_sites.load(region)
        self.patch_sites = ps.get(None, set())
        for m in self.relmods:
            m.patch_sites = ps.get(m.name, set())
        self.patch_text = patch_sites.runtime_text(ps)
        self.options = staged.get('options', [])
        self.presets = staged.get('presets', [])
        self.restores = staged.get('restores', [])
        self.hooks, self.hook_files = self.load_hooks(staged) if modules is None else ({}, [])
        self.dol_patch, self.dol_size = self.make_dol_patch() if modules is None else ([], 0)
        self.code_mods = '\\n'.join(f'{m["name"]}={m["fingerprint"]}'.replace('\\', '\\\\').replace('"', '\\"')
                                    for m in staged.get('mods', []) if m.get('for_release'))

    @functools.cached_property
    def unwinders(self):
        return Unwinders(self.dol, self.funcs[:len(self.main_funcs)], besides=self.overrides)

    @functools.cached_property
    def unwinders_ft(self):
        return Unwinders(self.dol, self.funcs[:len(self.main_funcs)], fall_through=True, besides=self.overrides)

    def staged_info(self):
        """out/<id>/staging/staged.json (tools/stage.py), read once: every module asks for it. Only read what it gives:
        it is the same object for all."""
        if self._staged is None:
            path = self.region.out('staging', 'staged.json')
            self._staged = {}
            if os.path.exists(path):
                with open(path, encoding='utf-8') as listing:
                    self._staged = json.load(listing)
        return self._staged

    def load_hooks(self, staged):
        """The code mods' C++ hooks of this release: ({function start: (before names, after
        names, replace name or None)}, [(mod, hook file)]). A hook names its function by
        address, by a game_addrs name, or by a symbol name of the analysis; one that isn't a
        function start of main.dol here is left out with a warning."""
        by_name = {}
        for f in self.funcs:
            for key in ('name', 'sig'):
                if f.get(key):
                    by_name.setdefault(f[key], f['start'])
        by_name.update({n: a for n, kind, a in self.bind_addrs if kind == 'func'})
        # main.dol's functions, and the release's one run-time module's (which sit beside them)
        main_starts = {s for s, _ in self.main_funcs} | {f['start'] for f in self.rso_funcs}
        hooks, files = {}, []
        for h in staged.get('hooks', []):
            files.append((h['mod'], h['file']))
            text = open(h['file'], encoding='utf-8', errors='replace').read()
            text = re.sub(r'//[^\n]*|/\*.*?\*/', '', text, flags=re.S)   # not the comments
            for kind, module, where, name in HOOK_RE.findall(text):
                keys, what = self._hook_keys(module, where, by_name, main_starts)
                if not keys:
                    print(f'{self.region.game_id}: warning: mod {h["mod"]}: hook {name} on '
                          f'{module + ":" if module else ""}{where}: {what}; not hooked', file=sys.stderr)
                    continue
                for key in keys:
                    e = hooks.setdefault(key, {'BEFORE': [], 'AFTER': [], 'REPLACE': []})
                    e[kind].append(name)
        out = {}
        for a, e in hooks.items():
            if len(e['REPLACE']) > 1:
                where = f'{self.mods[a[0]].name}:{a[1]:08X}' if isinstance(a, tuple) else f'{a:08X}'
                print(f'{self.region.game_id}: warning: {where} is replaced by several hooks '
                      f'({", ".join(e["REPLACE"])}); the first in load order wins', file=sys.stderr)
            out[a] = (tuple(e['BEFORE']), tuple(e['AFTER']), e['REPLACE'][0] if e['REPLACE'] else None)
        return out, files

    def _hook_keys(self, module, where, by_name, main_starts):
        """The functions a hook names: [key] (a start in main.dol or the release's module,
        or (module index, start) in a module that takes turns; a module hooks its modded
        versions too, which sit at the same place), and why none when it is []."""
        if not module:
            a = int(where, 16) if where.lower().startswith('0x') else by_name.get(where)
            if a is None:
                return [], 'is not a known name'
            if a not in main_starts:
                return [], f'{a:08X} is not a function start in main.dol'
            # a function of the release's module: its modded versions (module~<mod>) too
            return [a] + [(m.idx, a) for m in self.mods if m.name.startswith('module~') and a in m.starts], ''
        units = [m for m in self.mods if m.name == module or m.name.startswith(module + '~')]
        if not units:
            return [], f'this release has no module {module}'
        keys = []
        for m in units:
            names = {}
            for f in m.funcs:
                for key in ('name', 'sig'):
                    if f.get(key):
                        names.setdefault(f[key], f['start'])
            a = int(where, 16) if where.lower().startswith('0x') else names.get(where)
            if a is not None and a in m.starts:
                keys.append((m.idx, a))
        return keys, f'not a function start in module {module}'

    def make_dol_patch(self):
        """How the staged main.dol differs from the installed one (code mods, baked Gecko
        codes): [(file offset, bytes)] and the staged size, or ([], 0) when they are the same.
        Runs of changes less than 16 bytes apart are joined."""
        base = open(self.region.base_dol(), 'rb').read()
        staged = self.dol.raw
        if base == staged:
            return [], 0
        runs, i, n, step = [], 0, len(staged), 256
        while i < n:
            # skip equal blocks quickly
            if i + step <= len(base) and staged[i:i + step] == base[i:i + step]:
                i += step
                continue
            if i < len(base) and staged[i] == base[i]:
                i += 1
                continue
            last, j = i, i
            while j < n and j - last < 16:
                if j >= len(base) or staged[j] != base[j]:
                    last = j
                j += 1
            runs.append((i, staged[i:last + 1]))
            i = last + 1
        return runs, n

    def _in_main(self):
        """A test for an address: whether it is inside one of main.dol's functions."""
        reach, spans = [], []     # (their ends made to grow, so that the last one that starts before it tells)
        for start, end in sorted(self.main_funcs):
            spans.append(start)
            reach.append(max(end, reach[-1] if reach else 0))

        def inside(address):
            k = bisect.bisect_right(spans, address) - 1
            return k >= 0 and address < reach[k]
        return inside

    def load_inserts(self):
        """Gecko C2 codes of this release (tools/stage.py, out/<id>/staging/staged.json
        "inserted"): {address: [(cave address, words, code name, guard), ...]} in list order.
        guard: None (always on), ('hook', key) (inside an if-block: the code engine turns it
        on) or ('option', n) (game option n). A code whose address is not inside one of
        main.dol's functions is left out with a warning."""
        out, inside = {}, self._in_main()
        for e in self.staged_info().get('inserted', []):
            a = int(e['addr'], 16)
            if not inside(a):
                print(f'{self.region.game_id}: warning: Gecko C2 code {e["code"]!r} at {a:08X} is not '
                      'inside a function; not applied', file=sys.stderr)
                continue
            guard = (('hook', int(e['guard'], 16)) if e.get('guard') else
                     ('option', e['option']) if e.get('option') is not None else None)
            out.setdefault(a, []).append((int(e['cave'], 16), [int(w, 16) for w in e['words']], e['code'], guard))
        return out

    def load_switched(self, staged):
        """The game options' writes into main.dol's code (staged.json "switched"): {address:
        [(new word, option index), ...]} in list order (recompiled both ways, FuncGen.plain)."""
        out, inside = {}, self._in_main()
        for e in staged.get('switched', []):
            a = int(e['addr'], 16)
            if not inside(a):
                print(f'{self.region.game_id}: warning: game option code {e["code"]!r} writes {a:08X}, which is '
                      'not inside a function; not applied', file=sys.stderr)
                continue
            # a write inside an if-block: switched by the code engine (Gecko_HookOn)
            sw = ('hook', int(e['guard'], 16)) if e.get('guard') else e['option']
            out.setdefault(a, []).append((int(e['word'], 16), sw))
        return out

    def is_func(self, a):
        return a in self.starts

    def fname(self, a):
        return self.names[a]

    def bodies(self):
        settings = (self.fprf, self.div_zero, self.accurate_nans, self.mmu, self.low_dcbz, MMIO_LOWER, STACK_FORWARD)
        made = blood_lift.bodies(self, lambda unit, f: FuncGen(unit, f).gen(), Body, display_name, lambda unit: settings)
        if made is not None:
            return made
        out = {f['start']: FuncGen(self, f).gen() for f in self.funcs}
        for m in self.mods:
            out.update({(m.idx, f['start']): FuncGen(m, f).gen() for f in m.funcs})
        return out


class ModuleUnit:
    """One of the modules a release links one at a time at the same place: its linked code
    (out/<id>/modules/<name>/) seen together with main.dol, so its calls reach its own
    functions first and main.dol's otherwise. Used by FuncGen in place of the Release."""

    def __init__(self, rel, idx, name):
        self.rel, self.idx, self.name = rel, idx, name
        d = rel.region.out('modules', name)
        if not os.path.exists(os.path.join(d, 'info.json')):
            sys.exit(f'{rel.region.game_id}: module {name} is not linked yet (tools/modules.py)')
        self.info = json.load(open(os.path.join(d, 'info.json')))
        img = open(os.path.join(d, 'image.bin'), 'rb').read()
        self.dol = copy.copy(rel.dol)
        self.dol.sections = rel.dol.sections + [Section('text', 7, 0, self.info['text'], img)]
        self.dol.text = text_sections(self.dol.sections)
        self.funcs = json.load(open(os.path.join(d, 'functions.json')))
        self.starts = {entry['start'] for entry in self.funcs}
        self.probes, self.patches = {}, {}
        # the name in the generated code: a C identifier
        self.cname = ''.join(c if c.isalnum() else '_' for c in name)

    def is_func(self, a):
        return a in self.starts or self.rel.is_func(a)

    def fname(self, a):
        return self.rel.names[(self.idx, a)] if a in self.starts else self.rel.names[a]


class RelModuleUnit(ModuleUnit):
    """A module recompiled for any load address (tools/rel_modules.py, out/<id>/relmods/
    <name>/): linked at a stand-in address; the values the game's linker fills in are read
    from memory (dyn), and its own code addresses add g_ppcModDelta[reloc_k] (FuncGen.pc)."""

    def __init__(self, rel, idx, name, k):
        self.rel, self.idx, self.name, self.reloc_k = rel, idx, name, k
        d = rel.region.out('relmods', name)
        self.info = json.load(open(os.path.join(d, 'info.json')))
        img = open(os.path.join(d, 'image.bin'), 'rb').read()
        self.dol = copy.copy(rel.dol)
        self.dol.sections = rel.dol.sections + [Section('text', 7, 0, self.info['text'], img)]
        self.dol.text = text_sections(self.dol.sections)
        self.funcs = json.load(open(os.path.join(d, 'functions.json')))
        self.starts = {entry['start'] for entry in self.funcs}
        self.probes, self.patches = {}, {}
        self.canon_lo, self.canon_hi = self.info['text'], self.info['text'] + self.info['size']
        self.dyn = {int(a, 16): v for a, v in self.info['dyn'].items()}
        self.cname = 'rm_' + ''.join(c if c.isalnum() else '_' for c in name)
        # where Gecko code lists expect it (recipe "module_addresses"): their inserted
        # assembly (staged.json "module_inserted") is compiled in, and addresses in it that
        # point into the module are taken as the same place in the recompiled one (translate)
        exp = (CONFIG.get('module_addresses') or {}).get(name)
        self.expected = int(exp, 16) if exp else None
        self.inserts = {}
        for e in rel.staged_info().get('module_inserted', []):
            if e['module'] != name:
                continue
            a = int(e['addr'], 16)
            if not any(f['start'] <= a < f['end'] for f in self.funcs):
                print(f'{rel.region.game_id}: warning: Gecko code at {a:08X} in module {name} is not inside a '
                      'function; not applied', file=sys.stderr)
                continue
            guard = ('hook', int(e['guard'], 16)) if e.get('guard') else None
            self.inserts.setdefault(a, []).append((int(e['cave'], 16), [int(w, 16) for w in e['words']], e['code'], guard))
        # the code list's writes inside an if-block: compiled both ways (FuncGen.plain)
        self.switched = {}
        for e in rel.staged_info().get('module_switched', []):
            if e['module'] != name:
                continue
            data = bytes.fromhex(e['bytes'])
            for k in range(0, len(data) & ~3, 4):
                a = int(e['addr'], 16) + k
                if any(f['start'] <= a < f['end'] for f in self.funcs):
                    self.switched.setdefault(a, []).append((struct.unpack_from('>I', data, k)[0],
                                                            ('hook', int(e['guard'], 16))))

    def translate(self, t):
        """An address a Gecko code uses for this module (where the code list expects it) as
        the stand-in address of the recompiled module; others unchanged."""
        if self.expected is not None and self.expected <= t < self.expected + (self.canon_hi - self.canon_lo):
            return t - self.expected + self.canon_lo
        return t


def display_name(f):
    """A function's name for people (functions.json entry): a decompilation's or the disc's
    symbol ("name", tools/dtk_symbols.py, symbol maps), else "sym", else the SDK name Dolphin's
    signature database gave it ("sig": 'VISetBlack \tvi.a vi.o' -> 'VISetBlack'); None if none.

    It goes into the crash reports' name table (func_names) and into a comment above the
    function's code, never into its C++ name: that is fn_<address> alone. A name in the C++
    name (fn_803FA280_strcpy, as before) is written wherever the function is called, so a
    name that changed (a better symbol map, another signature match) changed every file that
    calls it, which is nearly all of them, and the whole game compiled again for a name. LEGO
    Indiana Jones 2 and Pikmin had thousands of functions renamed that way between two builds
    of the same recipe. Now a new name changes one comment and one table."""
    sig = (f.get('sig') or '').split()
    return f.get('name') or f.get('sym') or (sig[0] if sig else None)


def per_release_worker(release_id_and_call_names):
    """Run in the process pool: one release's bodies ({function key: Body}), its Release rebuilt
    from its game ID alone and given the call names pairing chose (R8.11)."""
    game_id, call_names = release_id_and_call_names
    release = Release(by_id(game_id))
    release.names = call_names
    return release.bodies()


def whole_text(entries):
    """A function's entries as one text, to look for names in."""
    return entries.text if isinstance(entries, blood_lift.LazyEntries) else '\n'.join(entries)


def text_sections(sections):
    """The text sections of an image's section list (dol.Section.kind == 'text')."""
    return [section for section in sections if section.kind == 'text']


def release_symbol_identifier(name):
    """A display name as a C identifier: every other character becomes '_' (R9.3)."""
    return re.sub(r'[^A-Za-z0-9_]', '_', name)


# a number in the generated code that merge() may offset per release: 0x, uppercase hex digits,
# an optional u (ull: a 64-bit one, never offset), not part of a longer word
HEX_LITERAL_CONVENTION = re.compile(r'(?<![A-Za-z0-9_])0x[0-9A-F]+(?:ull|u)?')
# the text before a literal that labels a switch case (a compile-time constant: never offset)
SWITCH_CASE_ENDING = re.compile(r'\bcase\s*$')
# a recompiled function's name in the generated code (every one starts with fn_)
# a call of a recompiled function by its name, and what a shared body says of its release (Generator.merge)
CALL = re.compile(r'\b(fn_\w+)\(ctx, base\);')
HOST_JUMP_BUFFER = re.compile(r'^\t+(PPCHostJmpBuf \w+;)\n', re.M)   # (_host_setjmp_lines)
RELEASE_DELTA = re.compile(r'g_ppcDelta\[(\d+)\]')
SHARED_NAME = re.compile(r'_impl$')
SHARED_FUNCTIONS = '''
// A function that several of the disc's programs share. own: the table of the program it works for, given by its caller:
// own[0] is the program's release index, own[1 + k] what g_ppcDelta[k] is for it. program_calls[own[0]]: the functions such a function
// calls that are not the same one in every program.
#define PPC_SHARED_FUNC(x) \\
    void x([[maybe_unused]] PPCContext& __restrict ctx, [[maybe_unused]] uint8_t* __restrict base, [[maybe_unused]] const uint32_t* __restrict own)
'''
PROGRAM_CALLS = 'extern const PPCFunc* const program_calls[];\n'
FN_NAME = re.compile(r'fn_(?<!\wfn_)\w+')   # \bfn_\w+, but searched for by its first letters: 2.5 times faster
# its base: up to its address (a release's own body of a function adds _<ns>: fn_80001234_rmge01)
FN_BASE = re.compile(r'(fn_.*?[0-9A-F]{8})(?:_|$)')
# Where one generated file ends is chosen by the functions themselves, not by counting from the
# start (content-defined chunking). Files were cut by counting lines from the start and numbered
# (ppc_recomp.0, .1 ...): an edit that changed how many files came before it renumbered every
# later one, and they all compiled again (one edit in ten changed 37 or more of 135 files in
# tools/tests/test_chunking.py, up to 130). Now the files after a change get the same boundaries
# back, so only the file with the change (perhaps a neighbour too: at most 8 in that test) is
# new, and files are named after their first function, so the others keep their name and their
# compiled object.
# a file boundary after about 1 function in CHUNK_SPREAD, once a file is half full
# (Generator.write); with functions of ~50 lines that closes a file at about per_file
CHUNK_SPREAD = 64


def chunk_boundary(base):
    """Whether a function ends a generated file (when the file is big enough): from a hash
    of its base name alone, so the same function decides the same way in every build."""
    return int(hashlib.sha1(base.encode()).hexdigest()[:8], 16) % CHUNK_SPREAD == 0


class Chunker:
    """Where the generated files end (Generator.write): add() each function in order, with
    its size in lines; True means the file ends after it. A file ends after a function that
    is a boundary (chunk_boundary) once it holds per_file // 2 lines, or at 2 * per_file."""

    def __init__(self, per_file):
        self.per_file, self.count = per_file, 0

    def add(self, base, lines):
        self.count += lines
        if self.count >= 2 * self.per_file or (self.count >= self.per_file // 2 and chunk_boundary(base)):
            self.count = 0
            return True
        return False


# more entries chosen per release than this and a function is not merged (R8.3 step 4)
SELECTION_LIMIT = 8
MOST_DELTAS = 65536      # (runtime/cpu/ppc_context.h PPC_MAX_DELTAS)


class Generator:
    """Generates a game's releases together: functions they have in common get one body where
    the releases' copies merge (differing addresses through g_ppcDelta, the rest chosen by
    g_ppcRelease), and the files of the generated folder are written from the groups."""

    def __init__(self, rels):
        # deltas: offset tuple -> its g_ppcDelta index, in the order they were first needed
        self.rels, self.deltas, self.groups = rels, {}, []
        # the names of the functions that several of a disc's programs share (pair). Which program such a function works for is
        # said by its caller (its third parameter, SHARED_FUNCTIONS), not by g_ppcRelease and g_ppcDelta: those change while the
        # loader that brings the next program in is still running, and it has to go on as itself
        self.of_programs = set()
        # calls: names by release (None: not there) -> its index in every program's table of functions (program_calls)
        self.calls = {}
        self.stats = dict.fromkeys(('shared', 'per release', 'single', 'delta', 'select'), 0)

    def _pair_with_reference(self, release):
        """{reference start: later start} for one later release (R8.2)."""
        reference = self.rels[0]
        # another program on the disc (tools/regions.py): not a version of the first release, but often built from the same
        # sources (Call of Duty 2: Big Red One has a program for every level). Only functions with the same code but for
        # addresses are paired; the others stay its own (fn_<ns>_<address>)
        if isinstance(release.region, Executable):
            # (several releases, each with programs: a function of the releases' own can't name one caller. Only the programs share)
            if sum(not isinstance(r.region, Executable) for r in self.rels) > 1:
                return {}
            return region_map.same_functions(self._kinds(reference), self._kinds(release))
        program_map = region_map.RegionMap(reference.dol, reference.main_funcs, release.dol, release.main_funcs)
        # (the linked module's pairs come last, so where both name a reference start, theirs stays)
        candidate_pairs = {**dict(program_map.func_pairs), **self._linked_module_pairs(reference, release)}
        reference_starts_by_partner = {}
        for reference_start, partner_start in candidate_pairs.items():
            reference_starts_by_partner.setdefault(partner_start, []).append(reference_start)
        # a later function claimed by several reference functions stays with none of them
        return {reference_starts[0]: partner_start
                for partner_start, reference_starts in reference_starts_by_partner.items()
                if len(reference_starts) == 1}

    @staticmethod
    def _kinds(release):
        """region_map.kinds_of the release's own functions, worked out once. Without those that a code mod hooks or that are
        entered at a return point: what calls these can't say for which program."""
        if not hasattr(release, 'kinds'):
            points = sorted(getattr(release, 'return_points', ()))
            hooks = getattr(release, 'hooks', {})
            release.kinds = region_map.kinds_of(release.dol, [
                (start, end) for start, end in release.main_funcs
                if start not in hooks and bisect.bisect_right(points, start) == bisect.bisect_left(points, end)])
        return release.kinds

    @staticmethod
    def _linked_module_pairs(reference, release):
        """{start: start} for the extra linked module's functions with the same start and end in
        both releases, when both link that module at the same text address and size (R8.2)."""
        reference_module, later_module = reference.rso, release.rso
        if reference_module is None or later_module is None or any(
                reference_module[field] != later_module[field] for field in ('text', 'size')):
            return {}
        reference_ranges, later_ranges = ({(entry['start'], entry['end']) for entry in functions}
                                          for functions in (reference.rso_funcs, release.rso_funcs))
        return {start: start for start, _end in reference_ranges & later_ranges}

    def pair(self):
        """Groups every function of every release (R8.2) and names each release's members."""
        partners = [self._pair_with_reference(release) for release in self.rels[1:]]
        self.groups = list(self._ordered_groups(partners))
        self.of_programs = {name for name, members in self.groups
                            if len(members) > 1 and any(isinstance(self.rels[k].region, Executable) for k in members)}
        for release_position, release in enumerate(self.rels):
            release.names.update({key: group_name for group_name, member_map in self.groups
                                  for position, key in member_map.items() if position == release_position})

    def _ordered_groups(self, partners):
        """(group name, member map) in the binding order of R8.2: each reference function with
        its partners, then each later release's functions no reference function took, then
        every release's module functions."""
        reference, *later_releases = self.rels
        for start in (entry['start'] for entry in reference.funcs):
            yield f'fn_{start:08X}', dict([(0, start)] + [(position, pairs[start]) for position, pairs
                                                          in enumerate(partners, 1) if start in pairs])
        of_programs, later = {}, []
        for position, (release, pairs) in enumerate(zip(later_releases, partners), 1):
            partner_starts = set(pairs.values())
            unpaired = [entry['start'] for entry in release.funcs if entry['start'] not in partner_starts]
            if not isinstance(release.region, Executable):
                yield from ((f'fn_{release.region.ns}_{start:08X}', {position: start}) for start in unpaired)
                continue
            # the disc's other programs share functions among each other too that the first release hasn't
            alone = set(unpaired)
            kinds = {code: [s for s in starts if s in alone] for code, starts in self._kinds(release).items()}
            joined = {}     # start -> the group it joins
            for code, starts in kinds.items():
                joined.update(zip(starts, of_programs.get(code, ())))
            fresh = {start: (f'fn_{release.region.ns}_{start:08X}', {position: start}) for start in unpaired if start not in joined}
            for start, group in joined.items():
                group[1][position] = start
            for code, starts in kinds.items():
                of_programs.setdefault(code, []).extend(fresh[s] for s in starts if s in fresh)
            later.extend(fresh.values())
        yield from later
        for position, release in enumerate(self.rels):
            for module in release.mods:
                yield from ((f'fn_{release.region.ns}_{module.cname}_{entry["start"]:08X}',
                             {position: (module.idx, entry['start'])}) for entry in module.funcs)



    def share_modules(self, bodies):
        """Module functions that are the same in several releases (a module the mod left
        alone, or the parts of one it didn't change) get one body: same module, same stand-in
        address, and the same code once the calls to other shared functions use the shared
        name. Nothing is approximated: every member compiles to exactly what it did on its
        own, so the releases simply point at one copy (fewer functions to compile). The
        shared function keeps the name of the first release's copy. Changes self.groups,
        the releases' names and the bodies' call names; returns how many copies it saved."""
        # candidates: (module name, stand-in start) -> [(group index, release, key)]
        cand = {}
        for gi, (name, g) in enumerate(self.groups):
            if len(g) != 1:
                continue
            (k, a), = g.items()
            rel = self.rels[k]
            if not isinstance(a, tuple) or rel.overrides.get(a) or rel.hooks.get(a):
                continue   # main.dol (pair() already shares those), or wrapped
            cand.setdefault((rel.mods[a[0]].name, a[1]), []).append((gi, k, a))
        # each candidate: its code with the called names taken out, and those names in order
        skel, calls = {}, {}
        for ms in cand.values():
            if len(ms) < 2:
                continue
            skel.update(self._skeletons([(gi, bodies[k][a]) for gi, k, a in ms]))
            calls.update((gi, FN_NAME.findall(whole_text(bodies[k][a].entries))) for gi, k, a in ms)
        # classes: first by module, address and code; then split until every member's calls
        # reach the same functions (a shared callee by its class, any other by its exact name)
        cls = {}
        for ms in cand.values():
            by, seen = {}, set()
            for gi, k, _ in ms:
                # one member per release (two of a release's modules can share a name)
                if gi in skel and (skel[gi], k) not in seen:
                    seen.add((skel[gi], k))
                    by.setdefault(skel[gi], []).append(gi)
            for members in by.values():
                if len(members) > 1:
                    for gi in members:
                        cls[gi] = members[0]
        group_of = {self.groups[gi][0]: gi for gi in skel}
        changed = True
        while changed:
            changed = False
            by = {}
            for gi, c in cls.items():
                # (a function that the disc's programs share is told which one calls it: another program's copy says another)
                (k, _), = self.groups[gi][1].items()
                sig = tuple(('c', cls[group_of[n]]) if n in group_of and group_of[n] in cls else ('n', n, k if n in self.of_programs else None)
                            for n in calls[gi])
                by.setdefault((c, sig), []).append(gi)
            new = {}
            for members in by.values():
                if len(members) > 1:
                    for gi in members:
                        new[gi] = members[0]
            if new != cls:
                cls, changed = new, True
        # one group per class (in the first member's place), its members' calls renamed
        members_of = {}
        for gi, c in cls.items():
            members_of.setdefault(c, []).append(gi)
        rename, drop = {}, set()
        for c, ms in members_of.items():
            ms.sort()
            shared, g = self.groups[ms[0]][0], {}
            for gi in ms:
                name, mg = self.groups[gi]
                (k, a), = mg.items()
                g[k] = a
                self.rels[k].names[a] = shared
                if gi != ms[0]:
                    rename[name] = shared
                    drop.add(gi)
            self.groups[ms[0]] = (shared, g)
        self.groups = [x for gi, x in enumerate(self.groups) if gi not in drop]
        if rename:
            sub = lambda m: rename.get(m.group(), m.group())
            # only a later release's names are renamed, and a release only calls its own
            for per in bodies[1:]:
                for a, b in per.items():
                    renamed = rename.keys() & set(FN_NAME.findall(whole_text(b.entries)))
                    if not renamed:
                        continue
                    if isinstance(b.entries, blood_lift.LazyEntries) and all(len(n) == len(rename[n]) for n in renamed):
                        entries = blood_lift.LazyEntries(FN_NAME.sub(sub, b.entries.text), b.entries.table)
                    else:
                        entries = [FN_NAME.sub(sub, e) if 'fn_' in e else e for e in b.entries]
                    per[a] = b._replace(entries=entries)
        return len(drop)

    @staticmethod
    def _skeletons(candidates):
        """{group index: a value that is the same for the same code with the called names taken out}, for the
        candidates [(group index, body)] of one function. The Blood program's texts are compared whole first: cutting
        them into entries is most of the work, and they are nearly always the same."""
        alike = {}
        for gi, b in candidates:
            lazy = isinstance(b.entries, blood_lift.LazyEntries)
            alike.setdefault((FN_NAME.sub('@', b.entries.text), b.entries.table) if lazy else gi, []).append((gi, b))
        found = {}
        for same in alike.values():
            b = same[0][1]
            key = '' if len(alike) == 1 else hashlib.sha256(
                (FN_NAME.sub('@', '\n'.join(b.entries)) + repr(sorted(b.labels))).encode()).digest()
            found.update((gi, key) for gi, _ in same)
        return found

    def delta(self, members, values):
        """The g_ppcDelta index of the offsets of values from the first member's (R8.4)."""
        base_value = values[0]
        offset_by_slot = {self.rels[position].index: (value - base_value) & 0xFFFFFFFF
                          for (position, _key), value in zip(members, values)}
        offsets = tuple(offset_by_slot.get(slot, 0) for slot in range(len(REGIONS)))
        if offsets not in self.deltas and len(self.deltas) >= MOST_DELTAS:
            return None
        # (a tuple seen before keeps its index; a new one takes the next, its insertion order)
        return self.deltas.setdefault(offsets, len(self.deltas))

    def merge_literals(self, members, texts):
        """One text for entries that differ only in hex literals, each differing literal the
        first member's value plus its g_ppcDelta entry; None when that cannot be (R8.3 step 3)."""
        split_texts = [(HEX_LITERAL_CONVENTION.split(text), HEX_LITERAL_CONVENTION.findall(text)) for text in texts]
        first_pieces, first_literals = split_texts[0]
        if any(pieces != first_pieces or len(literals) != len(first_literals) for pieces, literals in split_texts):
            return None
        # columns left to right: a column's delta is registered as soon as it is known to be
        # offsettable, and stays registered if a later column then fails
        merged_columns = []
        for column, text_before in zip(zip(*(literals for _pieces, literals in split_texts)), first_pieces):
            merged_column = self._merged_literal_column(members, column, text_before)
            if merged_column is None:
                return None
            merged_columns.append(merged_column)
        return first_pieces[0] + ''.join(column_text + piece
                                         for column_text, piece in zip(merged_columns, first_pieces[1:]))

    def _merged_literal_column(self, members, column, text_before):
        """One literal column (the i-th literal of every text): as it is when all agree; None for
        a 64-bit literal or a switch case label; else the first literal plus its g_ppcDelta entry."""
        if len(set(column)) == 1:
            return column[0]
        if column[0].endswith('ull') or SWITCH_CASE_ENDING.search(text_before):
            return None
        offset_index = self.delta(members, [int(literal.rstrip('ul'), 16) for literal in column])
        if offset_index is None:
            return None     # (no room for another: the entry is chosen by release, or the function not merged)
        return f'({column[0]} + g_ppcDelta[{offset_index}])'

    def merge_calls(self, members, texts):
        """One text for entries that differ in the functions they call too, for a function that programs share: such a call goes
        through the table of the program it works for. None when they differ in more."""
        calls = [CALL.findall(text) for text in texts]
        if not calls[0] or len({len(names) for names in calls}) != 1:
            return None
        blank = [CALL.sub('@(ctx, base);', text) for text in texts]
        merged = blank[0] if len(set(blank)) == 1 else self.merge_literals(members, blank)
        if merged is None or merged.count('@(ctx, base);') != len(calls[0]):
            return None
        for names in zip(*calls):
            if len(set(names)) == 1:
                call = names[0]
            else:
                by_slot = {self.rels[position].index: name for (position, _key), name in zip(members, names)}
                by_release = tuple(by_slot.get(slot) for slot in range(len(REGIONS)))
                call = f'program_calls[g_ppcRelease][{self.calls.setdefault(by_release, len(self.calls))}]'
            merged = merged.replace('@(ctx, base);', f'{call}(ctx, base);', 1)
        return merged

    def select(self, members, texts):
        """One branch per distinct text on g_ppcRelease, the last an else (R8.3 step 4)."""
        branch_texts = list(dict.fromkeys(text for _member, text in zip(members, texts)))
        release_tests = {text: ' || '.join(f'g_ppcRelease == {self.rels[position].index}'
                                           for (position, _key), member_text in zip(members, texts)
                                           if member_text == text)
                         for text in branch_texts}
        final_branch = len(branch_texts) - 1
        branch_lines = []
        for order, text in enumerate(branch_texts):
            if order == final_branch:
                opening = '\telse {' if order else '\t{'
            else:
                opening = f'\t{"else if" if order else "if"} ({release_tests[text]}) {{'
            branch_lines.append('\n'.join([opening, *('\t' + line for line in text.split('\n')), '\t}']))
        return '\n'.join(branch_lines)

    @staticmethod
    def _prologue_declarations(text):
        """The names a prologue declares (R8.3 step 5)."""
        return re.findall(r'\b(?:uint32_t|uint64_t|bool)\s+(\w+)\s*=', text)

    def merge(self, members, bodies, of_programs=False):
        """(labels, entries) of one body valid in every member release, or None (R8.3). of_programs: a function that a disc's programs
        share."""
        if len(bodies) == 1:
            return bodies[0].labels, bodies[0].entries   # (nothing to merge)
        first = bodies[0].entries
        if isinstance(first, blood_lift.LazyEntries) and all(first.same_as(body.entries) for body in bodies[1:]):
            return bodies[0].labels, first   # (the same code: nothing to merge either)
        if len({len(body.entries) for body in bodies}) != 1:
            return None
        labels = frozenset().union(*(body.labels for body in bodies))
        saved_deltas = dict(self.deltas)
        entries, offset_count, selected_count = [], 0, 0
        for position, texts in enumerate(zip(*(body.entries for body in bodies))):
            if len(set(texts)) == 1:
                entries.append(texts[0])
                continue
            merged = self.merge_literals(members, texts)
            if position == 0 and (merged is None or len({tuple(self._prologue_declarations(text))
                                                          for text in texts}) != 1):
                self.deltas = saved_deltas
                return None
            if merged is None and of_programs:
                merged = self.merge_calls(members, texts)
            if merged is not None:
                offset_count += 1
                entries.append(merged)
            else:
                selected_count += 1
                entries.append(self.select(members, texts))
        if selected_count > SELECTION_LIMIT:
            self.deltas = saved_deltas
            return None
        self.stats['delta'] += offset_count
        self.stats['select'] += selected_count
        return labels, entries




    # A function of more instructions than this is compiled without optimization: the
    # optimizer's time grows much faster than a function's size, and Rogue Squadron III has
    # one of 76,000 instructions (300 KB, a table setup that runs once) that kept clang busy
    # for over half an hour on its own. Unoptimized, it takes seconds.
    HUGE_FUNCTION = 16384

    @staticmethod
    def func_text(name, comment, labels, entries):
        """A function definition from its entries; labels are entry indices (R8.6)."""
        return ''.join(Generator.func_pieces(name, comment, labels, entries)[0])

    def programs_calls(self, pieces, start, caller):
        """func_pieces' answer with the third argument in every call of a function that the disc's programs share. caller: whose
        table that is, by its name in the generated code."""
        if not self.of_programs:
            return pieces, start
        third = lambda m: f'{m[1]}(ctx, base, {caller});' if m[1] in self.of_programs else m[0]
        return [CALL.sub(third, piece) if 'fn_' in piece else piece for piece in pieces], start

    @staticmethod
    def func_pieces(name, comment, labels, entries, macro='PPC_GEN_FUNC'):
        """func_text's text in pieces, and where in it the definition begins (after its comment)."""
        text = []
        if comment:
            # (no backslash at the end: it would join the next line, the function's own, to the
            # comment. Names come from the disc's own symbol maps too)
            text.append('// ' + ' '.join(comment.split()).rstrip('\\ ') + '\n')
        # (the optimiser's time grows much faster than the function: compile a huge one plain)
        before = ['#if defined(__clang__)\n#pragma clang optimize off\n#endif\n'] if len(entries) > Generator.HUGE_FUNCTION else []
        text = before + text
        start = sum(map(len, text))
        text.append(f'{macro}({name}) {{\n\tPPC_FUNC_PROLOGUE();\n')
        ready = entries.ready_text(labels) if isinstance(entries, blood_lift.LazyEntries) else None
        label_indices = frozenset(labels)
        # per entry one piece: its label line when it has one, then its text when not empty
        if ready is None:
            ready = ''.join((f'loc_{4 * (index - 1):X}:\n' if index in label_indices else '') + (f'{entry}\n' if entry else '')
                            for index, entry in enumerate(entries))
        # a host setjmp's buffer (_host_setjmp_lines) is jumped back to until the function returns. Declared where it is used, it
        # ends with the braces around it (a branch for one of the programs that share the function, an option's other way) or with
        # a jump back to before it, and the compiler gives its place to something else: so all of them come first, each once
        if 'PPCHostJmpBuf ' in ready:
            text.extend(f'\t{line}\n' for line in dict.fromkeys(HOST_JUMP_BUFFER.findall(ready)))
            ready = HOST_JUMP_BUFFER.sub('', ready)
        text.append(ready)
        text.append('}\n')
        if before:
            text.append('#if defined(__clang__)\n#pragma clang optimize on\n#endif\n')
        return text, start

    @staticmethod
    def cont_text(name, comment, labels, entries, off):
        """cont_pieces' text."""
        return ''.join(Generator.cont_pieces(name, comment, labels, entries, off)[0])

    @staticmethod
    def cont_pieces(name, comment, labels, entries, off):
        """A continuation (runtime/cpu/cpu.cpp Cpu_RunFromReturnPoint): the function's own code,
        entered at the return point off bytes in (right after a call) instead of at its start, as
        a longjmp-like jump goes on there with the LR the function saved. A goto after the
        entry's declarations to that instruction's label; it returns as the function does."""
        labels = set(labels) | {1 + off // 4}
        entries = [entries[0] + f'\n\tgoto loc_{off:X};   // a continuation: from the return point at +{off:X}'] + entries[1:]
        return Generator.func_pieces(name, f'continuation of {comment} at +{off:X}' if comment else '', labels, entries)

    @staticmethod
    def decl(name, ovr, hk=None):
        """The declaration of a function; one the runtime overrides (ovr) or a code mod hooks
        (hk: before names, after names, replace name) gets its body as <name>_impl and <name>
        becomes a wrapper: the before hooks, then the replacement / the runtime's override /
        the recompiled body, then the after hooks."""
        if hk:
            before, after, replace = hk
            body = replace or (f'ovr_{ovr}' if ovr else f'{name}_impl')
            calls = ''.join(f' {f}(ctx, base);' for f in (*before, body, *after))
            return f'PPC_GEN_FUNC({name}_impl); inline PPC_GEN_FUNC({name}) {{{calls} }}\n'
        if ovr:
            return f'PPC_GEN_FUNC({name}_impl); PPC_FORCEINLINE PPC_GEN_FUNC({name}) {{ ovr_{ovr}(ctx, base); }}\n'
        return f'PPC_GEN_FUNC({name});\n'

    def write(self, bodies, outdir, per_file=6000):
        written_paths = set()   # (normalised absolute paths; anything else under outdir is stale)

        def out(rel_path, text):
            file_path = os.path.join(outdir, rel_path)
            write_if_changed(file_path, text)
            written_paths.add(os.path.normcase(os.path.abspath(file_path)))

        # per release position: function key -> its host function; overridden key -> its _impl body
        host_names, body_names = [{} for release in self.rels], [{} for release in self.rels]
        decls, chunk = [], None
        # function name -> index of the declaration that declares it (decls)
        decl_of = {}
        # each CodeFile: written after the loop, once every declaration is known
        pending = []

        def add_decl(text):
            decls.append(text)
            for n in re.findall(r'PPC_(?:GEN|SHARED)_FUNC\((\w+)\)', text):
                decl_of.setdefault(n, len(decls) - 1)

        cutter = Chunker(per_file)

        def add_function(pieces, start):
            chunk.add([*pieces, '\n'], start)

        originals = {}   # REPLACE hook name -> [(release index, the recompiled body it replaces)]
        # continuations (cont_text): [(release index, return point address, function name)]
        conts = []

        def add_conts(name, members, comment, labels, entries, per_release):
            """The continuations of a function's return points that a longjmp-like jump reached
            in a release (Release.return_points): written after the function, in its file."""
            n_insns = len(entries) - 2   # (entries: the prologue, one per instruction, the tail)
            made = set()
            for k, a in members:
                rel = self.rels[k]
                if isinstance(a, tuple):
                    continue   # (a module's function: return points are main.dol's)
                if rel.overrides.get(a) or rel.hooks.get(a):
                    continue   # (the runtime's own or a mod's version: no continuation of it)
                for rp in sorted(getattr(rel, 'return_points', ())):
                    off = rp - a
                    if not (0 < off < 4 * n_insns):
                        continue
                    cname = f'{name}_{rel.region.ns}_rp{off:X}' if per_release else f'{name}_rp{off:X}'
                    if cname not in made:
                        made.add(cname)
                        add_function(*self.programs_calls(*self.cont_pieces(cname, comment, labels, entries, off), f'program_{rel.region.ns}'))
                        add_decl(f'PPC_GEN_FUNC({cname});\n')
                    conts.append((rel.index, rp, cname))

        for name, group_members in self.groups:
            base = FN_BASE.match(name).group(1)
            if chunk is None:
                chunk = CodeFile(base)   # (named after its first function)
                pending.append(chunk)
            members = sorted(group_members.items())
            bs = [bodies[position][key] for position, key in members]
            # what wraps the function in each release: runtime override, code mod hooks
            wrapping_ways = []
            for member_position, member_address in members:
                member_release = self.rels[member_position]
                member_wrapping = (member_release.hooks.get(member_address),
                                   member_release.overrides.get(member_address))
                if member_wrapping not in wrapping_ways:
                    wrapping_ways.append(member_wrapping)
            shared_wrapping = wrapping_ways[0] if len(wrapping_ways) == 1 else None
            merged = None
            if shared_wrapping is not None and (merged := self.merge(members, bs, name in self.of_programs)) is not None:
                hk, ovr = shared_wrapping
                if name in self.of_programs:
                    # (its third parameter instead of the program's state: SHARED_FUNCTIONS)
                    own = lambda e: RELEASE_DELTA.sub(lambda m: f'own[{int(m[1]) + 1}]', e).replace('g_ppcRelease', 'own[0]') if 'g_ppc' in e else e
                    merged = merged[0], [own(e) for e in merged[1]]
                    add_function(*self.programs_calls(*self.func_pieces(name + ('_impl' if ovr else ''), bs[0].name, *merged,
                                                                        macro='PPC_SHARED_FUNC'), 'own'))
                    add_decl(self.decl(name, ovr).replace('PPC_GEN_FUNC', 'PPC_SHARED_FUNC'))
                else:
                    add_function(*self.programs_calls(*self.func_pieces(name + ('_impl' if ovr or hk else ''), bs[0].name, *merged),
                                                      f'program_{self.rels[members[0][0]].region.ns}'))
                    add_decl(self.decl(name, ovr, hk))
                add_conts(name, members, bs[0].name, *merged, per_release=False)
                for k, a in members:
                    host_names[k][a] = name
                    if ovr:
                        body_names[k][a] = name + '_impl'
                    if hk and hk[2]:
                        originals.setdefault(hk[2], []).append((self.rels[k].index, name + '_impl'))
                self.stats['single' if len(members) == 1 else 'shared'] += 1
            else:
                dispatch_cases = []
                for (k, a), b in zip(members, bs):
                    rel = self.rels[k]
                    own, ovr, hk = f'{name}_{rel.region.ns}', rel.overrides.get(a), rel.hooks.get(a)
                    add_function(*self.programs_calls(*self.func_pieces(own + ('_impl' if ovr or hk else ''), b.name, b.labels, b.entries),
                                                      f'program_{rel.region.ns}'))
                    add_decl(self.decl(own, ovr, hk))
                    add_conts(name, [(k, a)], b.name, b.labels, b.entries, per_release=True)
                    host_names[k][a] = own
                    if ovr:
                        body_names[k][a] = own + '_impl'
                    if hk and hk[2]:
                        originals.setdefault(hk[2], []).append((rel.index, own + '_impl'))
                    dispatch_cases.append(f'\tif ({"own[0]" if name in self.of_programs else "g_ppcRelease"} == {rel.index}u) '
                                          f'{{ {own}(ctx, base); return; }}\n')
                macro = 'PPC_SHARED_FUNC' if name in self.of_programs else 'PPC_GEN_FUNC'
                add_function([f'{macro}({name}) {{\n' + ''.join(dispatch_cases) + '}\n'], 0)
                add_decl(f'{macro}({name});\n')
                self.stats['per release'] += 1
            entry_size = len(merged[1]) if merged is not None else len(members) * len(bs[0].entries)
            if cutter.add(base, entry_size):
                chunk = None
        files = [code.name for code in pending]
        ids = ', '.join(f'{release.region.game_id} ({release.region.name})' for release in self.rels)
        hdr = ['#pragma once\n', f'// Generated by tools/recomp.py for {ids}; do not edit\n',
               '#include "ppc_context.h"\n']
        # the runtime's overrides (PPC_HOST_OVERRIDE: a call through the pointer
        # ppc_regions.cpp keeps, which the program fills in when it loads the library)
        # (GameStackJump in every game: FuncGen.is_code_jump finds the SDK's Run() in all;
        # GameStackSwitch for the task switches FuncGen.switch_kind finds)
        override_names = sorted({n for r in self.rels for n in r.overrides.values()} | {'GameStackJump', 'GameStackSwitch'})
        # code mods' hooks (their own files, compiled in below; runtime/cpu/recomp_hooks.h)
        hook_names = sorted({n for r in self.rels for hk in r.hooks.values()
                             for n in (*hk[0], *hk[1], *([hk[2]] if hk[2] else []))})
        ovr_decl = {n: f'PPC_HOST_OVERRIDE(ovr_{n});\n' for n in override_names}
        hook_decl = {n: f'extern "C" void {n}(PPCContext& ctx, uint8_t* base);\n' for n in hook_names}
        hook_re = re.compile(r'\b(' + '|'.join(map(re.escape, hook_names)) + r')\b') if hook_names else None

        def externals(ovrs, hooks):
            """The overrides and code-mod hooks a file's text calls, as declarations. Each file
            declares only its own, like its functions: when the set of overrides changes (an SDK
            finder fix drops a wrong match, the runtime gains one), only the files that call the
            ones that changed compile again. They were all in ppc_recomp_base.h, which every
            file includes, so any such change recompiled every file (v0.1.34: Naruto 2, one
            function changed, 57 of 58 files compiled)."""
            return (''.join(ovr_decl[n] for n in sorted(ovrs & ovr_decl.keys()))
                    + ''.join(hook_decl[n] for n in sorted(hooks)))

        # ppc_recomp_base.h: what every file needs (the context), no game functions, overrides
        # or hooks, so it stays the same when they change
        if self.of_programs:
            hdr.append(SHARED_FUNCTIONS + f'namespace {NS} {{\n'
                       + ''.join(f'extern const uint32_t program_{release.region.ns}[];\n' for release in self.rels) + PROGRAM_CALLS + '}\n')
        out('ppc_recomp_base.h', ''.join(hdr))
        # ppc_recomp.h: every function, override and hook, for the few files that use them all
        # (dispatch tables, ppc_regions.cpp)
        out('ppc_recomp.h', f'#pragma once\n// Generated by tools/recomp.py: every recompiled function of {ids}\n'
            f'#include "ppc_recomp_base.h"\n\n' + ''.join(ovr_decl[n] for n in override_names)
            + ''.join(hook_decl[n] for n in hook_names)
            + f'\nnamespace {NS} {{\n' + ''.join(decls) + f'}}   // namespace {NS}\n')
        # each code file declares only the functions it defines or calls, and the overrides and
        # hooks those use: adding or removing one then recompiles just the files that use it,
        # not every file (and no file parses the whole list)
        def write_code(code):
            used = sorted({decl_of[n] for n in code.called if n in decl_of})
            body = ''.join(decls[i] for i in used)
            hooks = set()
            if hook_re:
                hooks.update(hook_re.findall(body), *map(hook_re.findall, code.pieces))
            out(code.name, [
                '#include "ppc_recomp_base.h"\n\n', externals(code.overrides | overrides_called(body), hooks),
                f'\nnamespace {NS} {{\n\n', body, '\n', *code.pieces, f'}}   // namespace {NS}\n'])

        cost = {code.name: code.cost() for code in pending}
        with ThreadPoolExecutor(WRITERS) as writers:
            # (of two files of one name the last stays, as when they are written one after another)
            list(writers.map(write_code, {code.name: code for code in pending}.values()))

        # slowest files first: the build starts them early, so the last minutes aren't one
        # big file compiling alone (ninja starts files in about the order they are listed)
        srcs = ['ppc_regions.cpp'] + sorted(files, key=lambda n: -cost[n])
        # a REPLACE hook's <name>_original: the recompiled function it replaces, in the
        # release being played
        if originals:
            o = ['// Generated by tools/recomp.py: the game\'s own functions for the code mods\' '
                 'RECOMP_CALL_ORIGINAL\n#include "ppc_recomp.h"\n\n']
            for n, rels in sorted(originals.items()):
                cases = ''.join(f'\tcase {i}: {NS}::{impl}(ctx, base); return;\n' for i, impl in rels)
                o.append(f'extern "C" void {n}_original(PPCContext& ctx, uint8_t* base)\n{{\n'
                         f'\tswitch (g_ppcRelease) {{\n{cases}\tdefault: return;\n\t}}\n}}\n\n')
            out('mod_originals.cpp', ''.join(o))
            srcs.append('mod_originals.cpp')
        # the hook files themselves, copied in (the build doesn't read the mods folder)
        seen = set()
        for r in self.rels:
            for mod, path in r.hook_files:
                key = (mod, os.path.basename(path))
                if key in seen:
                    continue
                seen.add(key)
                cname = ''.join(c if c.isalnum() else '_' for c in f'{mod}__{os.path.basename(path)}')
                rel_path = f'mod_hooks/{cname[:-4] if cname.endswith("_cpp") else cname}.cpp'
                out(rel_path, f'// Copied from the code mod "{mod}" by tools/recomp.py\n#line 1 "{path}"\n'.replace('\\', '/')
                    + open(path, encoding='utf-8', errors='replace').read())
                srcs.append(rel_path)
        for k, release in enumerate(self.rels):
            srcs.append(f'{release.region.ns}/ppc_func_mapping.cpp')
            self.write_release(release, host_names[k], body_names[k], out)
        # The library's own parts (runtime/cpu/game_dll_support.cpp hands them to the program
        # when it loads the library): this game's releases, and the runtime's overrides the
        # code calls, each a pointer the program fills in by name. g_ppcRelease and g_ppcDelta
        # say which release runs (set by the program, runtime/region.cpp).
        reg = [f'// Generated by tools/recomp.py for {ids}; do not edit\n#include "ppc_context.h"\n\n',
               f'static_assert({len(self.deltas)} <= PPC_MAX_DELTAS, "more release offsets than g_ppcDelta holds");\n\n']
        reg += [f'namespace {release.region.ns} {{ extern const PPCRegionCode Code; }}\n' for release in self.rels]
        reg.append('\nextern "C" const PPCRegionCode* const g_ppcGameCodes[] = {\n'
                   + ''.join(f'\t&{release.region.ns}::Code,\n' for release in self.rels) + '\tnullptr\n};\n\n')
        reg += [f'extern "C" PPCFunc g_ppcOvr_ovr_{override_name} = nullptr;\n' for override_name in override_names]
        reg.append('extern "C" const PPCHostOverride g_ppcHostOverrides[] = {\n')
        reg += [f'\t{{ "ovr_{n}", &g_ppcOvr_ovr_{n} }},\n' for n in override_names]
        reg.append('\t{ nullptr, nullptr }\n};\n')
        if self.of_programs:
            table = {release.index: f'{release.region.ns}::ProgramCalls' for release in self.rels}
            reg.append('\n' + ''.join(f'namespace {release.region.ns} {{ extern const PPCFunc ProgramCalls[]; }}\n' for release in self.rels)
                       + f'namespace {NS} {{\n{PROGRAM_CALLS}const PPCFunc* const program_calls[] = {{ '
                       + ', '.join(table.get(slot, 'nullptr') for slot in range(len(REGIONS))) + ' };\n}\n')
        out('ppc_regions.cpp', ''.join(reg))

        # the continuations (add_conts), for the program: RecompGame_Continuations
        if conts:
            c = ['// Generated by tools/recomp.py: the continuations of return points longjmp-like jumps\n'
                 '// reach (runtime/cpu/cpu.cpp Cpu_RunFromReturnPoint)\n#include "ppc_recomp.h"\n\n',
                 'static const PPCContinuation kConts[] = {\n']
            c += [f'\t{{ {i}, {rp}u, &{NS}::{n} }},\n' for i, rp, n in sorted(conts)]
            c.append('\t{ 0, 0, nullptr }\n};\n\n#ifdef _WIN32\nextern "C" __declspec(dllexport) const PPCContinuation* '
                     'RecompGame_Continuations()\n#else\nextern "C" __attribute__((visibility("default"))) const '
                     'PPCContinuation* RecompGame_Continuations()\n#endif\n{\n\treturn kConts;\n}\n')
            out('ppc_continuations.cpp', ''.join(c))
            srcs.append('ppc_continuations.cpp')
            print(f'{len(conts)} continuations of return points')
        # the files to compile, heaviest first (tools/build_game_dll.py starts those first)
        out('sources.txt', ''.join(f'{n}\n' for n in srcs))

        def normalised_absolute_path(path):
            # (the form out() records the written paths in)
            return os.path.normcase(os.path.abspath(path))

        outdir_normalised = normalised_absolute_path(outdir)
        # (icon/: the program's icon, tools/game_icon.py writes it, build_generated.py runs it)
        # (dsp/: the recompiled DSP microcode, tools/build_generated.py dsp_microcode writes it after
        # this; sweeping it made every build rewrite it, so build_game_code --check always counted
        # its files as changed)
        keep = tuple(os.path.normcase(os.path.abspath(os.path.join(outdir, name))) for name in ('icon', 'dsp'))
        # (game_addrs.inc: tools/game_addrs.py's table of this build, written before this)
        keep_files = {normalised_absolute_path(os.path.join(outdir, 'game_addrs.inc'))}
        folders_deepest_first = [(folder_visited, names_of_files) for folder_visited, _subfolders, names_of_files
                                 in os.walk(outdir, topdown=False)]
        # stale files, then folders left empty, deepest first; outdir itself always stays
        for d, file_names in folders_deepest_first:
            if os.path.normcase(os.path.abspath(d)).startswith(keep):
                continue
            file_paths = (os.path.join(d, file_name) for file_name in file_names)
            for stale_file in [path for path in file_paths if normalised_absolute_path(path) not in written_paths
                               and normalised_absolute_path(path) not in keep_files]:
                os.remove(stale_file)
            if not os.listdir(d) and normalised_absolute_path(d) != outdir_normalised:
                os.rmdir(d)
        return files

    def write_release(self, release, host_names, body_names, out):
        """Tells the runtime everything it needs about one release: its Code object with every
        array that object points at, and the SYM_ macros of its named functions (section 9)."""
        namespace = release.region.ns
        arrays = []

        # (a function that the disc's programs share, as the runtime calls one: with this program's table)
        calls = [names[release.index] for names in self.calls]
        here = {name for names in (host_names.values(), body_names.values(), filter(None, calls)) for name in names
                if SHARED_NAME.sub('', name) in self.of_programs}
        if here:
            arrays.append(''.join(f'static PPC_GEN_FUNC({name}_here) {{ {name}(ctx, base, program_{namespace}); }}\n' for name in sorted(here)) + '\n')
            host_names, body_names = ({key: f'{name}_here' if name in here else name for key, name in names.items()}
                                      for names in (host_names, body_names))

        def mapping(variable, pairs):
            arrays.append(f'static const PPCFuncMapping {variable}[] = {{\n'
                          + ''.join(f'\t{{ 0x{guest:08X}u, {host} }},\n' for guest, host in pairs)
                          + '\t{ 0, nullptr }\n};\n\n')

        def values(declaration, items, placeholder):
            arrays.append(f'static const {declaration}[] = {{ {", ".join(items) or placeholder} }};\n\n')

        mapping('FuncMappings', [(entry['start'], host_names[entry['start']]) for entry in release.funcs])
        values('PPCFunc Originals', [body_names.get(address, 'nullptr') if address else 'nullptr'
                                     for _name, _kind, address in release.addrs], 'nullptr')
        # the address names and values let the runtime line this game's addresses up with
        # every other game's (runtime/region.cpp): the exe's address list is their union
        values('char* const AddrNames', [c_str(name) for name, _kind, _address in release.addrs], 'nullptr')
        values('uint32_t Addrs', [f'0x{address:08X}u' for _name, _kind, address in release.addrs], '0')
        values('uint32_t Deltas', [f'0x{offsets[release.index]:08X}u' for offsets in self.deltas], '0')
        home_menu = '0, 0, 0'
        home_menu_info = release.rso
        if home_menu_info is not None:
            begin = home_menu_info['text']
            home_menu = (f'0x{begin:08X}u, 0x{begin + home_menu_info["size"]:08X}u, '
                         f'0x{home_menu_info["hash"]:016X}ull')
        modules, relocatable = self._module_tables(release, host_names, mapping, arrays)
        # how the staged main.dol (code mods, baked Gecko codes) differs from the installed
        # one: the program applies these bytes when it loads main.dol (runtime/kernel/boot.cpp)
        patches = 'nullptr, 0, 0'
        if release.dol_patch:
            data, entries, position = bytearray(), [], 0
            for offset, chunk in release.dol_patch:
                entries.append(f'\t{{ 0x{offset:X}u, {len(chunk)}u, DolPatchData + {position} }},\n')
                data += chunk
                position += len(chunk)
            arrays.append(self._byte_array('DolPatchData', data))
            arrays.append('static const PPCDolPatch DolPatches[] = {\n' + ''.join(entries) + '};\n\n')
            patches = f'DolPatches, {len(entries)}u, {release.dol_size}u'
        # the game's options (tools/stage.py load_options): what the settings show, the codes
        # the program's code engine runs while one is on, and main.dol's data it puts back
        # when one is turned off (runtime/gecko/gecko.cpp)
        options = self._option_tables(release, arrays)
        caves = self._cave_words(release, arrays)
        # the versions the launcher offers (options.json "presets"): name, what it is, and the
        # options it turns on (indices into Options, comma-separated; the rest go off)
        presets = 'nullptr, 0'
        if release.presets:
            rows = [f'\t{{ {c_str(preset.get("id", ""))}, {c_str(preset.get("name", ""))}, '
                    f'{c_str(preset.get("about", ""))}, {c_str(",".join(str(index) for index in preset.get("options", [])))} }},\n'
                    for preset in release.presets]
            arrays.append('static const PPCGamePreset Presets[] = {\n' + ''.join(rows) + '};\n\n')
            presets = f'Presets, {len(rows)}'
        builtin = self._builtin_code_list(release, arrays)
        # the functions' names (the recipe's symbols), for crash and hang reports (PPCFuncName)
        names_table = []
        function_names = func_names(names_table, 'FuncNames', release.funcs)
        arrays += names_table
        # the patch sites this build checks (tools/patch_sites.py), so the program only tells
        # the player about others
        patch_sites = c_str(release.patch_text) if release.patch_text else 'nullptr'
        code = ',\n\t'.join((
            f'{c_str(release.region.game_id)}, {release.index}', 'FuncMappings', 'Originals',
            f'{len(release.addrs)}, AddrNames, Addrs', f'Deltas, {len(self.deltas)}', home_menu, modules,
            patches, f'"{release.code_mods}"', options, caves, presets, relocatable, builtin, patch_sites,
            function_names))
        out(f'{namespace}/ppc_func_mapping.cpp',
            f'// Generated by tools/recomp.py; holds the translated functions for release '
            f'{release.region.game_id} ({release.region.name})\n#include "../ppc_recomp.h"\n\nnamespace {namespace} {{\nusing namespace {NS};\n\n'
            + ''.join(arrays) + f'extern const PPCRegionCode Code = {{\n\t{code}\n}};\n}}   // namespace {namespace}\n'
            + ('' if not self.of_programs else f'\nnamespace {namespace} {{\nusing namespace {NS};\nextern const PPCFunc ProgramCalls[] = {{ '
               + ''.join(f'{name}_here, ' if name in here else f'{name or "nullptr"}, ' for name in calls)
               + f'nullptr }};\n}}\n\nnamespace {NS} {{\nextern const uint32_t program_{namespace}[] = {{ {release.index}u, '
               + ', '.join(f'0x{offsets[release.index]:08X}u' for offsets in self.deltas) + ' };\n}\n'))
        out(f'{namespace}/ppc_symbols.h', self._symbols_header(release))

    @staticmethod
    def _byte_array(variable, data):
        rows = [', '.join(f'0x{byte:02X}' for byte in data[offset:offset + 16]) for offset in range(0, len(data), 16)]
        return f'static const uint8_t {variable}[] = {{\n\t' + ',\n\t'.join(rows or ['0']) + '\n};\n\n'

    def _module_tables(self, release, host_names, mapping, arrays):
        """The Modules and RelModules initialisers (section 9 module tables)."""
        taking_turns, relocatable = [], []
        for module in release.mods:
            mapping(f'Module_{module.cname}', [(entry['start'], host_names[(module.idx, entry['start'])])
                                               for entry in module.funcs])
            names_table = []
            names = func_names(names_table, f'Names_{module.cname}', module.funcs)
            arrays.extend(names_table)
            begin = module.info['text']
            if isinstance(module, RelModuleUnit):
                masked_addresses = module.info.get('masked') or []
                masked_word_indices = [
                    ((int(address, 16) if isinstance(address, str) else address) - module.canon_lo) // 4
                    for address in masked_addresses]
                arrays.append(f'static const uint32_t Masked_{module.cname}[] = {{ '
                              + ''.join(f'{index}u, ' for index in masked_word_indices) + '0 };\n\n')
                relocatable.append(
                    f'\t{{ {c_str(module.name)}, 0x{module.info["module"]:X}u, {module.reloc_k}u, '
                    f'0x{module.canon_lo:08X}u, 0x{module.canon_hi:08X}u, 0x{module.info["masked_hash"]:016X}ull, '
                    f'Masked_{module.cname}, {len(masked_word_indices)}u, Module_{module.cname}, {names} }},\n')
            else:
                taking_turns.append(
                    f'\t{{ {c_str(module.name)}, 0x{begin:08X}u, 0x{begin + module.info["size"]:08X}u, '
                    f'0x{module.info["hash"]:016X}ull, Module_{module.cname}, {names} }},\n')
        tables = []
        for variable, kind, rows in (('Modules', 'PPCModuleCode', taking_turns),
                                     ('RelModules', 'PPCRelModule', relocatable)):
            if rows:
                arrays.append(f'static const {kind} {variable}[] = {{\n' + ''.join(rows) + '};\n\n')
                tables.append(f'{variable}, {len(rows)}')
            else:
                tables.append('nullptr, 0')
        return tables[0], tables[1]

    def _option_tables(self, release, arrays):
        """The Options initialiser with each option's restores (section 9)."""
        if not release.options:
            return 'nullptr, 0'
        rows = []
        for number, option in enumerate(release.options):
            restores = [restore for restore in release.restores if restore.get('option') == number]
            restore_table = 'nullptr, 0'
            if restores:
                data, entries = bytearray(), []
                for restore in restores:
                    chunk = bytes.fromhex(restore['bytes'])
                    address = restore['addr']
                    address = int(address, 16) if isinstance(address, str) else address
                    entries.append(f'\t{{ 0x{address:08X}u, {len(chunk)}u, OptionData{number} + {len(data)} }},\n')
                    data += chunk
                arrays.append(self._byte_array(f'OptionData{number}', data))
                arrays.append(f'static const PPCOptionRestore OptionRestores{number}[] = {{\n' + ''.join(entries) + '};\n\n')
                restore_table = f'OptionRestores{number}, {len(entries)}'
            texts = ', '.join(c_str(str(option.get(field) or '')) for field in
                              ('id', 'name', 'group', 'about', 'credit', 'setting'))
            default_on = 'true' if option.get('default') else 'false'
            rows.append(f'\t{{ {texts}, {default_on}, {c_str(str(option.get("codes") or ""))}, {restore_table} }},\n')
        arrays.append('static const PPCGameOption Options[] = {\n' + ''.join(rows) + '};\n\n')
        return f'Options, {len(rows)}'

    def _cave_words(self, release, arrays):
        """The words of the inserted codes whose caves sit in the code handler's area (R9.2)."""
        # the inserted (C2) codes' words at their cave addresses: some read data from their own
        # PowerPC ("bl" to a "blrl" just before it), so the program puts them in memory there
        # (only those in the code handler's area: a code list built into main.dol is in memory
        # already, where its codes run from). Those compiled into code modules from a player's
        # code file have their caves after main.dol's in the same area (tools/gecko.py
        # Result.module_caves).
        words = {}
        units = [release] + [module for module in release.mods if isinstance(module, RelModuleUnit)]
        for unit in units:
            for codes in (getattr(unit, 'inserts', None) or {}).values():
                for cave, code_words, _code_name, _guard in codes:
                    if cave < 0x80003000:
                        words.update({cave + 4 * position: word for position, word in enumerate(code_words)})
        if not words:
            return 'nullptr, 0, 0'
        first, last = min(words), max(words)
        cells = [f'0x{words.get(address, 0):08X}u' for address in range(first, last + 4, 4)]
        arrays.append('static const uint32_t CaveWords[] = {\n\t' + ',\n\t'.join(cells) + '\n};\n\n')
        return f'CaveWords, 0x{first:08X}u, {len(cells)}u'

    def _builtin_code_list(self, release, arrays):
        """The disc's own Gecko code list as .gct bytes, or the RCGL bundle of its lists."""
        # the disc's own Gecko code list (a modded disc's main.dol, tools/stage.py): the
        # program's code engine runs its data writes and ifs every frame (its code writes are
        # compiled in)
        staged = release.staged_info()
        data = None
        # a launcher's lists (tools/stage.py launcher_codes): "RCGL", then per list its address
        # (big-endian) and size, then its .gct (runtime/gecko/gecko.cpp)
        if staged.get('builtin_lists'):
            data = bytearray(b'RCGL')
            for entry in staged['builtin_lists']:
                address = entry['addr']
                address = int(address, 16) if isinstance(address, str) else address
                chunk = bytes.fromhex(entry['gct'])
                data += struct.pack('>II', address, len(chunk)) + chunk
        elif staged.get('builtin_gct'):
            data = bytes.fromhex(staged['builtin_gct'])
        if not data:
            return 'nullptr, 0'
        arrays.append(self._byte_array('BuiltinGct', data))
        return f'BuiltinGct, {len(data)}u'

    @staticmethod
    def _symbols_header(release):
        """#define SYM_<identifier> per named function (R9.3)."""
        symbol_names = ((entry.get('name') or entry.get('sym'), entry) for entry in release.funcs)
        first_start_by_identifier = {}
        for identifier, entry in ((release_symbol_identifier(symbol_name), entry)
                                  for symbol_name, entry in symbol_names if symbol_name):
            first_start_by_identifier.setdefault(identifier, entry['start'])
        return '#pragma once\n' + ''.join(f'#define SYM_{identifier} 0x{start:08X}\n'
                                          for identifier, start in first_start_by_identifier.items())




def _run_summary_line(generator, source_file_count, shared_copies):
    """What a finished run reports (R2.1.5): the releases, the files, how the functions were
    shared, the offset and selected instructions, and the module copies shared."""
    counts = generator.stats
    release_ids = ', '.join(release.region.game_id for release in generator.rels)
    parts = (f'{release_ids}: {source_file_count} source files',
             'functions ' + ', '.join(f'{kind} {counts[kind]}' for kind in ('shared', 'per release', 'single')),
             f'{counts["delta"]} instructions use release offsets ({len(generator.deltas)} distinct), '
             f'{counts["select"]} picked per release',
             f'{shared_copies} module function copies shared')
    return '; '.join(parts)


def main():
    """Generates the recompiled code of the releases named on the command line (R8.10)."""
    requested_ids = frozenset(sys.argv[1:])
    if not requested_ids:
        print(__doc__, file=sys.stderr)
        sys.exit(2)
    # every ID is checked (an unknown one stops the run there) before any work starts
    list(map(by_id, sorted(requested_ids)))
    generator = Generator([Release(region) for region in REGIONS if region.game_id in requested_ids])
    generator.pair()   # (the workers need each release's names)
    release_count = len(generator.rels)
    if release_count == 1:
        bodies = [generator.rels[0].bodies()]   # (one release: no second process to hand its text back)
    else:
        with process_pool(release_count) as workers:
            bodies = workers.map(per_release_worker,
                                 [(release.region.game_id, release.names) for release in generator.rels])
    shared_copies = generator.share_modules(bodies) if release_count > 1 else 0
    files = generator.write(bodies, os.path.join(WORK, 'generated', GAME))   # one folder per game (recipes.WORK)
    print(_run_summary_line(generator, len(files), shared_copies), file=sys.stderr)


if __name__ == '__main__':
    main()
