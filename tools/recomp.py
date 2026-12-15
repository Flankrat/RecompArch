"""Static recompiler: PPC (Gekko/Broadway) DOL -> C++, every release in one run.

  python tools/recomp.py GAMEID...   (tools/build_generated.py runs it with the releases here)

Every guest function becomes void fn_XXXXXXXX(PPCContext& ctx, uint8_t* base) in namespace
ppc in generated/. The releases (USA RENE8P, Europe RENP8P, Japan RENJ8P) share one body per
function they have in common (see Generator); each release has its dispatch table in
generated/<ns>/ppc_func_mapping.cpp. If the runtime overrides a function with
PPC_OVERRIDE(NAME) (NAME from recipes/<console>/<game>/game_addrs.inc; the list is in out/<id>/overrides.txt),
the body is emitted as fn_XXXXXXXX_impl, which the runtime calls as PPC_ORIGINAL(NAME), and
fn_XXXXXXXX forwards to the runtime's ovr_NAME.
"""
import copy
import hashlib
import json
import os
import re
import struct
import sys
from collections import namedtuple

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

MMIO_SAFE_BASES = (1, 2, 13)   # r1 stack, r2/r13 small data: never MMIO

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

SPR_LR, SPR_CTR, SPR_XER = 8, 9, 1
GQR0 = 912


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
    info = {}
    for f in funcs:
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
        info[f['start']] = (push, pop, tails)
    unwinders = {s for s, (push, pop, _) in info.items() if pop and not push}
    grew = True
    while grew:
        grew = False
        for s, (push, _, tails) in info.items():
            if s not in unwinders and not push and tails & unwinders:
                unwinders.add(s)
                grew = True
    return unwinders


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
    v &= 0xFFFFFFFF
    return v - (1 << 32) if v & 0x80000000 else v


def mask32(mb, me):
    if mb <= me:
        m = ((0xFFFFFFFF >> mb) & (0xFFFFFFFF << (31 - me))) & 0xFFFFFFFF
    else:
        m = (((0xFFFFFFFF >> mb) | (0xFFFFFFFF << (31 - me))) & 0xFFFFFFFF)
    return m


# A function's code in one release: entries[0] counts the call, entries[1..n] are the
# instructions, entries[n + 1] the tail call into the next function (or empty); labels
# are the entry indices that have a label before them.
Body = namedtuple('Body', 'name labels entries')


class FuncGen:
    def __init__(self, rc, f):
        self.rc = rc
        self.dol = rc.dol
        # set FPSCR FPRF after float results (Release.fprf; a module unit has its release's)
        self.fprf = rc.fprf if hasattr(rc, 'fprf') else rc.rel.fprf
        # FPSCR ZX on a division by zero (Release.div_zero) and the PowerPC's NaN results
        # (Release.accurate_nans); only the few games Dolphin's settings name get them
        src = rc if hasattr(rc, 'fprf') else rc.rel
        self.div_zero = getattr(src, 'div_zero', False)
        self.accurate_nans = getattr(src, 'accurate_nans', False)
        # translate data addresses through the game's page table (Release.mmu, needs_mmu)
        self.mmu = rc.mmu if hasattr(rc, 'mmu') else rc.rel.mmu
        # skip dcbz into low MEM1 (Release.low_dcbz, low_dcbz_hack)
        self.low_dcbz = rc.low_dcbz if hasattr(rc, 'low_dcbz') else getattr(rc.rel, 'low_dcbz', False)
        self.f = f
        self.start = f['start']
        self.end = f['end']
        self.jt = {int(k): v for k, v in f.get('jt', {}).items()}
        self.out = []
        self.labels = set()
        self.calls = set()
        self.save_rets = []   # return points of this function's calls to OSSaveContext (gen)
        # Gecko C2 codes hooking an instruction of this function: {address: [(cave, words,
        # name, guard), ...]} (Release.inserts). Their PowerPC is recompiled in place of that
        # instruction; their own branch targets are labels gk_<cave address> inside that
        # instruction's code.
        self.ins = {a: v for a, v in getattr(rc, 'inserts', {}).items() if self.start <= a < self.end}
        self.caves = [(c, c + 4 * len(ws)) for v in self.ins.values() for c, ws, *_ in v]
        self.cave_words = {c + 4 * k: w for v in self.ins.values() for c, ws, *_ in v for k, w in enumerate(ws)}
        self.cave_labels = set()
        self.cave_returns = set()   # return points of calls inside a code (bl to its own routine)
        # return points of the function's calls to routines of its own (gen: a bl into itself,
        # or LR set to an address in it before a branch), where its blr goes back to
        self.local_rets = set()
        # game options' writes into this function: {address: [(new word, option), ...]}
        # (Release.switched), compiled both ways
        self.sw = {a: v for a, v in getattr(rc, 'switched', {}).items() if self.start <= a < self.end}
        # instructions the game patches while playing (tools/patch_sites.py): checked at run
        # time. Not one the linker fills in (its value in memory isn't the built one).
        self.ps = {a for a in getattr(rc, 'patch_sites', ()) if self.start <= a < self.end
                   and a not in (getattr(rc, 'dyn', None) or {}) and a not in self.ins}

    def inside(self, t):
        return self.start <= t < self.end

    def in_cave(self, t):
        return any(s <= t < e for s, e in self.caves)

    def same_cave(self, a, b):
        return any(s <= a < e and s <= b < e for s, e in self.caves)

    def cave_ctr_target(self, a):
        """The constant a Gecko code's bctr at a jumps to, when the three words before it are
        lis rX,hi / ori rX,rX,lo / mtctr rX (how the codes reach a game address); else None."""
        if not self.in_cave(a):
            return None
        w = [self.cave_words.get(a - 4 * k) for k in (3, 2, 1)]
        if None in w:
            return None
        lis, ori, mtctr = w
        rx = (mtctr >> 21) & 31
        if mtctr != (0x7C0903A6 | rx << 21):
            return None
        if lis >> 16 != (0x3C00 | rx << 5) or ori >> 16 != (0x6000 | rx << 5 | rx):
            return None
        return self.translate(((lis & 0xFFFF) << 16) | (ori & 0xFFFF))

    def translate(self, t):
        """A game address used by a Gecko code's PowerPC, as the recompiled code knows it
        (a module where the code list expects it: its stand-in address)."""
        tr = getattr(self.rc, 'translate', None)
        return tr(t) if tr else t

    def emit(self, s):
        self.out.append('\t' + s)

    # ---------------------------------------------------------------- helpers
    def r(self, n):
        return f'ctx.r[{n}]'

    def ra0(self, n):
        return '0' if n == 0 else f'ctx.r[{n}]'

    def fr(self, n):
        return f'ctx.f[{n}].f64'

    def ps1(self, n):
        return f'ctx.f[{n}].ps1'

    def xa(self, ea_expr, write):
        """The address a data access uses: through the game's page table for the paging games
        (needs_mmu: ppc_mmu_ea), as it is otherwise. Only the access is translated: an update
        form's base register still gets the virtual address."""
        return f'ppc_mmu_ea(ctx, base, {ea_expr}, {1 if write else 0})' if self.mmu else ea_expr

    def mem(self, fn, ea_expr, write, val=None):
        """A float or 64-bit access (fn: ldf32, ld64, stf32, st64, st32): a paging game's
        through the runtime's ppc_mmu_ helpers, which split one over a page end (ld above)."""
        args = f'{ea_expr}' + (f', {val}' if val is not None else '')
        if self.mmu:
            return f'ppc_mmu_{fn}(ctx, base, {args})'
        return f'{fn}(base, {args})'

    def psq(self, kind):
        """psq_l / psq_st: a paging game's split a pair over a page end (ppc_mmu_psq_*)."""
        return f'ppc_mmu_psq_{kind}' if self.mmu else f'ppc_psq_{kind}'

    def xa_psq(self, ea_expr, write):
        # (ppc_mmu_psq_* translate the address themselves)
        return ea_expr if self.mmu else self.xa(ea_expr, write)

    def ld(self, size, ea_expr, base_reg, signed=False):
        safe = base_reg in MMIO_SAFE_BASES
        fn = {1: 'ld8', 2: 'ld16', 4: 'ld32'}[size]
        if safe:
            e = f'{fn}n(base, {ea_expr})'    # (r1/r2/r13: stack and small data, in MEM1)
        elif self.mmu and size > 1:
            # a paging game's: one over a page end in translated memory is split
            # (runtime/cpu/ppc_context.h ppc_mmu_split)
            e = f'ppc_mmu_{fn}(ctx, base, {ea_expr})'
        else:
            e = f'{fn}(base, {self.xa(ea_expr, False)})'
        if signed and size == 2:
            e = f'(uint32_t)(int32_t)(int16_t){e}'
        return e

    def st(self, size, ea_expr, val, base_reg):
        safe = base_reg in MMIO_SAFE_BASES
        fn = {1: 'st8', 2: 'st16', 4: 'st32'}[size]
        if safe:
            fn = fn + 'n'
        elif self.mmu and size > 1:
            return f'ppc_mmu_{fn}(ctx, base, {ea_expr}, {val});'   # (see ld)
        else:
            ea_expr = self.xa(ea_expr, True)
        return f'{fn}(base, {ea_expr}, {val});'

    # ---------------------------------------------------------------- hardware registers
    def plain_at(self, p):
        """The instruction at p is the game's own, the same every time it runs: not a Gecko
        code's (inserted, a cave), not one a game option or patch writes over, not a word the
        linker fills in (dyn)."""
        return (self.inside(p) and p not in self.ins and p not in self.sw and p not in self.ps
                and not self.in_cave(p) and p not in (getattr(self.rc, 'dyn', None) or {}))

    def successors(self, p, w):
        """Where control goes after the instruction w at p inside this function (hw_consts):
        the next one, and a branch's target or a jump table's (self.jt); a call comes back."""
        op, nxt = w >> 26, p + 4
        out = list(self.jt.get(p, ()))
        if op in (16, 18) and not w & 1:   # b / bc (not a call)
            if op == 18:
                t = ((w & 0x03FFFFFC) ^ 0x02000000) - 0x02000000
                always = True
            else:
                t = ((w & 0xFFFC) ^ 0x8000) - 0x8000
                always = (w >> 21) & 0x14 == 0x14   # (BO: branch always)
            out.append(((0 if w & 2 else p) + t) & 0xFFFFFFFF)
            if not always:
                out.append(nxt)
        elif op == 19 and (w >> 1) & 0x3FF in (16, 528, 50) and not w & 1:   # blr / bctr / rfi
            if (w >> 1) & 0x3FF != 50 and (w >> 21) & 0x14 != 0x14:
                out.append(nxt)   # (a conditional return goes on when not taken)
        else:
            out.append(nxt)
        return [t for t in out if self.inside(t)]

    def const_step(self, p, w, s):
        """The registers' constants (hw_consts: a list of 32, None = not known) after the
        instruction w at p, from s before it: lis/addis/addi/li/ori/oris and mr from constants,
        an update form's new base; anything else written is no longer known. A call keeps
        r1, r2, r13 and r14-r31 (the EABI: is_call); an instruction not followed (gpr_writes
        None), not the game's own (plain_at) or not one known forgets them all."""
        if not self.plain_at(p):
            return [None] * 32
        if is_call(w):
            return [v if (r in (1, 2, 13) or r >= 14) else None for r, v in enumerate(s)]
        wr = gpr_writes(w)
        if wr is None:
            return [None] * 32
        if not wr:
            return s
        op, D, A = w >> 26, (w >> 21) & 31, (w >> 16) & 31
        simm = ((w & 0xFFFF) ^ 0x8000) - 0x8000
        new = None   # (register, value) the instruction builds
        if op in (14, 15):   # addi / addis (li / lis with rA = 0)
            b = 0 if A == 0 else s[A]
            add = simm if op == 14 else (w & 0xFFFF) << 16
            new = (D, None if b is None else (b + add) & 0xFFFFFFFF)
        elif op in (24, 25):   # ori / oris rA,rS,imm
            new = (A, None if s[D] is None else s[D] | ((w & 0xFFFF) << (16 if op == 25 else 0)))
        elif op == 31 and (w >> 1) & 0x3FF == 444 and D == (w >> 11) & 31:   # mr rA,rS
            new = (A, s[D])
        elif op in (33, 35, 37, 39, 41, 43, 45):   # lwzu/stwu/lhzu...: rA becomes the address
            new = (A, None if s[A] is None else (s[A] + simm) & 0xFFFFFFFF)
        s = list(s)
        for r in wr:
            s[r] = None
        if new:
            s[new[0]] = new[1]
        return s

    def hw_consts(self):
        """{address: the registers' constants before the instruction there} for this function,
        when it builds a hardware register address (lis 0xCC00): a forward pass over its code
        (successors, const_step), a register known at an instruction only when every way there
        gives it the same value. The ways in from outside know nothing: the function's start
        and the labels its own branches don't explain (a return point of a local routine, after
        a patch site or OSSaveContext...). Not for a function with Gecko inserted code or a task
        switch (their own ways in): no lowering there. Computed once, after gen's labels."""
        if getattr(self, '_hwc', None) is not None:
            return self._hwc
        self._hwc = {}
        words = {p: self.dol.read32(p) for p in range(self.start, self.end, 4)}
        # (lis rX,0xCC00: opcode 15 with rA = 0)
        lis_hw = any((w & 0xFC1FFFFF) == 0x3C00CC00 for w in words.values())
        if self.ins or getattr(self, 'switches', None) or not lis_hw:
            return self._hwc
        succ = {p: self.successors(p, w) for p, w in words.items()}
        targets = {t for p, ts in succ.items() for t in ts if t != p + 4}   # (the branches' own)
        entries = ({self.start} | set(self.local_rets) | set(self.save_rets) | {x + 4 for x in self.ps}
                   | (self.labels - targets))
        state = {p: [None] * 32 for p in entries if p in words}
        work = list(state)
        while work:
            p = work.pop()
            after = self.const_step(p, words[p], state[p])
            for t in succ[p]:
                if t in entries:
                    continue   # (nothing known there: stays all None)
                old = state.get(t)
                merged = after if old is None else [a if a == b else None for a, b in zip(old, after)]
                if merged != old:
                    state[t] = merged
                    work.append(t)
        self._hwc = state
        return state

    def hw_target(self, a, op, A, simm):
        """A D-form load or store at a that reaches a hardware register through a base register
        built before it (hw_consts; MMIO_LOWER): (block name, address), else None."""
        if (not MMIO_LOWER or op not in HW_SIZES or A in MMIO_SAFE_BASES or A == 0
                or not self.plain_at(a)):
            return None
        s = self.hw_consts().get(a)
        b = s[A] if s else None
        if b is None:
            return None
        ea = (b + simm) & 0xFFFFFFFF
        blk = hw_block(ea)
        if blk is None or ea & (HW_SIZES[op] - 1):   # (an unaligned one: the generic path's)
            return None
        return blk, ea

    # ---------------------------------------------------------------- stack slot forwarding
    def covering_stores(self, L, off, size):
        """The stores whose bytes a load of size bytes at r1+off (the instruction at L) reads, as
        [(address, op, lo, hi)], when they are D-form stores through r1 in the straight run of
        code just before it: walking back from L, every instruction the game's own (plain_at),
        none a way in (a label, a local routine's return point...) after the first of those
        stores, no branch, call or trap (FWD_BARRIERS), r1 not written, and no store that could
        reach the slot (through another register, an update form, X-form, dcbz...) between
        them and L. A store to the slot's bytes the later ones cover again doesn't count. None
        if not."""
        ways_in = (self.labels | set(self.local_rets) | set(self.save_rets) | {x + 4 for x in self.ps}
                   | set(getattr(self, 'cave_returns', ())) | set(getattr(self.rc, 'stack_jumps', ())))
        patches = getattr(self.rc, 'patches', {})
        need = set(range(off, off + size))   # the load's bytes no store found yet covers
        found = []
        q = L
        while need:
            if q in ways_in:
                return None   # (q runs after the stores found: code coming in there skips them)
            q -= 4
            if q < self.start or L - q > 4 * FWD_LOOKBACK or not self.plain_at(q) or q in patches:
                return None
            w = self.dol.read32(q)
            op = decode(w).op
            if op in FWD_BARRIERS or is_call(w):
                return None
            wr = gpr_writes(w)
            if wr is None or 1 in wr:
                return None   # (r1 written: another slot; or an instruction not followed)
            rng = stack_store(w, op)
            if rng is None:
                continue
            if rng == 'any':
                return None   # (it may write the slot: a pointer to it, dcbz...)
            lo, hi = rng
            hit = need & set(range(lo, hi))
            if not hit:
                continue   # (another slot, or only bytes a later store wrote again)
            found.append((q, op, lo, hi))
            need -= hit
        return found

    def find_forwards(self):
        """{address: what the code there does for stack slot forwarding (STACK_FORWARD)}:
        ('st', j, value) for a store whose value a later load takes (kept in fw<j>_, fwk<j>_ =
        it ran), ('ld', condition, value) for that load. Two kinds (CodeWarrior's int <-> double
        conversions):
          lfd fD,off(r1) after stw rH,off(r1) and stw rL,off+4(r1): the double's bits are
              rH:rL (int to double: the 0x43300000 / 0x80000000 idiom);
          lwz rD,off(r1) after stfd fS,off(r1) or off-4(r1): one word of fS's bits (double to
              int: fctiwz, stfd, lwz of the low word).
        Only where covering_stores proves the stores are the load's (same r1, nothing between
        that could write the slot, no way in between). The flags fwk<j>_ start false at the
        function's start, before a continuation's or a hot entry's goto (cont_text): code entered
        between the stores and the load (a way in this scan couldn't see) reads memory as
        before; where there is none the compiler folds them away. Not for a function with a
        task switch (r1 changes under it) or Gecko inserted code (whose jumps into it gen only
        learns while emitting: goto)."""
        if not STACK_FORWARD or getattr(self, 'switches', None) or self.ins:
            return {}
        out = {}
        temps = {}   # store address -> its temporary's number
        for L in range(self.start, self.end, 4):
            w = self.dol.read32(L)
            p = w >> 26
            if p not in (32, 50) or (w >> 16) & 31 != 1 or not self.plain_at(L) or L in getattr(self.rc, 'patches', {}):
                continue   # (lwz / lfd through r1 only)
            off = ((w & 0xFFFF) ^ 0x8000) - 0x8000
            found = self.covering_stores(L, off, 8 if p == 50 else 4)
            if not found:
                continue
            ops = sorted((lo, op) for _, op, lo, _ in found)
            if p == 50:
                # lfd: exactly two stw, the high word at off and the low word at off + 4
                if ops != [(off, 'stw'), (off + 4, 'stw')]:
                    continue
            elif len(found) != 1 or found[0][1] != 'stfd' or found[0][2] not in (off, off - 4):
                continue   # lwz: one stfd holding its word (a same-size stw forwards on the host)
            js = {}
            for q, op, lo, _ in sorted(found):   # (numbered in code order)
                if q not in temps:
                    temps[q] = len(temps)
                    S = (self.dol.read32(q) >> 21) & 31
                    out[q] = ('st', temps[q], f'ctx.r[{S}]' if op == 'stw' else f'ctx.f[{S}].u64')
                js[lo] = temps[q]
            cond = ' && '.join(f'fwk{j}_' for j in sorted(js.values()))
            if p == 50:
                val = f'((uint64_t)(uint32_t)fw{js[off]}_ << 32 | (uint32_t)fw{js[off + 4]}_)'
            else:
                lo = next(iter(js))
                val = f'(uint32_t)(fw{js[lo]}_ >> 32)' if lo == off else f'(uint32_t)fw{js[lo]}_'
            if self.mmu:
                # a paging game: the stack stores and loads that don't go through the page table
                # (st32n/ld32n) see the same bytes as those that do only where its translation
                # is the address itself (ppc_mmu_ea: MEM1/MEM2's cached 0x8/0x9)
                cond = f'((ea >> 28) | 1u) == 9u && {cond}'
            out[L] = ('ld', cond, val)
        return out

    def fwd_decls(self):
        """The forwarding temporaries' declarations for the function's start (find_forwards),
        or ''. Initialized: a continuation's goto comes after them (cont_text)."""
        n = len([v for v in self.fwd.values() if v[0] == 'st'])
        if not n:
            return ''
        return ('\n\tuint64_t ' + ', '.join(f'fw{j}_ = 0' for j in range(n)) + ';   // stack slot forwarding'
                '\n\tbool ' + ', '.join(f'fwk{j}_ = false' for j in range(n)) + ';')

    def cr_record(self, val):
        self.emit(f'PPC_CR0({val});')

    def lname(self, t):
        # by offset: the same in every release's copy of the function
        return f'loc_{t - self.start:X}'

    def call(self, target, ret_addr):
        self.calls.add(target)
        if getattr(self.rc, 'overrides', {}).get(target) in ('GameSetjmp', 'GameSetjmp2'):
            # A game's own setjmp, which its task switch uses (runtime/kernel/threads.cpp):
            # it returns again, with longjmp's value, when a longjmp names its buffer. Natively
            # that takes a host setjmp here, in this function's frame (alive until it returns):
            # ppc_host_setjmp (runtime/cpu/ppc_context.h; the runtime jumps back with
            # ppc_host_longjmp). The runtime's override gets its buffer through f0 (r0 = "SJMP"
            # says it is one); both are volatile across a call, and put back after it.
            j = f'sj_{ret_addr:X}'
            self.emit(f'PPCHostJmpBuf {j};   // the game\'s setjmp returns here again from a longjmp')
            self.emit(f'ctx.lr = {self.pc(ret_addr)}; if (ppc_host_setjmp(&{j}) == 0) {{ uint32_t r0_ = ctx.r[0]; '
                      f'uint64_t f0_ = ctx.f[0].u64; ctx.r[0] = 0x534A4D50u; ctx.f[0].u64 = (uint64_t)(uintptr_t)&{j}; '
                      f'{self.rc.fname(target)}(ctx, base); ctx.r[0] = r0_; ctx.f[0].u64 = f0_; }}')
            return
        self.emit(f'ctx.lr = {self.pc(ret_addr)}; {self.rc.fname(target)}(ctx, base);')
        if target in getattr(self.rc, 'unwinders', ()):
            # it can return past this call (find_unwinders): then this returns too
            self.emit(f'if (ctx.lr != {self.pc(ret_addr)}) [[unlikely]] return;')
        if getattr(self.rc, 'overrides', {}).get(target) == 'OSLoadContext':
            # On the hardware OSLoadContext never returns: the thread whose context it loads
            # goes on where its OSSaveContext returned, now with 1. The runtime's returns when
            # this thread is resumed and says so (ctx.resumed): go to that OSSaveContext's
            # return point (the nearest one before here, gen() gave it a label) with r3 = 1.
            before = [r for r in self.save_rets if r <= ret_addr]
            to = max(before) if before else min(self.save_rets, default=None)
            if to is not None:
                self.emit(f'if (ctx.resumed) {{ ctx.resumed = 0; ctx.r[3] = 1; goto {self.lname(to)}; }}')

    def is_code_jump(self, a, i):
        """True for a blr that jumps to code just loaded instead of returning: "sync; isync;
        mtlr rN; blr" with N other than r0 (the SDK's Run(), which hot reset and the DOL
        loaders use, and Zelda: Collector's Edition's menu starting its exec loader). Its LR is
        an entry point, not a return address, so it becomes a GameStackJump (the code runs,
        usually interpreted, on a fresh host fiber) instead of a native return."""
        if i.op != 'bclr' or i.lk or (i.bo & 0x14) != 0x14:
            return False
        try:
            w = [self.dol.read32(a - 4 * k) for k in range(8, 0, -1)]   # the 8 words before it
        except Exception:
            return False
        w = [x if x is not None else 0 for x in w]   # (before the start of a section: none)
        if (w[5] == 0x7C0004AC and w[6] == 0x4C00012C and (w[7] & 0xFC1FFFFF) == 0x7C0803A6
                and (w[7] >> 21) & 31 != 0):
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
        if (w[7] & 0xFC1FFFFF) != 0x7C0803A6 or (w[7] >> 21) & 31 == 0:
            return False
        n = (w[7] >> 21) & 31
        lo = max(self.start, a - 4 * 24)
        try:
            words = [self.dol.read32(x) for x in range(lo, a, 4)]   # (oldest first; the mtlr last)
        except Exception:
            return False
        if any(x is None for x in words):
            return False
        if any(x == (0x7C0802A6 | n << 21) for x in words):   # mflr rN
            return False
        for k in range(len(words) - 2, 0, -1):
            x = words[k]
            if (x >> 26 == 18 and x & 1) or x in (0x4E800021, 0x4E800421, 0x4E800020, 0x4E800420):
                return False   # (a call or a return in between: rN may hold anything)
            if words[k - 1] == 0x7C0004AC and x == 0x4C00012C:
                return True
        return False

    @staticmethod
    def gpr_written(w, n):
        """True if the instruction w may write GPR n. Errs towards True: an instruction it
        doesn't know counts as a write when its rD/rS or rA field is n (lr_jump_kind then gives
        up rather than trace a value it can't follow)."""
        op, d, a = w >> 26, (w >> 21) & 31, (w >> 16) & 31
        if op in (16, 17, 18, 19, 10, 11, 3, 2, 47) or 48 <= op <= 55 and not op & 1:
            return False   # branches, sc, cmp(l)i, traps, stmw; FPU loads/stores without update
        if op in (36, 38, 44):
            return False   # stw, stb, sth
        if op in (37, 39, 45) or 48 <= op <= 55 or op in (57, 61):
            return a == n   # stores / FPU accesses with update write rA only
        if op in (59, 63, 56, 60):
            return False   # FPU arithmetic, psq_l, psq_st: no GPR
        if op == 4:
            return (w >> 1) & 0x3F in (38, 39) and a == n   # paired singles: only psq_lux/stux write rA
        if op == 46:
            return n >= d   # lmw rD..r31
        if op in (7, 8, 12, 13, 14, 15, 32, 34, 40, 42):
            return d == n   # mulli, subfic, addic(.), addi, addis, lwz, lbz, lhz, lha
        if op in (33, 35, 41, 43):
            return n in (d, a)   # loads with update: rD and rA
        if op in (20, 21, 23, 24, 25, 26, 27, 28, 29):
            return a == n   # rlwimi, rlwinm, rlwnm, ori, oris, xori, xoris, andi., andis.
        if op == 31:
            xo = (w >> 1) & 0x3FF
            if xo in (0, 32, 4, 86, 54, 278, 470, 1014, 982, 246, 598, 854, 150, 151, 215, 407, 662, 918, 663, 727,
                      695, 759, 983, 467, 144, 146, 210, 242, 306, 566, 370):
                # cmp, cmpl, tw, dcbf, dcbst, dcbt, dcbi, dcbz, icbi, dcbtst, sync, eieio, stwcx.,
                # stwx, stbx, sthx, stwbrx, sthbrx, stfsx, stfdx, stfsux, stfdux, stfiwx, mtspr,
                # mtcrf, mtmsr, mtsr, mtsrin, tlbie, tlbsync, tlbia: no GPR (an update writes rA)
                return xo in (695, 759) and a == n
            if xo in (183, 247, 439):
                return a == n   # stwux, stbux, sthux
            if xo in (597, 533):
                return True     # lswi, lswx: any number of registers
            if xo in (28, 60, 444, 412, 124, 316, 284, 476, 24, 536, 792, 824, 26, 922, 954):
                return a == n   # and, andc, or, orc, nor, xor, eqv, nand, shifts, cntlzw, exts*: into rA
            if xo & 0x1FF in (266, 10, 138, 202, 234, 40, 8, 136, 200, 232, 104, 235, 75, 11, 491, 459):
                return d == n   # add/subf/neg/mul/div (with or without OE): into rD
            if xo in (23, 87, 279, 343, 534, 790, 20, 339, 83, 19, 371, 595, 659):
                return d == n   # indexed loads, lwarx, mfspr, mfmsr, mfcr, mftb, mfsr(in): into rD
            if xo in (55, 119, 311, 375):
                return n in (d, a)   # indexed loads with update
            return n in (d, a)
        return n in (d, a)

    @staticmethod
    def lr_jump_kind(read32, start, a, targets=(), skip=()):
        """What LR holds at the plain blr at a, if the code before it shows it isn't a return
        address: ('const', value) for an address built with lis/addi/ori (subi), ('entry', n)
        for rn as the function was entered (an argument), ('load', ra, d) for a word loaded
        from memory through ra (not r1: a stack slot may be a saved LR), ('computed', word)
        for anything else that set it. None for a return: LR untouched, or put back from
        mflr or the stack (lwz r0,k(r1); mtlr r0), or anything this can't follow.
        Walks back from the blr through one straight run of code: the "mtlr rN" that set LR
        (no call between: a bl would set it again), then the register's value. It gives up
        (None) where another path joins the run (an address in targets: a branch target),
        at a word in skip (code a game option or patch changes), at a jump with no way
        through (b, blr, bctr, rfi: the code before it isn't what ran), at a call while
        following a volatile register (r0, r3-r12: the callee may change it), and where r1
        is loaded through another register (a longjmp or task switch: their own rules).
        read32: word at an address. start: the function's first address (the walk stops
        there: 'entry').
        ('table', ra, rb) is a word loaded with "lwzx rN,ra,rb" from a table: ra a base that
        isn't made from r1, rb a word index masked into a small range (rlwinm with the low two
        bits cleared, at most 16 bits: is_table_index). A saved return address is never fetched
        that way: it is a handler picked from a table, a computed jump (Animal Crossing's NES
        CPU, 8003B5F4 ksNesInst_load8_abs: "lwzx r9,r29,r26; mtlr r9; blr" into the memory
        read handler for the address's 8 KB page, which goes on with bctr to the instruction's
        operation). A conditional blr ("mtlr r0; bltlr", the same NES core's I/O register
        reads, 8003BE78) gives only this kind (None for every other)."""
        w0 = read32(a)
        cond = (w0 is not None and w0 != 0x4E800020 and w0 >> 26 == 19 and (w0 >> 1) & 0x3FF == 16
                and not w0 & 1 and (w0 >> 21) & 0x04)   # (bclr with a CR condition, no link, no CTR count)
        if w0 != 0x4E800020 and not cond:
            return None
        if cond:
            # the same walk, as if it were a plain blr; only a table jump is taken from it
            k = FuncGen.lr_jump_kind(lambda x: 0x4E800020 if x == a else read32(x), start, a, targets, skip)
            return k if k and k[0] == 'table' else None
        reg = None          # the register LR came from, once its mtlr is found
        adds = []           # addi/ori/addis applied to it after its definition (newest first)
        p = a - 4
        while p >= start:
            if p + 4 in targets or p in skip:
                return None   # another way in: the value may come from somewhere else
            w = read32(p)
            if w is None:
                return None
            op = w >> 26
            xo = (w >> 1) & 0x3FF
            nojump = ((op == 18 and not w & 1) or (op == 16 and (w >> 21) & 0x14 == 0x14 and not w & 1)
                      or (op == 19 and xo in (16, 528) and (w >> 21) & 0x14 == 0x14 and not w & 1)
                      or (op == 19 and xo == 50))
            if nojump:
                return None   # (b, blr, bctr, rfi: the code before isn't the way here)
            call = (op in (16, 18) and w & 1) or (op == 19 and xo in (16, 528) and w & 1)
            if op in (32, 33) and (w >> 21) & 31 == 1 and (w >> 16) & 31 != 1:
                return None   # lwz r1,d(rA): r1 from somewhere else (longjmp, task switch)
            if call:
                # after the mtlr: LR set again by the call. Before it: the callee may change a
                # volatile register, and its return point is a way in of its own (a longjmp-like
                # jump resumes there, Cpu_RunFromReturnPoint), so a value isn't followed past one
                return None
            if reg is None:
                if (w & 0xFC1FFFFF) == 0x7C0803A6:   # mtlr rS
                    reg = (w >> 21) & 31
                p -= 4
                continue
            if (w & 0xFC1FFFFF) == 0x7C0802A6 and (w >> 21) & 31 == reg:
                return None   # mflr rN: a return address saved earlier
            if not FuncGen.gpr_written(w, reg):
                p -= 4
                continue
            d, ra, imm = (w >> 21) & 31, (w >> 16) & 31, w & 0xFFFF
            simm = imm - 0x10000 if imm & 0x8000 else imm
            if op in (14, 15) and ra == 0:   # li / lis: a constant
                v = (simm if op == 14 else imm << 16) & 0xFFFFFFFF
                for kind, x in reversed(adds):   # (oldest first)
                    v = (v + x) & 0xFFFFFFFF if kind == 'add' else v | x
                return ('const', v)
            if op == 14 or op == 15:   # addi / addis rN,rM: from rM plus a constant
                adds.append(('add', (simm if op == 14 else imm << 16) & 0xFFFFFFFF))
                reg = ra
            elif op == 24:   # ori rN,rS,imm: from rS with the low bits set
                adds.append(('or', imm))
                reg = d
            elif op == 31 and xo == 444 and d == (w >> 11) & 31:   # mr rN,rS: from rS
                reg = d
            elif (op in (32, 33) or op == 31 and xo in (23, 55)) and d == reg or op == 46:
                # lwz / lwzu / lmw / lwzx / lwzux into it: a word from memory
                if op == 31 and ra != 0:
                    # lwzx / lwzux rN,ra,rb: a handler table's entry when one of the two is a
                    # small word index and the other, the table, isn't made from r1 (a stack
                    # slot is never picked with a masked index)
                    rb = (w >> 11) & 31
                    for tbl, idx in ((ra, rb), (rb, ra)):
                        if (tbl not in (0, 1) and FuncGen.is_table_index(read32, start, p, idx, targets, skip)
                                and not FuncGen.base_from_r1(read32, start, p, tbl, targets, skip)):
                            return ('table', tbl, idx)
                # Through r1, or a register made from r1 (a big frame's "lwz r11,0(r1); lwz
                # r0,4(r11)"), it is a stack slot: this function's saved LR, or one it keeps there
                if ra == 1 or FuncGen.base_from_r1(read32, start, p, ra, targets, skip):
                    return None
                return ('load', ra, simm if op != 31 else None)
            elif 32 <= op <= 47 and ra == 1:
                return None   # (another load from the stack)
            else:
                return ('computed', w)
            if reg in (1, 2, 13):
                return None   # (an address from the stack or a small-data base: not followed)
            p -= 4
        # the function's start: the register as it was entered with. Only an argument (r3-r10)
        # counts: r0 or a saved register there is a value from code before the start (a split
        # function's tail, "mtlr r0; addi r1,r1,16; blr"), likely a return address
        if reg is None or adds or not 3 <= reg <= 10:
            return None
        return ('entry', reg)

    @staticmethod
    def base_from_r1(read32, start, p, base, targets=(), skip=()):
        """True if register base, as the instruction at p uses it, may hold an address made
        from r1 (addi/lwz/mr from r1 in the straight run before p), or can't be followed
        there (another way in, a call changing a volatile register): lr_jump_kind then takes
        a load through it for a stack slot."""
        q = p - 4
        while q >= start:
            if q + 4 in targets or q in skip:
                return True
            w = read32(q)
            if w is None:
                return True
            op, xo = w >> 26, (w >> 1) & 0x3FF
            if (op == 18 and not w & 1) or (op == 19 and xo in (16, 528, 50) and not w & 1
                                            and (xo == 50 or (w >> 21) & 0x14 == 0x14)):
                return True
            if (op in (16, 18) and w & 1) or (op == 19 and xo in (16, 528) and w & 1):
                return True   # (a call: not followed past, as in lr_jump_kind)
            if FuncGen.gpr_written(w, base):
                ra = (w >> 16) & 31
                if op in (14, 15) and ra == 0:
                    return False   # li / lis: a constant address
                if op in (32, 33) and (w >> 21) & 31 == base:
                    # lwz rB,d(rA): a pointer from memory; from the stack (the back chain) if rA is r1
                    return ra == 1 or FuncGen.base_from_r1(read32, start, q, ra, targets, skip)
                if op == 14:   # addi rB,rA,d
                    return FuncGen.base_from_r1(read32, start, q, ra, targets, skip)
                if op == 31 and xo == 444 and (w >> 21) & 31 == (w >> 11) & 31:   # mr rB,rS
                    return FuncGen.base_from_r1(read32, start, q, (w >> 21) & 31, targets, skip)
                if op in (24, 25):   # ori / oris rB,rS,imm: "lis; ori", a constant address
                    return FuncGen.base_from_r1(read32, start, q, (w >> 21) & 31, targets, skip)
                return True   # (made some other way: not followed)
            q -= 4
        return base == 1

    @staticmethod
    def last_write(read32, start, p, reg, targets=(), skip=()):
        """(address, word) of the instruction that last set register reg in the straight run
        before p, or None: not set there (the function's start reached), or the run can't be
        followed (another way in, a word in skip, a jump or a call before the write)."""
        q = p - 4
        while q >= start:
            if q + 4 in targets or q in skip:
                return None
            w = read32(q)
            if w is None:
                return None
            op, xo = w >> 26, (w >> 1) & 0x3FF
            if (op == 18 or op == 16 and w & 1 or (op == 19 and xo in (16, 528, 50)
                                                   and (w & 1 or xo == 50 or (w >> 21) & 0x14 == 0x14))):
                return None   # (b / bl, bcl, an unconditional blr / bctr, a call through one, rfi)
            if FuncGen.gpr_written(w, reg):
                return q, w
            q -= 4
        return None

    @staticmethod
    def is_table_index(read32, start, p, reg, targets=(), skip=()):
        """True if register reg, as the instruction at p uses it, is a word index into a small
        table: last set, in the straight run before p, by "rlwinm reg,rS,sh,mb,me" with the low
        two bits cleared (mb <= me <= 29) and a result below 64 KB: mb >= 16 whatever rS held
        (Animal Crossing's NES core picks its memory handler with "rlwinm r26,r3,21,27,29",
        the 8 KB page of the address times 4), or sh <= 8 with rS a byte just loaded (lbz /
        lbzx: the same core's opcode table, "lbzx r12,r7,r17; rlwinm r7,r12,4,0,27", 16 bytes
        an opcode). False for anything else, or where the run can't be followed: lr_jump_kind
        then keeps the load an ordinary 'load'."""
        lw = FuncGen.last_write(read32, start, p, reg, targets, skip)
        if lw is None:
            return False
        q, w = lw
        sh, mb, me = (w >> 11) & 31, (w >> 6) & 31, (w >> 1) & 31
        if w >> 26 != 21 or (w >> 16) & 31 != reg or not mb <= me <= 29:
            return False   # (not an rlwinm into it that clears the low two bits)
        if mb >= 16:
            return True
        if sh > 8:
            return False
        src = FuncGen.last_write(read32, start, q, (w >> 21) & 31, targets, skip)
        if src is None:
            return False
        s = src[1]
        # lbz / lbzu, lbzx / lbzux into rS: 0..255
        return (s >> 26 in (34, 35) or s >> 26 == 31 and (s >> 1) & 0x3FF in (87, 119)) and (s >> 21) & 31 == (w >> 21) & 31

    def find_lr_jumps(self):
        """{address: (kind, value)} of the blrs in this function that jump instead of
        returning (lr_jump_kind): LR set to a constant outside the function (a Wii apploader's
        init/main/close end with "lis r5,0x8133; subi r5,r5,0x80; mtlr r5; blr" into a stub
        its entry copied to 8132FF80, which pops their frame and returns to their caller), or
        to an argument the function was given. Not a word loaded from memory: that can be a
        return address kept off the stack (Batman Begins' profiler hooks, 802C8CF8, pop the
        caller's LR from a stack of their own and blr to it), except a handler table's entry
        picked with a small masked index ('table': Animal Crossing's NES CPU, which jumps to
        its memory and I/O read handlers that way, plain blr and bltlr). Called by gen() once the labels
        are known (every other way into the code). The blrs an earlier rule takes (stack
        jumps, is_code_jump, task switches: insn) aren't listed."""
        out = {}
        targets, skip = self.lr_walk_sets()
        for a in range(self.start, self.end, 4):
            w = self.dol.read32(a)
            # a blr without link, plain or conditional (lr_jump_kind takes only a table jump
            # from a conditional one)
            if w is None or w >> 26 != 19 or (w >> 1) & 0x3FF != 16 or w & 1:
                continue
            if a in skip or a in getattr(self.rc, 'stack_jumps', ()):
                continue
            if a in (getattr(self, 'switches', None) or {}):
                continue
            k = self.lr_jump_kind(self.dol.read32, self.start, a, targets, skip)
            if not k or (k[0] == 'const' and self.inside(k[1])):
                continue   # (a constant inside: a routine of its own, find_local_routines)
            if k[0] not in ('const', 'entry', 'table'):
                continue   # ('load', 'computed': may be a return address kept somewhere else)
            if self.is_code_jump(a, decode(0x4E800020)):
                continue   # (code just loaded: a fresh stack, GameStackJump)
            out[a] = k
        return out

    def lr_walk_sets(self):
        """(targets, skip) for lr_jump_kind in this function: every other way into the code
        (labels, local routines' return points, hot_entry pieces), and the words that aren't
        the disc's in some builds or at run time (game options, Gecko inserts, patch sites,
        linker-filled words of a module)."""
        targets = self.labels | self.local_rets | set(getattr(self.rc, 'hot_entries', ()))
        skip = set(self.sw) | set(self.ins) | self.ps | {a for a in (getattr(self.rc, 'dyn', None) or {})
                                                         if self.inside(a)}
        return targets, skip

    def find_table_calls(self):
        """Addresses of the bclrls in this function that call a handler picked from a table
        (the LR lr_jump_kind would give a blr there is 'table'), when the function can itself
        return past its caller (find_unwinders with fall_through: rc.unwinders_ft). Animal
        Crossing's NES main loop (8003ADAC) calls each 6502 instruction's addressing handler
        from its 16-byte opcode entries ("lbzx r12,r7,r17; rlwinm r7,r12,4,0,27; lwzux
        r8,r7,r30; mtlr r8; ... blrl"); the handler never returns there: it goes on to the
        operation, back to the loop's top (8003ADA4) and, at the end of the frame, through the
        shared epilogue to the emulator's caller. A host call that comes back with another LR
        has done that: insn then returns too (as after a bctrl, or a call to an unwinder)."""
        if self.start not in getattr(self.rc, 'unwinders_ft', ()):
            return set()
        targets, skip = self.lr_walk_sets()
        out = set()
        for a in range(self.start, self.end, 4):
            w = self.dol.read32(a)
            if w is None or w >> 26 != 19 or (w >> 1) & 0x3FF != 16 or not w & 1 or a in skip:
                continue
            # the same walk as for a plain blr there
            rd = (lambda x, a=a: 0x4E800020 if x == a else self.dol.read32(x))
            k = self.lr_jump_kind(rd, self.start, a, targets, skip)
            if k and k[0] == 'table':
                out.add(a)
        return out

    @staticmethod
    def task_switch_kind(w, word):
        """'blr' or 'bctr' for a task system's switch to another stack, else None: a plain blr
        or bctr (word) after r1 was loaded from memory through a register other than r1
        (lwz r1,d(rA): a task's stack, not this function's caller's), with the jump's register
        set from a register in the 8 instructions before it (mtlr rN with N other than r0: an
        epilogue puts LR back through r0; mtctr for a bctr), and nothing after the load setting
        r1 from itself again. Hot Wheels: World Race starts its tasks with "lwz r1,0(r7); or
        r1,r31,r1; lwz r5,0(r11); mtlr r5; blr"; Pokemon Colosseum's coroutines switch with a
        bctr and yield with a blr. w: the 8 words before it. (A longjmp has the same shape; the
        runtime overrides those, tools/code_patterns.py.)"""
        if word == 0x4E800020:
            kind = 'blr'
        elif word == 0x4E800420:
            kind = 'bctr'
        else:
            return None
        # (only the straight run of code before it: not past an earlier blr, bctr or b)
        for k in range(len(w) - 1, -1, -1):
            if w[k] in (0x4E800020, 0x4E800420) or (w[k] >> 26 == 18 and not w[k] & 1):
                w = w[k + 1:]
                break
        load_r1 = max((k for k, x in enumerate(w) if x >> 26 == 32 and (x >> 21) & 31 == 1 and (x >> 16) & 31 != 1),
                      default=-1)
        if load_r1 < 0:
            return None
        resets = any((x >> 26 in (14, 32) and (x >> 21) & 31 == 1 and (x >> 16) & 31 == 1) for x in w[load_r1 + 1:])
        if resets:
            return None
        if kind == 'blr':
            sets = any((x & 0xFC1FFFFF) == 0x7C0803A6 and (x >> 21) & 31 != 0 for x in w)
        else:
            sets = any((x & 0xFC1FFFFF) == 0x7C0903A6 for x in w)
        return kind if sets else None

    @staticmethod
    def is_mr_r1(x):
        """x is "mr r1,rS" (or r1,rS,rS) with S other than r1: r1 set from another register."""
        return (x >> 26 == 31 and ((x >> 1) & 0x3FF) == 444 and (x >> 16) & 31 == 1
                and (x >> 21) & 31 == (x >> 11) & 31 and (x >> 21) & 31 != 1)

    @staticmethod
    def context_return_kind(w, word):
        """'blr' for a jump back into a saved context: r1 set from another register (mr r1,rS),
        then LR loaded from that stack (lwz rN,d(r1); mtlr rN, N other than r0) and a blr, in
        one straight run of code (bl allowed). A coroutine resumed after its stack was copied
        back: Call of Duty 2's script threads (fn_800406A0 in its level programs: "mr r1,r30;
        lwz r14,216(r1) .. lwz r14,220(r1); mtlr r14; lmw; psq_l; addi r1,r1,224; blr" goes
        back into the script function that waited, not to fn_800406A0's caller). A plain
        epilogue doesn't match: it puts LR back through r0, or before it sets r1 ("lwz r0,
        4(r11); mtlr r0; mr r1,r11"). w: up to 32 words before the blr."""
        if word != 0x4E800020:
            return None
        for k in range(len(w) - 1, -1, -1):   # (the straight run of code before it)
            if w[k] in (0x4E800020, 0x4E800420) or (w[k] >> 26 == 18 and not w[k] & 1) or w[k] >> 26 == 16:
                w = w[k + 1:]
                break
        set_r1 = max((k for k, x in enumerate(w) if FuncGen.is_mr_r1(x)), default=-1)
        if set_r1 < 0:
            return None
        loaded = set()   # registers loaded from the new stack (lwz rN,d(r1)) since then
        for x in w[set_r1 + 1:]:
            if x >> 26 == 32 and (x >> 21) & 31 == 1 and (x >> 16) & 31 == 1:
                return None   # lwz r1,d(r1): a frame popped again, an epilogue
            if x >> 26 == 32 and (x >> 16) & 31 == 1:
                loaded.add((x >> 21) & 31)
            elif (x & 0xFC1FFFFF) == 0x7C0803A6 and (x >> 21) & 31 != 0 and (x >> 21) & 31 in loaded:
                return 'blr'   # mtlr rN of a word of the new stack
        return None

    def find_switches(self):
        """{address: 'blr' | 'bctr'} of the task switches in this function (task_switch_kind)."""
        out = {}
        if getattr(self.rc, 'reloc_k', None) is not None:
            return out   # (not in modules recompiled for any load address)
        for a in range(self.start, self.end, 4):
            word = self.dol.read32(a)
            if word not in (0x4E800020, 0x4E800420):
                continue
            try:
                w = [self.dol.read32(a - 4 * k) for k in range(32, 0, -1)]
            except Exception:
                continue
            w = [x if x is not None else 0 for x in w]
            # (the context return looks at this function's own words only: none from before
            # its start)
            k = (self.task_switch_kind(w[-8:], word)
                 or self.context_return_kind(w[max(0, 32 - (a - self.start) // 4):], word))
            if k:
                out[a] = k
        return out

    def tailcall(self, target):
        if self.rc.is_func(target):
            self.calls.add(target)
            call = f'{self.rc.fname(target)}(ctx, base);'
        else:
            call = f'PPC_CALL_INDIRECT({self.pc(target)});'
        if self.local_rets:
            # LR may have been set to a return point in this function (find_local_routines:
            # "mtlr; b" into a routine that is a function of its own): its blr comes back there.
            # Where it went back to is the LR its blr used, which is still in ctx.lr after the
            # call (blr leaves LR as it is), not the LR before the call: a routine that sets
            # its own return (it saved the caller's LR and restores it) goes back to the caller.
            # Shaun White's protection (fn_80022CE0) branched to its "checksum good" routine
            # with LR still at a get-PC bl's return point (80022D44); the routine returned to
            # the real caller, but the LR from before the call sent the code on at 80022D44,
            # into the data after that bl, and a checksum loop with the caller's r31 as its
            # length read past the end of RAM (fault at 0x88000000).
            back = ''.join(f'if (ctx.lr == {self.pc(r)}) goto {self.lname(r)}; ' for r in sorted(self.local_rets))
            return f'{{ {call} {back}return; }}'
        return f'{{ {call} return; }}'

    def pc(self, x):
        """Address x as the game sees it. In a module recompiled for any load address
        (tools/rel_modules.py) code addresses are stand-ins: the real one adds where the
        module is (g_ppcModDelta, set by the runtime when it finds the module in memory)."""
        k = getattr(self.rc, 'reloc_k', None)
        if k is not None and self.rc.canon_lo <= x < self.rc.canon_hi:
            return f'({h(x)}u + g_ppcModDelta[{k}])'
        return h(x)

    def dyn_insn(self, a, i, kind):
        """An instruction of a relocatable module whose value the game's linker fills in when
        it loads the module (tools/rel_modules.py "dyn"): the value is read from the
        instruction in memory, so it is right wherever the modules are. Returns like insn()."""
        e, R = self.emit, self.r
        where = self.pc(a)
        if kind == 'rel24':
            # a branch into another module: its target from the linked branch in memory
            t = (f'{{ uint32_t pc_ = {where}; uint32_t t_ = pc_ + (uint32_t)((int32_t)((ld32(base, pc_) & 0x03FFFFFC) << 6) >> 6); ')
            if i.op != 'b' or i.aa:
                raise ValueError(f'{a:08x}: linker-filled branch is {i.op}')
            if i.lk:
                e(t + f'ctx.lr = {self.pc(a + 4)}; PPC_CALL_INDIRECT(t_); }}')
                return False
            e(t + 'PPC_CALL_INDIRECT(t_); return; }')
            return True
        # the low halfword of the instruction: an address half or an offset
        m = f'ld16(base, {where} + 2)'
        s16 = f'(uint32_t)(int32_t)(int16_t){m}'
        op, d, A, S = i.op, i.rd, i.ra, i.rs
        if op == 'addi':
            e(f'{R(d)} = {self.ra0(A)} + {s16};')
            return False
        if op == 'addis':
            e(f'{R(d)} = {self.ra0(A)} + ((uint32_t){m} << 16);')
            return False
        if op in ('ori', 'oris', 'xori', 'xoris', 'andi.', 'andis.'):
            v = f'((uint32_t){m} << 16)' if op in ('oris', 'xoris', 'andis.') else f'(uint32_t){m}'
            o = {'o': '|', 'x': '^', 'a': '&'}[op[0]]
            e(f'{R(A)} = {R(S)} {o} {v};')
            if op.startswith('and'):
                self.cr_record(R(A))
            return False
        if op in ('addic', 'addic.'):
            e(f'{{ uint64_t t_ = (uint64_t){R(A)} + {s16}; {R(d)} = (uint32_t)t_; ctx.xer_ca = (uint8_t)(t_ >> 32); }}')
            if op == 'addic.':
                self.cr_record(R(d))
            return False
        if op == 'subfic':
            e(f'{{ uint64_t t_ = (uint64_t)(uint32_t)~{R(A)} + {s16} + 1; {R(d)} = (uint32_t)t_; ctx.xer_ca = (uint8_t)(t_ >> 32); }}')
            return False
        if op == 'mulli':
            e(f'{R(d)} = (uint32_t)((int32_t){R(A)} * (int32_t){s16});')
            return False
        if op == 'cmpi':
            e(f'PPC_CMPS({i.crfd}, (int32_t){R(A)}, (int32_t){s16});')
            return False
        if op == 'cmpli':
            e(f'PPC_CMPU({i.crfd}, {R(A)}, (uint32_t){m});')
            return False
        if op in ('lmw', 'stmw'):
            e(f'ea = {self.ra0(A)} + {s16};')
            for k, reg in enumerate(range(d, 32)):
                e(f'{R(reg)} = {self.ld(4, f"ea + {4 * k}", A)};' if op == 'lmw'
                  else self.st(4, f'ea + {4 * k}', R(reg), A))
            return False
        p = i.w >> 26
        if 32 <= p <= 45 or 48 <= p <= 55:
            upd = op.endswith('u')
            ea = f'{R(A)} + {s16}' if A else s16
            return self.ldst(op[:-1] if upd else op, upd, d, A, ea)
        raise ValueError(f'{a:08x}: linker-filled value in {op}, which the recompiler does not handle')

    def cond(self, bo, bi):
        pre = ''
        parts = []
        if not (bo & 4):
            pre = '--ctx.ctr; '
            parts.append('ctx.ctr == 0' if (bo & 2) else 'ctx.ctr != 0')
        if not (bo & 0x10):
            parts.append(f'ctx.cr[{bi}]' if (bo & 8) else f'!ctx.cr[{bi}]')
        return pre, (' && '.join(parts) if parts else 'true')

    def goto(self, a, t):
        """Code for an unconditional jump from a to t (inside or outside)."""
        if self.in_cave(t):
            # inside a Gecko C2 code's PowerPC
            chk = 'PPC_CHECK_IRQ(); ' if t <= a else ''
            return f'{{ {chk}goto gk_{t:X}; }}'
        if self.inside(t):
            self.labels.add(t)
            chk = 'PPC_CHECK_IRQ(); ' if t <= a else ''
            return f'{{ {chk}goto {self.lname(t)}; }}'
        return self.tailcall(t)

    def local_call(self, a, t):
        """True for a bl / bcl at a into a routine of this function itself (t inside it, not
        a function start of its own)."""
        return (t != a + 4 and self.inside(t) and not self.rc.is_func(t) and not self.in_cave(a)
                and a not in self.ins)

    def find_local_routines(self):
        """Hand-written code calls routines inside its own function: Rogue Squadron III's
        vertex code (8003BE88) has "bcl" to a routine that waits for the locked cache's DMA,
        and also jumps there with "lis/addi r31, <its own address>; mtlr r31; bc", so the
        routine's blr comes back to that address. Such a blr isn't this function's return: its
        return points (local_rets) get labels, and every blr here goes back to the one in LR
        (insn: bclr) before it returns. Called with lr set to them, a routine that is a
        recompiled label runs in place: as a separate call it would run in the interpreter,
        and the blr after a plain branch into it returned from the whole function."""
        consts = {}   # register -> constant set by lis/addis rX,0 and addi/ori
        for a in range(self.start, self.end, 4):
            w = self.dol.read32(a)
            ins = decode(w)
            if ins.op in ('b', 'bc') and ins.lk:
                t = ((ins.li if ins.aa else a + ins.li) if ins.op == 'b'
                     else (ins.bd if ins.aa else a + ins.bd)) & 0xFFFFFFFF
                if self.local_call(a, t):
                    self.local_rets.add(a + 4)
                    self.labels.update((t, a + 4))
            op, d, A = w >> 26, (w >> 21) & 31, (w >> 16) & 31
            if op == 15 and A == 0:   # lis
                consts[d] = (w & 0xFFFF) << 16
            elif op == 14 and A == d and d in consts:   # addi rD,rD,lo
                consts[d] = (consts[d] + ((w & 0xFFFF) ^ 0x8000) - 0x8000) & 0xFFFFFFFF
            elif op == 24 and (w >> 16) & 31 == d and d in consts:   # ori rA,rA,lo (rS = rA)
                consts[d] |= w & 0xFFFF
            elif (w & 0xFC1FFFFF) == 0x7C0803A6:   # mtlr rS
                c = consts.get(d)
                if c is not None and self.inside(c) and c != self.start and not self.in_cave(c):
                    self.local_rets.add(c)
                    self.labels.add(c)
            elif op not in (16, 18) and d in consts and op not in (36, 38, 44, 37):
                # anything else writing rD (not a store or branch, which read it) forgets it
                del consts[d]

    # ---------------------------------------------------------------- main
    def gen(self):
        # first pass: labels
        def branch_target(a, word):
            ins = decode(word)
            if ins.op in ('b', 'bc') and not ins.lk:
                t = (ins.li if ins.aa else a + ins.li) if ins.op == 'b' else (ins.bd if ins.aa else a + ins.bd)
                return t & 0xFFFFFFFF
            return None

        self.find_local_routines()
        for a in range(self.start, self.end, 4):
            # the instruction, and the ones game options put there
            for w in [self.dol.read32(a)] + [w for w, _ in self.sw.get(a, ())]:
                t = branch_target(a, w)
                if t is not None and self.inside(t):
                    self.labels.add(t)
            for t in self.jt.get(a, ()):
                if self.inside(t):
                    self.labels.add(t)
            # a patch site: the code goes on after it once the patch has run
            if a in self.ps and self.inside(a + 4):
                self.labels.add(a + 4)
            # a call to OSSaveContext: a resumed thread goes on after it again (call())
            ins = decode(self.dol.read32(a))
            if (ins.op == 'b' and ins.lk and not ins.aa and self.inside(a + 4) and
                    getattr(self.rc, 'overrides', {}).get((a + ins.li) & 0xFFFFFFFF) == 'OSSaveContext'):
                self.save_rets.append(a + 4)
                self.labels.add(a + 4)
        for a, codes in self.ins.items():
            for cave, words, *_ in codes:
                # the C2 code's branches (all but its last word, the branch back to a + 4)
                for k, w in enumerate(words[:-1]):
                    c = cave + 4 * k
                    ins = decode(w)
                    if ins.op == 'b' and ins.lk and not ins.aa:
                        t = (c + ins.li) & 0xFFFFFFFF
                        if self.in_cave(t) and self.cave_words.get(t) != 0x4E800021:
                            # a call to a routine of the code itself: it and the return
                            # point get labels (insn: bl and blr inside a cave)
                            self.cave_labels.update((t, c + 4))
                            self.cave_returns.add(c + 4)
                    t = branch_target(c, w)
                    if t is None:
                        continue
                    if not self.in_cave(t):
                        t = self.translate(t)   # into a module where the code list expects it
                    if self.in_cave(t):
                        self.cave_labels.add(t)
                    elif self.inside(t):
                        self.labels.add(t)
            if self.inside(a + 4):
                self.labels.add(a + 4)
        # one entry per instruction, between the call count and the fall-through tail call
        entries = [f'\tPPC_COUNT_CALL({h(self.start)});']
        # a task switch in here (find_switches): where this function was entered from, and
        # r1 just before the stack is switched (PPC_STACK_SWITCH, runtime/cpu/ppc_context.h)
        self.switches = self.find_switches()
        if self.switches:
            entries[0] += '\n\tconst uint32_t sw_lr_ = ctx.lr, sw_sp_ = ctx.r[1]; uint32_t sw_old_ = sw_sp_;'
        # blrs that jump instead of returning (find_lr_jumps; insn: bclr), now that every
        # label (another way into the code) is known
        self.lr_jumps = self.find_lr_jumps()
        # bclrls through a handler table that may never come back (find_table_calls)
        self.table_calls = self.find_table_calls()
        # where the function returns to: a hook at a patch site may return for it, and code
        # the game wrote over an instruction this function can't run (ppc_illegal) runs in
        # the interpreter until the function returns (unused, it costs nothing)
        entries[0] += '\n\tconst uint32_t entry_lr_ = ctx.lr;'
        # loads from the stack that take their value from the stores just before them
        # (find_forwards: CodeWarrior's int <-> double conversions), with their temporaries
        self.fwd = self.find_forwards()
        entries[0] += self.fwd_decls()
        last_term = False
        for a in range(self.start, self.end, 4):
            self.out = []
            if a in self.ins:
                last_term = self.inserted(a)
            else:
                last_term = self.plain(a)
            entries.append('\n'.join(self.out))
        self.out = []
        if not last_term:
            # falls through into the next function
            self.emit(self.tailcall(self.end))
        entries.append('\n'.join(self.out))
        # label positions as entry indices (the label goes before that entry)
        labels = frozenset(1 + (t - self.start) // 4 for t in self.labels)
        return Body(display_name(self.f), labels, entries)   # (the name: a comment above the code)

    def inserted(self, a):
        """Emit a Gecko C2 code in place of the instruction at a (the real code handler writes
        a branch to the code there). The code's PowerPC is recompiled as if it sat at its cave
        address; its last word, which the handler overwrites with a branch back to a + 4,
        becomes that jump. Returns True: control always leaves through that jump (or the
        code's own branches).

        A guarded code is wrapped in if (...) { ... } followed by what runs when it is off: a
        code inside an if-block of its code list in if (Gecko_HookOn(key)), which the code
        engine turns on the first time it reaches the code with the if true (as the real
        handler writes the branch then); a game option's code in if (PPC_OPTION_ON(n)).
        Several codes at one address: the latest one that is on runs, then an unguarded one,
        else the original instruction. Returns what the last of those returns."""
        codes = self.ins[a]
        # the guarded ones latest first, then the unguarded one (at most one: gecko.py keeps
        # only the latest code with the same switch)
        order = [e for e in reversed(codes) if e[3] is not None] + [e for e in codes if e[3] is None]
        for cave, words, name, guard in order:
            safe = ''.join(ch if ch.isprintable() and ch not in '*/\\' else '_' for ch in name)
            # (no 0x literals in the comment: the release merge rewrites those, see LIT)
            when = {None: '', 'hook': ' once turned on'}.get(guard[0] if guard else None, ' while its option is on')
            self.emit(f'// Gecko code "{safe}": inserted assembly in place of {self.dol.read32(a):08X} at {a:08X}{when}')
            if guard is not None:
                cond = f'Gecko_HookOn({h(guard[1])}u)' if guard[0] == 'hook' else f'PPC_OPTION_ON({guard[1]})'
                self.emit(f'if ({cond}) {{')
            for k, w in enumerate(words):
                c = cave + 4 * k
                if c in self.cave_labels:
                    self.out.append(f'gk_{c:X}:')
                if k == len(words) - 1:
                    self.emit(self.goto(c, a + 4))      # the branch back
                else:
                    self.insn(c, decode(w))
            if guard is None:
                return True                             # always runs: nothing after it
            self.emit('}')
        return self.plain(a)   # none turned on: the game's own instruction

    def plain(self, a):
        """Emit the game's instruction at a, or, where game options write a different one
        (Release.switched), each of them in if (PPC_OPTION_ON(n)) { ... } else ... with the
        game's own last; the latest option that is on wins, as its write would. Returns True
        if control never falls through (whichever instruction runs)."""
        if a in self.ps:
            # a patch site (tools/patch_sites.py): when the word in memory isn't the one built
            # here, the interpreter runs it (a hook's branch) and the code goes on after it,
            # or returns if the patch returned (runtime/cpu/cpu.cpp ppc_patch_site). The word
            # in decimal: the release merge treats hex literals as addresses (LIT).
            self.emit(f'if (ld32n(base, {self.pc(a)}) != {self.dol.read32(a)}u) {{   // patch site')
            self.emit(f'\tif (ppc_patch_site(ctx, base, {self.pc(a)}, entry_lr_)) return;')
            self.emit('\t' + self.goto(a, a + 4))
            self.emit('}')
        orig = decode(self.dol.read32(a))
        options = self.sw.get(a)
        if not options:
            return self.insn(a, orig)
        term = True
        for k, (word, opt) in enumerate(reversed(options)):
            if isinstance(opt, tuple):
                # a code list's write inside an if-block: on once the code engine makes it
                cond, what = f'Gecko_HookOn(0x{opt[1]:08X}u)', f'code list write {opt[1]:08X}'
            else:
                cond, what = f'PPC_OPTION_ON({opt})', f'game option {opt}'
            self.emit(f'{"} else " if k else ""}if ({cond}) {{   // {what}: {word:08X}')
            # the new instruction is the code list's own: no value filled in by the game's linker
            dyn = getattr(self.rc, 'dyn', None)
            saved = dyn.pop(a, None) if dyn is not None else None
            term = self.insn(a, decode(word)) and term
            if saved is not None:
                dyn[a] = saved
        self.emit('} else {')
        term = self.insn(a, orig) and term
        self.emit('}')
        return term

    def insn(self, a, i):
        """Emit one instruction. Returns True if control never falls through."""
        if a in self.rc.probes:
            n, reg = self.rc.probes[a]
            self.emit(f'g_tasProbe[{n}] = ctx.r[{reg}];   // read-only test probe')
        if a in self.rc.patches:
            self.emit(self.rc.patches[a])
            return False
        if a in getattr(self.rc, 'stack_jumps', ()) or self.is_code_jump(a, i):
            # a game's own task switch (hooks.json "stack_jumps"): r1 and LR were just loaded
            # with a new task's stack and entry; or a jump to code just loaded (is_code_jump).
            # A native return can't get there: the runtime runs it on a host fiber of its own
            # (runtime/kernel/threads.cpp)
            if i.op != 'bclr' or i.lk or (i.bo & 0x14) != 0x14:
                raise ValueError(f'{a:08x}: a stack jump must be a plain blr, not {i.op}')
            self.emit('{ ovr_GameStackJump(ctx, base); return; }   // runs the code at LR on its own stack')
            return True
        switches = getattr(self, 'switches', None)
        if switches:
            word = self.dol.read32(a)
            if (word >> 26 == 32 and (word >> 21) & 31 == 1 and (word >> 16) & 31 != 1) or self.is_mr_r1(word):
                self.emit('sw_old_ = ctx.r[1];   // (r1 before a task switch loads another stack)')
            kind = switches.get(a)
            if kind:
                # a task switch (find_switches): the runtime parks this host fiber and goes on
                # on the one of the stack r1 now holds (runtime/kernel/threads.cpp
                # GameStackSwitch); when one comes back here, this returns (how 1) or goes on
                # after the bctr (how 0)
                s = f'sw_{a:X}'
                if kind == 'blr':
                    self.emit(f'{{ PPCStackSwitch {s}{{ ctx.lr, sw_old_, 0u, sw_sp_, sw_lr_, 1u, 0u, 0u }}; '
                              f'PPC_STACK_SWITCH({s}); return; }}   // task switch (blr)')
                    return True
                self.emit(f'{{ PPCStackSwitch {s}{{ ctx.ctr, sw_old_, {self.pc(a + 4)}, sw_sp_, sw_lr_, 1u, 0u, 0u }}; '
                          f'PPC_STACK_SWITCH({s}); if ({s}.how) return; }}   // task switch (bctr)')
                if self.inside(a + 4):
                    return False
                self.emit(self.tailcall(a + 4))
                return True
        kind = getattr(self.rc, 'dyn', {}).get(a)
        if kind:
            return self.dyn_insn(a, i, kind)
        op = i.op
        e = self.emit
        R = self.r
        nxt = a + 4

        # ------------------------------------------------------ branches
        if op == 'b':
            t = ((i.li if i.aa else a + i.li) & 0xFFFFFFFF)
            if self.in_cave(a) and not self.in_cave(t):
                t = self.translate(t)   # a Gecko code branching into the game's code
            if i.lk:
                if t == nxt:
                    e(f'ctx.lr = {self.pc(nxt)};')
                    return False
                if self.in_cave(t) and self.cave_words.get(t) == 0x4E800021:
                    # a Gecko code finding its own data: "bl X" to a "blrl" at X comes straight
                    # back with lr = X + 4, the data after it (the program puts the codes'
                    # words at their cave addresses: PPCRegionCode caves)
                    e(f'ctx.lr = {h(t + 4)};   // bl to blrl: the address of the code\'s data')
                    return False
                if self.in_cave(t):
                    # a routine of the code itself: its blr comes back here (bclr below)
                    e(f'ctx.lr = {self.pc(nxt)}; goto gk_{t:X};')
                    return True
                if self.local_call(a, t):
                    # a routine of this function itself (find_local_routines)
                    e(f'ctx.lr = {self.pc(nxt)}; goto {self.lname(t)};')
                    return True
                if self.rc.is_func(t):
                    self.call(t, nxt)
                else:
                    e(f'ctx.lr = {self.pc(nxt)}; PPC_CALL_INDIRECT({self.pc(t)});')
                return False
            e(self.goto(a, t))
            return True
        if op == 'bc':
            t = ((i.bd if i.aa else a + i.bd) & 0xFFFFFFFF)
            if self.in_cave(a) and not self.in_cave(t):
                t = self.translate(t)
            pre, c = self.cond(i.bo, i.bi)
            if i.lk:
                if self.local_call(a, t):
                    e(f'{pre}if ({c}) {{ ctx.lr = {self.pc(nxt)}; goto {self.lname(t)}; }}')
                    return False
                if self.rc.is_func(t):
                    self.calls.add(t)
                    e(f'{pre}if ({c}) {{ ctx.lr = {self.pc(nxt)}; {self.rc.fname(t)}(ctx, base); }}')
                else:
                    e(f'{pre}if ({c}) {{ ctx.lr = {self.pc(nxt)}; PPC_CALL_INDIRECT({self.pc(t)}); }}')
                return False
            if c == 'true':
                e(pre + self.goto(a, t))
                return True
            e(f'{pre}if ({c}) {self.goto(a, t)}')
            return False
        if op == 'bclr':
            pre, c = self.cond(i.bo, i.bi)
            if i.lk:
                if a in getattr(self, 'table_calls', ()):
                    # a call to a handler from a table in a function that can itself return
                    # past its caller (find_table_calls: Animal Crossing's NES main loop,
                    # whose 6502 instruction handlers never come back; they go on to the next
                    # instruction and, at the end of the frame, to the epilogue). A callee
                    # that comes back with another LR finished that way: return too, as after
                    # a bctrl and a call to an unwinder (FuncGen.call)
                    e(f'{pre}if ({c}) {{ uint32_t t_ = ctx.lr; ctx.lr = {self.pc(nxt)}; PPC_CALL_INDIRECT(t_); '
                      f'if (ctx.lr != {self.pc(nxt)}) [[unlikely]] return; }}')
                    return False
                e(f'{pre}if ({c}) {{ uint32_t t_ = ctx.lr; ctx.lr = {self.pc(nxt)}; PPC_CALL_INDIRECT(t_); }}')
                return False
            if a in getattr(self, 'lr_jumps', ()):
                # LR isn't this function's return address here (find_lr_jumps): the code goes
                # on there, as the CPU would, until it comes back to the address this function
                # returns to (runtime/cpu/cpu.cpp ppc_lr_jump); then this returns too
                kind, v = self.lr_jumps[a][:2]
                if kind == 'table':
                    # a handler from a table (lr_jump_kind 'table'), maybe on a condition
                    # (bltlr): the same jump when the condition holds, else the next instruction
                    what = f'table r{v} + r{self.lr_jumps[a][2]}'
                    if c != 'true':
                        e(f'{pre}if ({c}) {{ ppc_lr_jump(ctx, base, entry_lr_); return; }}   // blr as a jump (LR = {what})')
                        return False
                    e(f'{pre}{{ ppc_lr_jump(ctx, base, entry_lr_); return; }}   // blr as a jump (LR = {what})')
                    return True
                what = f'{h(v)}' if kind == 'const' else f'r{v} as entered'
                e(f'{{ ppc_lr_jump(ctx, base, entry_lr_); return; }}   // blr as a jump (LR = {what})')
                return True
            # inside a Gecko code with routines of its own: a return to one of its calls goes
            # back there (the calls set lr to their next instruction), anything else returns
            back = ''.join(f'if (ctx.lr == {h(r)}) goto gk_{r:X}; ' for r in sorted(self.cave_returns)
                           if self.in_cave(a) and self.same_cave(a, r))
            # back into this function, to a call of a routine of its own (find_local_routines)
            if not self.in_cave(a):
                back += ''.join(f'if (ctx.lr == {self.pc(r)}) goto {self.lname(r)}; ' for r in sorted(self.local_rets))
            if c == 'true':
                e(pre + (f'{{ {back}return; }}' if back else 'return;'))
                return True
            e(f'{pre}if ({c}) {{ {back}return; }}' if back else f'{pre}if ({c}) return;')
            return False
        if op == 'bcctr':
            pre, c = self.cond(i.bo, i.bi)
            if i.lk:
                # bctrl used as a jump: a plugin "calls" the rest of a function it hooked,
                # whose epilogue returns to that function's caller, not here. The lr it
                # leaves says so: return too (runtime/cpu/cpu.cpp ppc_patch_site)
                e(f'{pre}if ({c}) {{ ctx.lr = {self.pc(nxt)}; PPC_CALL_INDIRECT(ctx.ctr); '
                  f'if (ctx.lr != {self.pc(nxt)}) [[unlikely]] return; }}')
                return False
            t = self.cave_ctr_target(a)
            if t is not None and c == 'true' and (self.inside(t) or self.rc.is_func(t)):
                # a Gecko code jumping back into the game's code by address (lis/ori/mtctr/
                # bctr): often into the middle of the function it hooks, which only a label
                # reaches (an indirect jump there would run the interpreter)
                e(f'ctx.ctr = {self.pc(t)}; ' + self.goto(a, t))
                return True
            if a in self.jt:
                # cases by offset from the function start: the same in every release
                lines = [f'switch (ctx.ctr - {self.pc(self.start)}) {{']
                for t in sorted(set(self.jt[a])):
                    lines.append(f'\tcase {h(t - self.start)}: {self.goto(a, t)}')
                lines.append(f'\tdefault: {{ PPC_CALL_INDIRECT(ctx.ctr); return; }}')
                lines.append('\t}')
                body = '\n\t'.join(lines)
                if c != 'true':
                    e(f'{pre}if ({c}) {{\n\t{body}\n\t}}')
                    return False
                e(pre + body)
                return True
            if c == 'true':
                e(pre + '{ PPC_CALL_INDIRECT(ctx.ctr); return; }')
                return True
            e(f'{pre}if ({c}) {{ PPC_CALL_INDIRECT(ctx.ctr); return; }}')
            return False
        if op == 'rfi':
            e('ppc_rfi(ctx, base); return;')
            return True
        if op == 'sc':
            e(f'ppc_sc(ctx, base, {h(a)});')
            return False

        # ------------------------------------------------------ integer arith
        d, A, B = i.rd, i.ra, i.rb
        rc = i.rc
        if op == 'addi':
            if A == 0:
                e(f'{R(d)} = {h(i.simm)};')
            else:
                e(f'{R(d)} = {R(A)} + {h(i.simm)};')
            return False
        if op == 'addis':
            v = (i.simm << 16) & 0xFFFFFFFF
            if A == 0:
                e(f'{R(d)} = {h(v)};')
            else:
                e(f'{R(d)} = {R(A)} + {h(v)};')
            return False
        if op in ('addic', 'addic.'):
            e(f'{{ uint64_t t_ = (uint64_t){R(A)} + {h(i.simm)}u; {R(d)} = (uint32_t)t_; ctx.xer_ca = (uint8_t)(t_ >> 32); }}')
            if op == 'addic.':
                self.cr_record(R(d))
            return False
        if op == 'subfic':
            e(f'{{ uint64_t t_ = (uint64_t)(uint32_t)~{R(A)} + {h(i.simm)}u + 1; {R(d)} = (uint32_t)t_; ctx.xer_ca = (uint8_t)(t_ >> 32); }}')
            return False
        if op == 'mulli':
            # (unsigned: the low 32 bits are the same, and a signed overflow is undefined in C++)
            e(f'{R(d)} = (uint32_t)({R(A)} * (uint32_t){i.simm});')
            return False
        if op in ('cmpi', 'cmpli', 'cmp', 'cmpl'):
            f_ = i.crfd
            if op == 'cmpi':
                e(f'PPC_CMPS({f_}, (int32_t){R(A)}, {i.simm});')
            elif op == 'cmpli':
                e(f'PPC_CMPU({f_}, {R(A)}, {h(i.uimm)}u);')
            elif op == 'cmp':
                e(f'PPC_CMPS({f_}, (int32_t){R(A)}, (int32_t){R(B)});')
            else:
                e(f'PPC_CMPU({f_}, {R(A)}, {R(B)});')
            return False

        S = i.rs
        if op in ('ori', 'oris', 'xori', 'xoris', 'andi.', 'andis.'):
            v = i.uimm << 16 if op.endswith('is') or op == 'andis.' else i.uimm
            o = {'ori': '|', 'oris': '|', 'xori': '^', 'xoris': '^', 'andi.': '&', 'andis.': '&'}[op]
            if o == '|' and v == 0 and S == A:
                e('PPC_NOP();')
                return False
            e(f'{R(A)} = {R(S)} {o} {h(v)};')
            if op.startswith('and'):
                self.cr_record(R(A))
            return False
        if op in ('rlwinm', 'rlwimi', 'rlwnm'):
            m = mask32(i.mb, i.me)
            if op == 'rlwnm':
                rot = f'ppc_rotl32({R(S)}, {R(B)} & 31)'
            else:
                rot = f'ppc_rotl32({R(S)}, {i.sh})' if i.sh else R(S)
            if op == 'rlwimi':
                e(f'{R(A)} = ({rot} & {h(m)}) | ({R(A)} & {h(~m & 0xFFFFFFFF)});')
            else:
                if m == 0xFFFFFFFF:
                    e(f'{R(A)} = {rot};')
                else:
                    e(f'{R(A)} = {rot} & {h(m)};')
            if rc:
                self.cr_record(R(A))
            return False

        if op in ('add', 'subf', 'addc', 'subfc', 'adde', 'subfe', 'addze', 'subfze',
                  'addme', 'subfme', 'neg', 'mullw', 'mulhw', 'mulhwu', 'divw', 'divwu'):
            if op == 'add':
                e(f'{R(d)} = {R(A)} + {R(B)};')
            elif op == 'subf':
                e(f'{R(d)} = {R(B)} - {R(A)};')
            elif op == 'addc':
                e(f'{{ uint64_t t_ = (uint64_t){R(A)} + {R(B)}; {R(d)} = (uint32_t)t_; ctx.xer_ca = (uint8_t)(t_ >> 32); }}')
            elif op == 'subfc':
                e(f'{{ uint64_t t_ = (uint64_t)(uint32_t)~{R(A)} + {R(B)} + 1; {R(d)} = (uint32_t)t_; ctx.xer_ca = (uint8_t)(t_ >> 32); }}')
            elif op == 'adde':
                e(f'{{ uint64_t t_ = (uint64_t){R(A)} + {R(B)} + ctx.xer_ca; {R(d)} = (uint32_t)t_; ctx.xer_ca = (uint8_t)(t_ >> 32); }}')
            elif op == 'subfe':
                e(f'{{ uint64_t t_ = (uint64_t)(uint32_t)~{R(A)} + {R(B)} + ctx.xer_ca; {R(d)} = (uint32_t)t_; ctx.xer_ca = (uint8_t)(t_ >> 32); }}')
            elif op == 'addze':
                e(f'{{ uint64_t t_ = (uint64_t){R(A)} + ctx.xer_ca; {R(d)} = (uint32_t)t_; ctx.xer_ca = (uint8_t)(t_ >> 32); }}')
            elif op == 'subfze':
                e(f'{{ uint64_t t_ = (uint64_t)(uint32_t)~{R(A)} + ctx.xer_ca; {R(d)} = (uint32_t)t_; ctx.xer_ca = (uint8_t)(t_ >> 32); }}')
            elif op == 'addme':
                e(f'{{ uint64_t t_ = (uint64_t){R(A)} + ctx.xer_ca + 0xFFFFFFFFull; {R(d)} = (uint32_t)t_; ctx.xer_ca = (uint8_t)(t_ >> 32); }}')
            elif op == 'subfme':
                e(f'{{ uint64_t t_ = (uint64_t)(uint32_t)~{R(A)} + ctx.xer_ca + 0xFFFFFFFFull; {R(d)} = (uint32_t)t_; ctx.xer_ca = (uint8_t)(t_ >> 32); }}')
            elif op == 'neg':
                e(f'{R(d)} = (uint32_t)(0u - {R(A)});')   # (0x80000000 stays itself, no signed overflow)
            elif op == 'mullw':
                e(f'{R(d)} = (uint32_t)({R(A)} * {R(B)});')   # (low 32 bits: unsigned, no signed overflow)
            elif op == 'mulhw':
                e(f'{R(d)} = (uint32_t)(((int64_t)(int32_t){R(A)} * (int64_t)(int32_t){R(B)}) >> 32);')
            elif op == 'mulhwu':
                e(f'{R(d)} = (uint32_t)(((uint64_t){R(A)} * (uint64_t){R(B)}) >> 32);')
            elif op == 'divw':
                e(f'{R(d)} = ppc_divw({R(A)}, {R(B)});')
            elif op == 'divwu':
                e(f'{R(d)} = ppc_divwu({R(A)}, {R(B)});')
            if i.oe:
                e(f'/* OE ignored */')
            if rc:
                self.cr_record(R(d))
            return False

        if op in ('and', 'or', 'xor', 'nand', 'nor', 'eqv', 'andc', 'orc', 'slw', 'srw',
                  'sraw', 'srawi', 'cntlzw', 'extsb', 'extsh'):
            if op == 'or' and S == B:
                if S == A:
                    e('PPC_NOP();')
                else:
                    e(f'{R(A)} = {R(S)};')
            elif op in ('and', 'or', 'xor'):
                o = {'and': '&', 'or': '|', 'xor': '^'}[op]
                e(f'{R(A)} = {R(S)} {o} {R(B)};')
            elif op == 'nand':
                e(f'{R(A)} = ~({R(S)} & {R(B)});')
            elif op == 'nor':
                e(f'{R(A)} = ~({R(S)} | {R(B)});')
            elif op == 'eqv':
                e(f'{R(A)} = ~({R(S)} ^ {R(B)});')
            elif op == 'andc':
                e(f'{R(A)} = {R(S)} & ~{R(B)};')
            elif op == 'orc':
                e(f'{R(A)} = {R(S)} | ~{R(B)};')
            elif op == 'slw':
                e(f'{R(A)} = ({R(B)} & 0x20) ? 0 : ({R(S)} << ({R(B)} & 31));')
            elif op == 'srw':
                e(f'{R(A)} = ({R(B)} & 0x20) ? 0 : ({R(S)} >> ({R(B)} & 31));')
            elif op == 'sraw':
                e(f'{R(A)} = ppc_sraw(ctx, {R(S)}, {R(B)});')
            elif op == 'srawi':
                n = i.sh
                if n == 0:
                    e(f'{R(A)} = {R(S)}; ctx.xer_ca = 0;')
                else:
                    e(f'{{ uint32_t s_ = {R(S)}; ctx.xer_ca = ((int32_t)s_ < 0) && (s_ & {h((1 << n) - 1)}); {R(A)} = (uint32_t)((int32_t)s_ >> {n}); }}')
            elif op == 'cntlzw':
                e(f'{R(A)} = ppc_cntlzw({R(S)});')
            elif op == 'extsb':
                e(f'{R(A)} = (uint32_t)(int32_t)(int8_t){R(S)};')
            elif op == 'extsh':
                e(f'{R(A)} = (uint32_t)(int32_t)(int16_t){R(S)};')
            if rc:
                self.cr_record(R(A))
            return False

        # ------------------------------------------------------ loads / stores
        p = i.w >> 26
        if 32 <= p <= 45 or 48 <= p <= 55:
            upd = op.endswith('u')
            base_op = op[:-1] if upd else op
            if A == 0:
                ea = h(i.simm)
            elif i.simm:
                ea = f'{R(A)} + {h(i.simm)}'
            else:
                ea = R(A)
            # (a hardware register through a base register built just before: hw_target)
            return self.ldst(base_op, upd, d, A, ea, hw=self.hw_target(a, base_op, A, i.simm),
                             fwd=(getattr(self, 'fwd', None) or {}).get(a))
        if p == 31 and op in X_LDST:
            base_op, upd = X_LDST[op]
            ea = f'{R(A)} + {R(B)}' if A else R(B)
            return self.ldst(base_op, upd, d, A, ea, idx_base=(A if A else B))
        if op == 'lmw':
            ea = f'{self.ra0(A)} + {h(i.simm)}'
            e(f'ea = {ea};')
            for k, reg in enumerate(range(d, 32)):
                e(f'{R(reg)} = {self.ld(4, f"ea + {4 * k}", A)};')
            return False
        if op == 'stmw':
            ea = f'{self.ra0(A)} + {h(i.simm)}'
            e(f'ea = {ea};')
            for k, reg in enumerate(range(d, 32)):
                e(self.st(4, f'ea + {4 * k}', R(reg), A))
            return False
        if op == 'lswi':
            e(f'ppc_lswi(ctx, base, {self.xa(self.ra0(A), False)}, {d}, {i.nb});')
            return False
        if op == 'stswi':
            e(f'ppc_stswi(ctx, base, {self.xa(self.ra0(A), True)}, {d}, {i.nb});')
            return False
        if op == 'lswx':
            e(f'ppc_lswx(ctx, base, {self.xa(f"{self.ra0(A)} + {R(B)}", False)}, {d});')
            return False
        if op == 'stswx':
            e(f'ppc_stswx(ctx, base, {self.xa(f"{self.ra0(A)} + {R(B)}", True)}, {d});')
            return False
        if op == 'lwarx':
            e(f'ea = {self.ra0(A)} + {R(B)}; ctx.reserve = 1; ctx.reserve_addr = ea; {R(d)} = {self.ld(4, "ea", -1)};')
            return False
        if op == 'stwcx.':
            e(f'ea = {self.ra0(A)} + {R(B)}; {self.st(4, "ea", R(S), -1)} ctx.cr[0] = 0; ctx.cr[1] = 0; ctx.cr[2] = 1; ctx.cr[3] = ctx.xer_so; ctx.reserve = 0;')
            return False

        # paired single loads/stores
        if op in ('psq_l', 'psq_lu', 'psq_st', 'psq_stu'):
            ea = f'{self.ra0(A)} + {h(i.ps_d)}' if not (op.endswith('u')) else f'{R(A)} + {h(i.ps_d)}'
            e(f'ea = {ea};')
            if op.startswith('psq_l'):
                e(f'{self.psq("load")}(ctx, base, {self.xa_psq("ea", False)}, {i.ps_w}, {i.ps_i}, {d});')
            else:
                e(f'{self.psq("store")}(ctx, base, {self.xa_psq("ea", True)}, {i.ps_w}, {i.ps_i}, {d});')
            if op.endswith('u'):
                e(f'{R(A)} = ea;')
            return False
        if op in ('psq_lx', 'psq_lux', 'psq_stx', 'psq_stux'):
            upd = op.endswith('ux')
            ea = f'{R(A)} + {R(B)}' if (A or upd) else R(B)
            e(f'ea = {ea};')
            if op.startswith('psq_l'):
                e(f'{self.psq("load")}(ctx, base, {self.xa_psq("ea", False)}, {i.psx_w}, {i.psx_i}, {d});')
            else:
                e(f'{self.psq("store")}(ctx, base, {self.xa_psq("ea", True)}, {i.psx_w}, {i.psx_i}, {d});')
            if upd:
                e(f'{R(A)} = ea;')
            return False

        # ------------------------------------------------------ cache / sync
        if op == 'icbi':
            # changed code made live: the runtime looks for a patch (cpu.cpp ppc_icbi)
            e(f'ppc_icbi(base, {self.ra0(A)} + {R(B)});')
            return False
        if op in ('tlbie', 'tlbia') and self.mmu:
            e(f'ppc_tlbie(ctx); // {op}: the paging game changed its page table')
            return False
        if op == 'dcbf' and not self.mmu:
            # changed code made live, as Dolphin's dcbf drops its JIT blocks there (runtime
            # ppc_context.h ppc_dcbf: Monster House / Scooby-Doo load code and only dcbf it).
            # Not for the paging games (needs_mmu): their virtual addresses would have to be
            # translated, which can page-fault; none of them is known to need it
            e(f'ppc_dcbf(base, {self.ra0(A)} + {R(B)});')
            return False
        if op in ('dcbf', 'dcbst', 'dcbt', 'dcbtst', 'sync', 'isync', 'eieio',
                  'tlbie', 'tlbsync', 'tlbia', 'eciwx', 'ecowx'):
            e(f'PPC_NOP(); // {op}')
            return False
        if op == 'dcbi':
            e(f'ppc_dcbi(base, {self.ra0(A)} + {R(B)});')
            return False
        if op in ('dcbz', 'dcbz_l'):
            if self.low_dcbz:
                # (low_dcbz_hack: not into 0x80000000-0x80007FFF, as Dolphin's interpreter)
                e(f'{{ uint32_t dz = {self.ra0(A)} + {R(B)}; '
                  f'if (dz - 0x80000000u >= 0x8000u) ppc_dcbz(base, {self.xa("dz", True)}); }}')
            else:
                e(f'ppc_dcbz(base, {self.xa(f"{self.ra0(A)} + {R(B)}", True)});')
            return False

        # ------------------------------------------------------ SPR / MSR / CR
        if op == 'mfspr':
            n = i.spr
            if n == SPR_LR:
                e(f'{R(d)} = ctx.lr;')
            elif n == SPR_CTR:
                e(f'{R(d)} = ctx.ctr;')
            elif n == SPR_XER:
                e(f'{R(d)} = ppc_get_xer(ctx);')
            elif GQR0 <= n < GQR0 + 8:
                e(f'{R(d)} = ctx.gqr[{n - GQR0}];')
            else:
                e(f'{R(d)} = ppc_mfspr(ctx, {n});')
            return False
        if op == 'mtspr':
            n = i.spr
            if n == SPR_LR:
                e(f'ctx.lr = {R(S)};')
            elif n == SPR_CTR:
                e(f'ctx.ctr = {R(S)};')
            elif n == SPR_XER:
                e(f'ppc_set_xer(ctx, {R(S)});')
            elif GQR0 <= n < GQR0 + 8:
                e(f'ctx.gqr[{n - GQR0}] = {R(S)};')
            else:
                e(f'ppc_mtspr(ctx, base, {n}, {R(S)});')
            return False
        if op == 'mftb':
            e(f'{R(d)} = ppc_mftb(ctx, {i.tbr});')
            return False
        if op == 'mfmsr':
            e(f'{R(d)} = ctx.msr;')
            return False
        if op == 'mtmsr':
            e(f'ppc_mtmsr(ctx, base, {R(S)});')
            return False
        # The paging games (needs_mmu) use the CPU's segment registers, shared by every thread
        # (runtime/cpu/cpu.cpp g_cpuSr), as pseudo SPRs 0x10000 + n: a thread started after
        # the game set them must translate with them too (TimeSplitters: Future Perfect).
        # ppc_mtspr also empties the translation cache. Other games keep ctx.sr as before.
        if self.mmu and op in ('mfsr', 'mfsrin', 'mtsr', 'mtsrin'):
            n = f'{i.sr}' if op in ('mfsr', 'mtsr') else f'({R(B)} >> 28)'
            if op.startswith('mf'):
                e(f'{R(d)} = ppc_mfspr(ctx, 0x10000 + {n});')
            else:
                e(f'ppc_mtspr(ctx, base, 0x10000 + {n}, {R(S)});')
            return False
        if op == 'mfsr':
            e(f'{R(d)} = ctx.sr[{i.sr}];')
            return False
        if op == 'mtsr':
            e(f'ctx.sr[{i.sr}] = {R(S)};')
            return False
        if op == 'mfsrin':
            e(f'{R(d)} = ctx.sr[{R(B)} >> 28];')
            return False
        if op == 'mtsrin':
            e(f'ctx.sr[{R(B)} >> 28] = {R(S)};')
            return False
        if op == 'mfcr':
            e(f'{R(d)} = ppc_get_cr(ctx);')
            return False
        if op == 'mtcrf':
            if i.crm == 0xFF:
                e(f'ppc_set_cr(ctx, {R(S)});')
            else:
                e(f'ppc_mtcrf(ctx, {R(S)}, {h(i.crm)});')
            return False
        if op == 'mcrf':
            df, sf = i.crfd, i.crfs
            e(f'memcpy(&ctx.cr[{4 * df}], &ctx.cr[{4 * sf}], 4);')
            return False
        if op == 'mcrxr':
            df = i.crfd
            e(f'ctx.cr[{4 * df}] = ctx.xer_so; ctx.cr[{4 * df + 1}] = ctx.xer_ov; ctx.cr[{4 * df + 2}] = ctx.xer_ca; ctx.cr[{4 * df + 3}] = 0; ctx.xer_so = ctx.xer_ov = ctx.xer_ca = 0;')
            return False
        if op in ('crand', 'cror', 'crxor', 'crnand', 'crnor', 'creqv', 'crandc', 'crorc'):
            bd, ba, bb = i.crbd, i.crba, i.crbb
            ca, cb = f'ctx.cr[{ba}]', f'ctx.cr[{bb}]'
            expr = {
                'crand': f'{ca} & {cb}', 'cror': f'{ca} | {cb}', 'crxor': f'{ca} ^ {cb}',
                'crnand': f'!({ca} & {cb})', 'crnor': f'!({ca} | {cb})',
                'creqv': f'!({ca} ^ {cb})', 'crandc': f'{ca} & !{cb}', 'crorc': f'{ca} | !{cb}',
            }[op]
            if op == 'crxor' and ba == bb:
                expr = '0'
            if op == 'creqv' and ba == bb:
                expr = '1'
            e(f'ctx.cr[{bd}] = (uint8_t)({expr});')
            return False
        if op in ('tw', 'twi'):
            b_ = R(B) if op == 'tw' else h(i.simm)
            e(f'ppc_trap(ctx, base, {h(a)}, {i.to}, {R(A)}, {b_});')
            return False

        # ------------------------------------------------------ floating point
        if p in (59, 63):
            return self.fpu(a, i)
        if p == 4:
            return self.paired(a, i)

        e(f'if (ppc_illegal(ctx, base, {self.pc(a)}, {i.w}u, entry_lr_)) return;')
        return False

    def hw_ldst(self, op, d, breg, hw):
        """A load or store of a hardware register (hw_target: block, address): the block's
        accessor in the runtime, called directly (runtime/cpu/ppc_context.h PPC_HW, hw/mmio.cpp
        Lowered*). Only while ea is that address: on any way in the scan couldn't see (a jump
        into the middle of the function, tools/hot_entry.py) the access takes the generic path,
        so the result is the same either way."""
        blk, addr = hw
        size = HW_SIZES[op]
        acc = f'PPC_HW->{"read" if op[0] == "l" else "write"}{size * 8}[PPC_HW_{blk}]'
        cond = f'ea == {h(addr)}u'
        note = f'   // {blk} register, lowered'
        if op[0] == 'l':
            v = f'({cond} ? {acc}(ea) : {self.ld(size, "ea", breg)})'
            if op == 'lha':
                v = f'(uint32_t)(int32_t)(int16_t){v}'
            self.emit(f'{self.r(d)} = {v};{note}')
        else:
            self.emit(f'if ({cond}) {acc}(ea, {self.r(d)}); else {self.st(size, "ea", self.r(d), breg)}{note}')

    def ldst(self, op, upd, d, A, ea, idx_base=None, hw=None, fwd=None):
        e = self.emit
        R = self.r
        breg = A if idx_base is None else idx_base
        if upd and A == 0:
            breg = -1

        def loaded(v):
            # a load whose value the stores just before it hold (find_forwards: ('ld', cond,
            # value)): taken from them while they ran, from memory otherwise
            if fwd and fwd[0] == 'ld':
                return f'({fwd[1]} ? {fwd[2]} : {v})'
            return v
        e(f'ea = {ea};')
        if hw:
            self.hw_ldst(op, d, breg, hw)
        elif op == 'lwz':
            e(f'{R(d)} = {loaded(self.ld(4, "ea", breg))};')
        elif op == 'lhz':
            e(f'{R(d)} = {self.ld(2, "ea", breg)};')
        elif op == 'lha':
            e(f'{R(d)} = {self.ld(2, "ea", breg, signed=True)};')
        elif op == 'lbz':
            e(f'{R(d)} = {self.ld(1, "ea", breg)};')
        elif op == 'stw':
            e(self.st(4, 'ea', R(d), breg))
        elif op == 'sth':
            e(self.st(2, 'ea', R(d), breg))
        elif op == 'stb':
            e(self.st(1, 'ea', R(d), breg))
        elif op == 'lwbrx':
            e(f'{R(d)} = ppc_bswap32({self.ld(4, "ea", breg)});')
        elif op == 'lhbrx':
            e(f'{R(d)} = ppc_bswap16((uint16_t){self.ld(2, "ea", breg)});')
        elif op == 'stwbrx':
            e(self.st(4, 'ea', f'ppc_bswap32({R(d)})', breg))
        elif op == 'sthbrx':
            e(self.st(2, 'ea', f'ppc_bswap16((uint16_t){R(d)})', breg))
        elif op == 'lfs':
            e(f'{{ double v_ = (double){self.mem("ldf32", "ea", False)}; ctx.f[{d}].f64 = v_; ctx.f[{d}].ps1 = v_; }}')
        elif op == 'lfd':
            e(f'ctx.f[{d}].u64 = {loaded(self.mem("ld64", "ea", False))};')
        elif op == 'stfs':
            e(f'{self.mem("stf32", "ea", True, "(float)ctx.f[" + str(d) + "].f64")};')
        elif op == 'stfd':
            e(f'{self.mem("st64", "ea", True, "ctx.f[" + str(d) + "].u64")};')
        elif op == 'stfiwx':
            e(f'{self.mem("st32", "ea", True, "(uint32_t)ctx.f[" + str(d) + "].u64")};')
        else:
            raise ValueError(op)
        if fwd and fwd[0] == 'st':
            # a store a later load takes its value from (find_forwards): the value stored, and
            # that it ran (the store itself is above: memory stays the same)
            e(f'fw{fwd[1]}_ = {fwd[2]}; fwk{fwd[1]}_ = true;   // (stack slot forwarding)')
        if upd:
            e(f'{R(A)} = ea;')
        return False

    def fpu(self, a, i):
        e = self.emit
        op = i.op
        d, A, B, C = i.frd, i.fra, i.frb, i.frc
        F = self.fr
        single = (i.w >> 26) == 59
        # (the operation, its operands in the PowerPC's NaN order, and whether the result is
        # negated after: fnmadd / fnmsub)
        arith = {
            'fadd': (f'{F(A)} + {F(B)}', (A, B), False), 'fsub': (f'{F(A)} - {F(B)}', (A, B), False),
            'fmul': (f'{F(A)} * {F(C)}', (A, C), False), 'fdiv': (f'{F(A)} / {F(B)}', (A, B), False),
            'fmadd': (f'{F(A)} * {F(C)} + {F(B)}', (A, B, C), False),
            'fmsub': (f'{F(A)} * {F(C)} - {F(B)}', (A, B, C), False),
            'fnmadd': (f'{F(A)} * {F(C)} + {F(B)}', (A, B, C), True),
            'fnmsub': (f'{F(A)} * {F(C)} - {F(B)}', (A, B, C), True),
            'fsqrt': (f'sqrt({F(B)})', (B,), False),
        }
        base_op = op[:-1] if single else op
        # FPRF after the result, for games that read it (needs_fprf): single results are
        # classified as floats (a tiny single is subnormal), like Dolphin's UpdateFPRFSingle
        fprf_s = f'PPC_FPRF_S(ctx.f[{d}].f64);' if self.fprf else ''
        fprf_d = f'PPC_FPRF_D(ctx.f[{d}].f64);' if self.fprf else ''
        # a division by zero (needs_div_by_zero): FPSCR ZX, and with ZE the result isn't
        # written, as Dolphin's fdivx / fresx / frsqrtex (b zero, a a number other than zero:
        # 0/0 and NaN/0 are invalid operations, not divisions by zero)
        if base_op in arith or op in ('fres', 'frsqrte'):
            guard = None
            if self.div_zero and base_op == 'fdiv':
                guard = f'{F(B)} != 0.0 || {F(A)} != {F(A)} || {F(A)} == 0.0 || ppc_zero_divide(ctx, base, {self.pc(a)})'
            elif self.div_zero and op in ('fres', 'frsqrte'):
                guard = f'{F(B)} != 0.0 || ppc_zero_divide(ctx, base, {self.pc(a)})'
            if guard:
                e(f'if ({guard}) {{')
            if base_op in arith:
                core, ops, neg = arith[base_op]
                if self.accurate_nans:
                    # the PowerPC's NaN result (needs_accurate_nans); a NaN isn't negated after
                    ops = [F(o) for o in ops] + [F(ops[-1])] * (3 - len(ops))
                    core = f'ppc_nan_result({core}, {", ".join(ops)})'
                    ex = f'[](double v) {{ return v == v ? -v : v; }}({core})' if neg else core
                else:
                    ex = f'-({core})' if neg else core
                if single:
                    e(f'{{ double v_ = (double)(float)({ex}); ctx.f[{d}].f64 = v_; ctx.f[{d}].ps1 = v_; }}{fprf_s}')
                else:
                    e(f'{F(d)} = {ex};{fprf_d}')
            elif op == 'fres':
                e(f'{{ double v_ = ppc_fres({F(B)}); ctx.f[{d}].f64 = v_; ctx.f[{d}].ps1 = v_; }}{fprf_s}')
            else:   # frsqrte
                e(f'{F(d)} = ppc_frsqrte({F(B)});{fprf_d}')
            if guard:
                e('}')
        elif op == 'fsel':
            e(f'{F(d)} = ({F(A)} >= 0.0) ? {F(C)} : {F(B)};')
        elif op in ('fcmpu', 'fcmpo'):
            e(f'PPC_FCMP({i.crfd}, {F(A)}, {F(B)});')
            return False
        elif op == 'frsp':
            e(f'{{ double v_ = (double)(float){F(B)}; ctx.f[{d}].f64 = v_; ctx.f[{d}].ps1 = v_; }}{fprf_s}')
        elif op == 'fctiw':
            e(f'ctx.f[{d}].u64 = ppc_fctiw(ctx, {F(B)});')
        elif op == 'fctiwz':
            e(f'ctx.f[{d}].u64 = ppc_fctiwz({F(B)});')
        elif op == 'fmr':
            e(f'ctx.f[{d}].u64 = ctx.f[{B}].u64;')
        elif op == 'fneg':
            e(f'ctx.f[{d}].u64 = ctx.f[{B}].u64 ^ 0x8000000000000000ull;')
        elif op == 'fabs':
            e(f'ctx.f[{d}].u64 = ctx.f[{B}].u64 & 0x7FFFFFFFFFFFFFFFull;')
        elif op == 'fnabs':
            e(f'ctx.f[{d}].u64 = ctx.f[{B}].u64 | 0x8000000000000000ull;')
        elif op == 'mffs':
            e(f'ctx.f[{d}].u64 = 0xFFF8000000000000ull | ctx.fpscr;')
        elif op == 'mtfsf':
            e(f'ppc_mtfsf(ctx, {h(i.fm)}, (uint32_t)ctx.f[{B}].u64);')
        elif op == 'mtfsb0':
            e(f'ctx.fpscr &= ~(0x80000000u >> {d});')
        elif op == 'mtfsb1':
            e(f'ctx.fpscr |= (0x80000000u >> {d});')
        elif op == 'mtfsfi':
            imm = (i.w >> 12) & 15
            sh = 28 - 4 * i.crfd
            e(f'ctx.fpscr = (ctx.fpscr & ~(0xFu << {sh})) | ({imm}u << {sh});')
        elif op == 'mcrfs':
            sf = i.crfs
            df = i.crfd
            sh = 28 - 4 * sf
            e(f'{{ uint32_t v_ = (ctx.fpscr >> {sh}) & 0xF; ctx.cr[{4 * df}] = (v_ >> 3) & 1; ctx.cr[{4 * df + 1}] = (v_ >> 2) & 1; ctx.cr[{4 * df + 2}] = (v_ >> 1) & 1; ctx.cr[{4 * df + 3}] = v_ & 1; }}')
            return False
        else:
            e(f'if (ppc_illegal(ctx, base, {self.pc(a)}, {i.w}u, entry_lr_)) return;')
            return False
        if i.rc:
            e('PPC_CR1();')
        return False

    def paired(self, a, i):
        e = self.emit
        op = i.op
        d, A, B, C = i.frd, i.fra, i.frb, i.frc
        a0, a1 = f'ctx.f[{A}].f64', f'ctx.f[{A}].ps1'
        b0, b1 = f'ctx.f[{B}].f64', f'ctx.f[{B}].ps1'
        c0, c1 = f'ctx.f[{C}].f64', f'ctx.f[{C}].ps1'

        # the arithmetic ones set FPRF from the first result, as Dolphin does (needs_fprf)
        fprf = (f'PPC_FPRF_S(ctx.f[{d}].f64);' if self.fprf and op in (
            'ps_add', 'ps_sub', 'ps_mul', 'ps_div', 'ps_madd', 'ps_msub', 'ps_nmadd', 'ps_nmsub',
            'ps_muls0', 'ps_muls1', 'ps_madds0', 'ps_madds1', 'ps_sum0', 'ps_sum1', 'ps_res',
            'ps_rsqrte') else '')

        def setps(x0, x1, rnd=True):
            if rnd:
                e(f'{{ double p0_ = (double)(float)({x0}); double p1_ = (double)(float)({x1}); ctx.f[{d}].f64 = p0_; ctx.f[{d}].ps1 = p1_; }}{fprf}')
            else:
                e(f'{{ double p0_ = {x0}; double p1_ = {x1}; ctx.f[{d}].f64 = p0_; ctx.f[{d}].ps1 = p1_; }}{fprf}')

        def nan(x, *ops, neg=False):
            """One slot's result: x as it is, or with the PowerPC's NaN result for the games
            that need it (needs_accurate_nans; operands in its order: frA, frB, frC), negated
            after when neg (a NaN isn't), as the scalar ones in fpu()"""
            if not self.accurate_nans:
                return f'-({x})' if neg else x
            ops = list(ops) + [ops[-1]] * (3 - len(ops))
            core = f'ppc_nan_result({x}, {", ".join(ops)})'
            return f'[](double v) {{ return v == v ? -v : v; }}({core})' if neg else core

        # a division by zero in either slot (needs_div_by_zero): FPSCR ZX, as Dolphin's ps_div,
        # ps_res and ps_rsqrte (which write their results whatever ZE says)
        if self.div_zero and op == 'ps_div':
            e(f'if (({b0} == 0.0 && {a0} == {a0} && {a0} != 0.0) || ({b1} == 0.0 && {a1} == {a1} && {a1} != 0.0)) '
              f'(void)ppc_zero_divide(ctx, base, {self.pc(a)});')
        elif self.div_zero and op in ('ps_res', 'ps_rsqrte'):
            e(f'if ({b0} == 0.0 || {b1} == 0.0) (void)ppc_zero_divide(ctx, base, {self.pc(a)});')

        if op == 'ps_add':
            setps(nan(f'{a0} + {b0}', a0, b0), nan(f'{a1} + {b1}', a1, b1))
        elif op == 'ps_sub':
            setps(nan(f'{a0} - {b0}', a0, b0), nan(f'{a1} - {b1}', a1, b1))
        elif op == 'ps_mul':
            setps(nan(f'{a0} * {c0}', a0, c0), nan(f'{a1} * {c1}', a1, c1))
        elif op == 'ps_div':
            setps(nan(f'{a0} / {b0}', a0, b0), nan(f'{a1} / {b1}', a1, b1))
        elif op == 'ps_madd':
            setps(nan(f'{a0} * {c0} + {b0}', a0, b0, c0), nan(f'{a1} * {c1} + {b1}', a1, b1, c1))
        elif op == 'ps_msub':
            setps(nan(f'{a0} * {c0} - {b0}', a0, b0, c0), nan(f'{a1} * {c1} - {b1}', a1, b1, c1))
        elif op == 'ps_nmadd':
            setps(nan(f'{a0} * {c0} + {b0}', a0, b0, c0, neg=True), nan(f'{a1} * {c1} + {b1}', a1, b1, c1, neg=True))
        elif op == 'ps_nmsub':
            setps(nan(f'{a0} * {c0} - {b0}', a0, b0, c0, neg=True), nan(f'{a1} * {c1} - {b1}', a1, b1, c1, neg=True))
        elif op == 'ps_muls0':
            setps(nan(f'{a0} * {c0}', a0, c0), nan(f'{a1} * {c0}', a1, c0))
        elif op == 'ps_muls1':
            setps(nan(f'{a0} * {c1}', a0, c1), nan(f'{a1} * {c1}', a1, c1))
        elif op == 'ps_madds0':
            setps(nan(f'{a0} * {c0} + {b0}', a0, b0, c0), nan(f'{a1} * {c0} + {b1}', a1, b1, c0))
        elif op == 'ps_madds1':
            setps(nan(f'{a0} * {c1} + {b0}', a0, b0, c1), nan(f'{a1} * {c1} + {b1}', a1, b1, c1))
        elif op == 'ps_sum0':
            setps(nan(f'{a0} + {b1}', a0, b1), c1)
        elif op == 'ps_sum1':
            setps(c0, nan(f'{a0} + {b1}', a0, b1))
        elif op == 'ps_sel':
            setps(f'({a0} >= 0.0) ? {c0} : {b0}', f'({a1} >= 0.0) ? {c1} : {b1}', rnd=False)
        elif op == 'ps_res':
            setps(f'ppc_fres({b0})', f'ppc_fres({b1})', rnd=False)
        elif op == 'ps_rsqrte':
            setps(f'(double)(float)ppc_frsqrte({b0})', f'(double)(float)ppc_frsqrte({b1})', rnd=False)
        elif op == 'ps_mr':
            setps(b0, b1, rnd=False)
        elif op == 'ps_neg':
            setps(f'-{b0}', f'-{b1}', rnd=False)
        elif op == 'ps_abs':
            setps(f'fabs({b0})', f'fabs({b1})', rnd=False)
        elif op == 'ps_nabs':
            setps(f'-fabs({b0})', f'-fabs({b1})', rnd=False)
        elif op == 'ps_merge00':
            setps(a0, b0, rnd=False)
        elif op == 'ps_merge01':
            setps(a0, b1, rnd=False)
        elif op == 'ps_merge10':
            setps(a1, b0, rnd=False)
        elif op == 'ps_merge11':
            setps(a1, b1, rnd=False)
        elif op in ('ps_cmpu0', 'ps_cmpo0'):
            e(f'PPC_FCMP({i.crfd}, {a0}, {b0});')
            return False
        elif op in ('ps_cmpu1', 'ps_cmpo1'):
            e(f'PPC_FCMP({i.crfd}, {a1}, {b1});')
            return False
        elif op == 'dcbz_l':
            e(f'ppc_dcbz(base, {self.ra0(A)} + ctx.r[{B}]);')
            return False
        else:
            e(f'if (ppc_illegal(ctx, base, {self.pc(a)}, {i.w}u, entry_lr_)) return;')
            return False
        if i.rc:
            e('PPC_CR1();')
        return False


# Read-only test probes and instruction patches of the selected game (recipes/<console>/<game>/hooks.json):
# probes record a register, usually an object's address, into g_tasProbe[slot] before the
# instruction runs, for TAS-script telemetry (docs/tas.md), and change no guest state;
# patches replace an instruction with C++ (runtime-configurable tweaks).
PROBES, PATCHES = load_hooks()
# "blr"s that start a task on a new stack (hooks.json "stack_jumps"; FuncGen.insn)
STACK_JUMPS = load_stack_jumps()

X_LDST = {
    'lwzx': ('lwz', False), 'lwzux': ('lwz', True), 'lbzx': ('lbz', False), 'lbzux': ('lbz', True),
    'lhzx': ('lhz', False), 'lhzux': ('lhz', True), 'lhax': ('lha', False), 'lhaux': ('lha', True),
    'stwx': ('stw', False), 'stwux': ('stw', True), 'stbx': ('stb', False), 'stbux': ('stb', True),
    'sthx': ('sth', False), 'sthux': ('sth', True), 'lwbrx': ('lwbrx', False), 'lhbrx': ('lhbrx', False),
    'stwbrx': ('stwbrx', False), 'sthbrx': ('sthbrx', False), 'lfsx': ('lfs', False), 'lfsux': ('lfs', True),
    'lfdx': ('lfd', False), 'lfdux': ('lfd', True), 'stfsx': ('stfs', False), 'stfsux': ('stfs', True),
    'stfdx': ('stfd', False), 'stfdux': ('stfd', True), 'stfiwx': ('stfiwx', False),
}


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
    try:
        with open(path, 'r', newline='\n') as fp:
            if fp.read() == text:
                return False
    except FileNotFoundError:
        os.makedirs(os.path.dirname(path) or '.', exist_ok=True)   # fresh checkout
    with open(path, 'w', newline='\n') as fp:
        fp.write(text)
    return True


class Release:
    """One release's inputs: main.dol (and the HOME menu module, or the modules that take turns
    at one place), its functions, game addresses."""

    def __init__(self, region):
        self.region = region
        self.index = REGIONS.index(region)   # its g_ppcRelease value
        self.fprf = needs_fprf(region.game_id)
        self.div_zero = needs_div_by_zero(region.game_id)
        self.accurate_nans = needs_accurate_nans(region.game_id)
        self.low_dcbz = low_dcbz_hack(region.game_id)
        self.dol = Dol(region.dol())
        self.mmu = needs_mmu(region.game_id) or sets_page_table(region)
        self.funcs = json.load(open(region.out('functions.json')))
        self.main_funcs = [(f['start'], f['end']) for f in self.funcs]
        # return points longjmp-like jumps reached while the game was played (tools/
        # build_generated.py: out/<id>/return_points.json): each gets a continuation (write)
        rp_path = region.out('return_points.json')
        self.return_points = set(json.load(open(rp_path))) if os.path.exists(rp_path) else set()
        ovr_path = region.out('overrides.txt')
        overrides = open(ovr_path).read().split() if os.path.exists(ovr_path) else []
        # (the recipe's column, with what this release's own SDK search found that it lacks)
        # (the release's game addresses, the runtime's table; with the ready native layers'
        # functions for what is bound by name below: overrides and code mods' hooks, which the
        # runtime's table doesn't list, game_addrs.release_addrs native=True)
        self.addrs = release_addrs(region)
        self.bind_addrs = release_addrs(region, native=True)
        # (0: a name this release doesn't have; a release's other program has only the SDK's)
        at = {name: a for name, _, a in self.bind_addrs if a}
        self.overrides = {at[n]: n for n in overrides if n in at}
        self.probes = {at[n]: v for n, v in PROBES.items() if n in at}
        self.patches = {at[n]: v for n, v in PATCHES.items() if n in at}
        self.stack_jumps = {at[n] for n in STACK_JUMPS if n in at}
        self.inserts = self.load_inserts()
        # functions that can return past their caller (find_unwinders), but not the ones the
        # runtime overrides (their LR afterwards is the runtime's business: OSLoadContext)
        self.unwinders = find_unwinders(self.dol, self.funcs) - set(self.overrides)
        # the same, counting a function that runs into the next one: a bclrl through a handler
        # table in one of these returns too when its callee comes back with another LR
        # (FuncGen.find_table_calls)
        self.unwinders_ft = find_unwinders(self.dol, self.funcs, fall_through=True) - set(self.overrides)
        # Optional: the linked HOME menu module (see tools/rso.py), appended as an extra
        # text section; the runtime only uses it after checking the code in memory.
        self.rso, self.rso_funcs = None, []
        if os.path.exists(region.out('rso_info.json')):
            self.rso = json.load(open(region.out('rso_info.json')))
            img = open(region.out('rso_image.bin'), 'rb').read()
            self.dol.sections.append(Section('text', 7, 0, self.rso['text'], img))
            self.dol.text = [x for x in self.dol.sections if x.kind == 'text']
            self.rso_funcs = json.load(open(region.out('rso_functions.json')))
            self.funcs = self.funcs + self.rso_funcs
        self.starts = {f['start'] for f in self.funcs}
        # Optional: modules that take turns at one place (recipe "modules", tools/modules.py),
        # each recompiled on its own; their functions are keyed (module index, start)
        self.mods = [ModuleUnit(self, i, m['name']) for i, m in enumerate(region.modules())]
        # Optional: modules recompiled for any load address (tools/rel_modules.py), after them
        # (same function keys); k: each one's g_ppcModDelta entry
        idx = region.out('relmods', 'index.json')
        names = json.load(open(idx)) if os.path.exists(idx) else []
        self.relmods = [RelModuleUnit(self, len(self.mods) + k, n, k) for k, n in enumerate(names)]
        self.mods += self.relmods
        for a, n in self.overrides.items():
            if a not in self.starts:
                sys.exit(f'{region.game_id}: override {n} ({a:08X}) is not a function start')
        self.names = {}   # function start -> the name the generated code calls it by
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
        self.hooks, self.hook_files = self.load_hooks(staged)
        self.dol_patch, self.dol_size = self.make_dol_patch()
        self.code_mods = '\\n'.join(f'{m["name"]}={m["fingerprint"]}'.replace('\\', '\\\\').replace('"', '\\"')
                                    for m in staged.get('mods', []) if m.get('for_release'))

    def staged_info(self):
        path = self.region.out('staging', 'staged.json')
        return json.load(open(path)) if os.path.exists(path) else {}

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

    def load_inserts(self):
        """Gecko C2 codes of this release (tools/stage.py, out/<id>/staging/staged.json
        "inserted"): {address: [(cave address, words, code name, guard), ...]} in list order.
        guard: None (always on), ('hook', key) (inside an if-block: the code engine turns it
        on) or ('option', n) (game option n). A code whose address is not inside one of
        main.dol's functions is left out with a warning."""
        path = self.region.out('staging', 'staged.json')
        if not os.path.exists(path):
            return {}
        out = {}
        for e in json.load(open(path)).get('inserted', []):
            a = int(e['addr'], 16)
            if not any(s <= a < end for s, end in self.main_funcs):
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
        out = {}
        for e in staged.get('switched', []):
            a = int(e['addr'], 16)
            if not any(s <= a < end for s, end in self.main_funcs):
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
        self.dol.text = [x for x in self.dol.sections if x.kind == 'text']
        self.funcs = json.load(open(os.path.join(d, 'functions.json')))
        self.starts = {f['start'] for f in self.funcs}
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
        self.dol.text = [x for x in self.dol.sections if x.kind == 'text']
        self.funcs = json.load(open(os.path.join(d, 'functions.json')))
        self.starts = {f['start'] for f in self.funcs}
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


def release_bodies(args):
    """Worker: every function of one release, with the call names worked out beforehand."""
    game_id, names = args
    rel = Release(by_id(game_id))
    rel.names = names
    return rel.bodies()


# a hex literal of the generated code (h(), optionally unsigned)
LIT = re.compile(r'(?<![\w])0x[0-9A-F]+(?:ull|u)?')
# a recompiled function's name in the generated code (every one starts with fn_)
FN_NAME = re.compile(r'\bfn_\w+')
# its base: up to its address (a release's own body of a function adds _<ns>: fn_80001234_rmge01)
FN_BASE = re.compile(r'(fn_.*?[0-9A-F]{8})(?:_|$)')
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


# instructions of a shared function that may differ by more than literals (each becomes
# an if on g_ppcRelease); a function with more is generated per release
SELECT_LIMIT = 8


class Generator:
    """The code of several releases, with one body for each function they share.

    Functions are paired with the first release's (tools/region_map.py; the HOME menu
    module by address). A group of paired functions of the same length gets one body:
    code that is the same in every member is emitted as it is, hex literals that differ
    (addresses of data that moved, return addresses, the function's own address) become
    (literal + g_ppcDelta[k]), the k-th per-release offset, set when the release is
    selected, and up to SELECT_LIMIT instructions that differ otherwise are picked by
    g_ppcRelease. Other groups get one body per release (fn_<ref>_<ns>) and a dispatcher.
    Calls go by group name (fn_<first release's address>, or fn_<ns>_<address> for a
    function only one release has), so they reach the right release's function."""

    def __init__(self, rels):
        self.rels = rels
        self.deltas = {}   # per-release offsets (REGIONS order) -> index in g_ppcDelta
        self.groups = []   # (name, {index in rels: start})
        self.stats = {'shared': 0, 'per release': 0, 'single': 0, 'delta': 0, 'select': 0}

    def pair(self):
        ref = self.rels[0]
        pairs = []
        for rel in self.rels[1:]:
            if isinstance(rel.region, Executable):
                # another program on the disc (tools/regions.py): not a version of the first
                # release, nothing paired; its functions are its own (fn_<ns>_<address>)
                pairs.append({})
                continue
            m = region_map.RegionMap(ref.dol, ref.main_funcs, rel.dol, rel.main_funcs)
            p = dict(m.func_pairs)
            if ref.rso and rel.rso and (ref.rso['text'], ref.rso['size']) == (rel.rso['text'], rel.rso['size']):
                # the same module linked at the same address: functions by address
                ends = {f['start']: f['end'] for f in rel.rso_funcs}
                p.update({f['start']: f['start'] for f in ref.rso_funcs if ends.get(f['start']) == f['end']})
            used = {}
            for b in p.values():
                used[b] = used.get(b, 0) + 1
            pairs.append({a: b for a, b in p.items() if used[b] == 1})
        taken = [set() for _ in self.rels]
        for f in ref.funcs:
            g = {0: f['start']}
            for k, p in enumerate(pairs, 1):
                if f['start'] in p:
                    g[k] = p[f['start']]
                    taken[k].add(g[k])
            self.groups.append((f'fn_{f["start"]:08X}', g))
        for k, rel in enumerate(self.rels[1:], 1):
            for f in rel.funcs:
                if f['start'] not in taken[k]:
                    self.groups.append((f'fn_{rel.region.ns}_{f["start"]:08X}', {k: f['start']}))
        # modules: one group per function, named after its release and module
        for k, rel in enumerate(self.rels):
            for m in rel.mods:
                for f in m.funcs:
                    self.groups.append((f'fn_{rel.region.ns}_{m.cname}_{f["start"]:08X}',
                                        {k: (m.idx, f['start'])}))
        for name, g in self.groups:
            for k, a in g.items():
                self.rels[k].names[a] = name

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
            for gi, k, a in ms:
                b = bodies[k][a]
                text = '\n'.join(b.entries)
                skel[gi] = hashlib.sha256((FN_NAME.sub('@', text) + repr(sorted(b.labels))).encode()).digest()
                calls[gi] = FN_NAME.findall(text)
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
                sig = tuple(('c', cls[group_of[n]]) if n in group_of and group_of[n] in cls else ('n', n)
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
                    if any(n in rename for e in b.entries if 'fn_' in e for n in FN_NAME.findall(e)):
                        per[a] = b._replace(entries=[FN_NAME.sub(sub, e) if 'fn_' in e else e for e in b.entries])
        return len(drop)

    # ---------------------------------------------------------------- merging
    def delta(self, members, vals):
        key = [0] * len(REGIONS)
        for (k, _), v in zip(members, vals):
            key[self.rels[k].index] = (v - vals[0]) & 0xFFFFFFFF
        return self.deltas.setdefault(tuple(key), len(self.deltas))

    def merge_literals(self, members, texts):
        """One text for all members, with the literals that differ as offsets, or None."""
        skel = LIT.sub('#', texts[0])
        if any(LIT.sub('#', t) != skel for t in texts[1:]):
            return None
        found = [list(LIT.finditer(t)) for t in texts]
        t0 = texts[0]
        out, pos = [], 0
        for j, m0 in enumerate(found[0]):
            toks = [f[j].group() for f in found]
            out.append(t0[pos:m0.start()])
            pos = m0.end()
            if all(x == toks[0] for x in toks):
                out.append(toks[0])
                continue
            if t0[max(0, m0.start() - 5):m0.start()] == 'case ' or any(x.endswith('ull') for x in toks):
                return None   # needs a constant, or 64 bits
            vals = [int(x.rstrip('u'), 16) for x in toks]
            out.append(f'({h(vals[0])}u + g_ppcDelta[{self.delta(members, vals)}])')
        out.append(t0[pos:])
        return ''.join(out)

    def select(self, members, texts):
        by = {}
        for (k, _), t in zip(members, texts):
            by.setdefault(t, []).append(self.rels[k].index)
        parts = []
        for j, (t, ids) in enumerate(by.items()):
            cond = ' || '.join(f'g_ppcRelease == {i}' for i in ids)
            body = '\t' + t.replace('\n', '\n\t') if t else ''
            if j == 0:
                parts.append(f'\tif ({cond}) {{\n{body}\n\t}}')
            elif j < len(by) - 1:
                parts.append(f' else if ({cond}) {{\n{body}\n\t}}')
            else:
                parts.append(f' else {{\n{body}\n\t}}')
        return ''.join(parts)

    def merge(self, members, bodies):
        """(labels, entries) of one body for all members, or None."""
        n = len(bodies[0].entries)
        if any(len(b.entries) != n for b in bodies):
            return None
        labels = frozenset().union(*(b.labels for b in bodies))
        out, deltas, selects = [], 0, 0
        for i in range(n):
            texts = [b.entries[i] for b in bodies]
            if all(t == texts[0] for t in texts[1:]):
                out.append(texts[0])
                continue
            if i == 0 and (len({'entry_lr_' in t for t in texts}) > 1 or len({t.count('fwk') for t in texts}) > 1):
                # a patch site's entry_lr_ in only some, or a different number of stack slot
                # forwarding temporaries (find_forwards): a declaration can't go inside a
                # release's if, so each release gets its own copy
                return None
            t = self.merge_literals(members, texts)
            if t is None:
                selects += 1
                if selects > SELECT_LIMIT:
                    return None
                t = self.select(members, texts)
            else:
                deltas += 1
            out.append(t)
        self.stats['delta'] += deltas
        self.stats['select'] += selects
        return labels, out

    # ---------------------------------------------------------------- output
    # A function of more instructions than this is compiled without optimization: the
    # optimizer's time grows much faster than a function's size, and Rogue Squadron III has
    # one of 76,000 instructions (300 KB, a table setup that runs once) that kept clang busy
    # for over half an hour on its own. Unoptimized, it takes seconds.
    HUGE_FUNCTION = 16384

    @staticmethod
    def func_text(name, comment, labels, entries):
        comment = ' '.join(comment.split()) if comment else ''   # (one line: a symbol can hold anything)
        lines = [(f'// {comment}\n' if comment else '') + f'PPC_GEN_FUNC({name}) {{\n\tPPC_FUNC_PROLOGUE();']
        for i, e in enumerate(entries):
            if i in labels:
                lines.append(f'loc_{(i - 1) * 4:X}:')
            if e:
                lines.append(e)
        text = '\n'.join(lines) + '\n}\n'
        if len(entries) > Generator.HUGE_FUNCTION:
            text = ('#if defined(__clang__)\n#pragma clang optimize off\n#endif\n' + text +
                    '#if defined(__clang__)\n#pragma clang optimize on\n#endif\n')
        return text

    @staticmethod
    def cont_text(name, comment, labels, entries, off):
        """A continuation (runtime/cpu/cpu.cpp Cpu_RunFromReturnPoint): the function's own code,
        entered at the return point off bytes in (right after a call) instead of at its start, as
        a longjmp-like jump goes on there with the LR the function saved. A goto after the
        entry's declarations to that instruction's label; it returns as the function does."""
        labels = set(labels) | {1 + off // 4}
        entries = [entries[0] + f'\n\tgoto loc_{off:X};   // a continuation: from the return point at +{off:X}'] + entries[1:]
        return Generator.func_text(name, f'continuation of {comment} at +{off:X}' if comment else '', labels, entries)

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
        written = set()

        def out(rel_path, text):
            path = os.path.join(outdir, rel_path)
            write_if_changed(path, text)
            written.add(os.path.normcase(os.path.abspath(path)))

        hosts = [{} for _ in self.rels]   # per release: start -> host function
        impls = [{} for _ in self.rels]   # per release: overridden start -> recompiled original
        decls, files, chunk = [], [], []
        # function name -> index of the declaration that declares it (decls)
        decl_of = {}
        # (file name, code): written after the loop, once every declaration is known
        pending = []

        def add_decl(text):
            decls.append(text)
            for n in re.findall(r'PPC_GEN_FUNC\((\w+)\)', text):
                decl_of.setdefault(n, len(decls) - 1)

        first = None   # the base name of the chunk's first function (its file's name)
        cutter = Chunker(per_file)

        def flush():
            nonlocal chunk, first
            if chunk:
                name = f'ppc_recomp.{first[3:]}.cpp'   # fn_80005780 -> ppc_recomp.80005780.cpp
                pending.append((name, ''.join(chunk)))
                files.append(name)
                chunk, first = [], None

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
                if rel.overrides.get(a) or rel.hooks.get(a):
                    continue   # (the runtime's own or a mod's version: no continuation of it)
                for rp in sorted(getattr(rel, 'return_points', ())):
                    off = rp - a
                    if not (0 < off < 4 * n_insns):
                        continue
                    cname = f'{name}_{rel.region.ns}_rp{off:X}' if per_release else f'{name}_rp{off:X}'
                    if cname not in made:
                        made.add(cname)
                        chunk.append(self.cont_text(cname, comment, labels, entries, off) + '\n')
                        add_decl(f'PPC_GEN_FUNC({cname});\n')
                    conts.append((rel.index, rp, cname))

        for name, g in self.groups:
            # Where one file ends: chosen by the functions themselves, not by counting from
            # the start (content-defined chunking). A file is closed after a function whose
            # name hashes to a boundary, once it holds at least half of per_file, or at twice
            # per_file at the latest. Files were cut by counting lines from the start and
            # numbered (ppc_recomp.0, .1 ...): an edit that changed how many files came before
            # it renumbered every later one, and they all compiled again (one edit in ten
            # changed 37 or more of 135 files in tools/tests/test_chunking.py, up to 130).
            # Now the files after a change get the same boundaries back, so only the file with
            # the change (perhaps a neighbour too: at most 8 in that test) is new, and files
            # are named after their first function, so the others keep their name and their
            # compiled object.
            base = FN_BASE.match(name).group(1)
            if first is None:
                first = base
            members = sorted(g.items())
            bs = [bodies[k][a] for k, a in members]
            # what wraps the function in each release: runtime override, code mod hooks
            wraps = {(self.rels[k].overrides.get(a), self.rels[k].hooks.get(a)) for k, a in members}
            merged = self.merge(members, bs) if len(wraps) == 1 else None
            if merged is not None:
                ovr, hk = wraps.pop()
                chunk.append(self.func_text(name + ('_impl' if ovr or hk else ''), bs[0].name, *merged) + '\n')
                add_decl(self.decl(name, ovr, hk))
                add_conts(name, members, bs[0].name, *merged, per_release=False)
                for k, a in members:
                    hosts[k][a] = name
                    if ovr:
                        impls[k][a] = name + '_impl'
                    if hk and hk[2]:
                        originals.setdefault(hk[2], []).append((self.rels[k].index, name + '_impl'))
                self.stats['shared' if len(members) > 1 else 'single'] += 1
            else:
                cases = []
                for (k, a), b in zip(members, bs):
                    rel = self.rels[k]
                    own = f'{name}_{rel.region.ns}'
                    ovr, hk = rel.overrides.get(a), rel.hooks.get(a)
                    chunk.append(self.func_text(own + ('_impl' if ovr or hk else ''), b.name, b.labels, b.entries) + '\n')
                    add_decl(self.decl(own, ovr, hk))
                    add_conts(name, [(k, a)], b.name, b.labels, b.entries, per_release=True)
                    hosts[k][a] = own
                    if ovr:
                        impls[k][a] = own + '_impl'
                    if hk and hk[2]:
                        originals.setdefault(hk[2], []).append((rel.index, own + '_impl'))
                    cases.append(f'\tcase {rel.index}: {own}(ctx, base); return;\n')
                chunk.append(f'PPC_GEN_FUNC({name}) {{\n\tswitch (g_ppcRelease) {{\n' + ''.join(cases)
                             + '\tdefault: return;\n\t}\n}\n\n')
                add_decl(f'PPC_GEN_FUNC({name});\n')
                self.stats['per release'] += 1
            if cutter.add(base, len(bs) * len(bs[0].entries) if merged is None else len(bs[0].entries)):
                flush()
        flush()

        ids = ', '.join(f'{r.region.game_id} ({r.region.name})' for r in self.rels)
        hdr = [f'#pragma once\n// Generated by tools/recomp.py: the recompiled code of {ids}\n'
               '#include "ppc_context.h"\n\n']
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

        def externals(text):
            """The overrides and code-mod hooks a file's text calls, as declarations. Each file
            declares only its own, like its functions: when the set of overrides changes (an SDK
            finder fix drops a wrong match, the runtime gains one), only the files that call the
            ones that changed compile again. They were all in ppc_recomp_base.h, which every
            file includes, so any such change recompiled every file (v0.1.34: Naruto 2, one
            function changed, 57 of 58 files compiled)."""
            ovrs = set(re.findall(r'\bovr_(\w+)', text)) & set(override_names)
            if 'PPC_STACK_SWITCH(' in text:   # (ppc_context.h's macro calls ovr_GameStackSwitch)
                ovrs.add('GameStackSwitch')
            hooks = set(hook_re.findall(text)) if hook_re else set()
            return ''.join(ovr_decl[n] for n in sorted(ovrs)) + ''.join(hook_decl[n] for n in sorted(hooks))

        # ppc_recomp_base.h: what every file needs (the context), no game functions, overrides
        # or hooks, so it stays the same when they change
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
        cost = {}
        for name, code in pending:
            used = sorted({decl_of[n] for n in set(re.findall(r'\bfn_\w+', code)) if n in decl_of})
            body = ''.join(decls[i] for i in used)
            out(name, f'#include "ppc_recomp_base.h"\n\n' + externals(body + code)
                + f'\nnamespace {NS} {{\n\n' + body + '\n' + code + f'}}   // namespace {NS}\n')
            # compile time grows faster than a function's size (the optimizer on one huge
            # function), so sum the squares of the function sizes
            starts = [m.start() for m in re.finditer(r'^PPC_GEN_FUNC\(', code, re.M)] + [len(code)]
            cost[name] = sum((b - a) ** 2 for a, b in zip(starts, starts[1:]))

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
        for k, rel in enumerate(self.rels):
            srcs.append(f'{rel.region.ns}/ppc_func_mapping.cpp')
            self.write_release(rel, hosts[k], impls[k], out)

        # The library's own parts (runtime/cpu/game_dll_support.cpp hands them to the program
        # when it loads the library): this game's releases, and the runtime's overrides the
        # code calls, each a pointer the program fills in by name. g_ppcRelease and g_ppcDelta
        # say which release runs (set by the program, runtime/region.cpp).
        nd = len(self.deltas)
        reg = [f'// Generated by tools/recomp.py: the releases of {GAME} in this build\n#include "ppc_context.h"\n\n',
               f'static_assert({nd} <= PPC_MAX_DELTAS, "raise PPC_MAX_DELTAS in runtime/cpu/ppc_context.h");\n\n']
        reg += [f'namespace {r.region.ns} {{ extern const PPCRegionCode Code; }}\n' for r in self.rels]
        reg.append('\nextern "C" const PPCRegionCode* const g_ppcGameCodes[] = {\n')
        reg += [f'\t&{r.region.ns}::Code,\n' for r in self.rels]
        reg.append('\tnullptr\n};\n\n')
        reg += [f'extern "C" PPCFunc g_ppcOvr_ovr_{n} = nullptr;\n' for n in override_names]
        reg.append('extern "C" const PPCHostOverride g_ppcHostOverrides[] = {\n')
        reg += [f'\t{{ "ovr_{n}", &g_ppcOvr_ovr_{n} }},\n' for n in override_names]
        reg.append('\t{ nullptr, nullptr }\n};\n')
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

        # files of an earlier layout or of releases no longer here
        # (icon/: the program's icon, tools/game_icon.py writes it, build_generated.py runs it)
        keep = os.path.normcase(os.path.abspath(os.path.join(outdir, 'icon')))
        for d, _, fs in os.walk(outdir, topdown=False):
            if os.path.normcase(os.path.abspath(d)).startswith(keep):
                continue
            for f in fs:
                p = os.path.join(d, f)
                if os.path.normcase(os.path.abspath(p)) not in written:
                    os.remove(p)
            if d != outdir and not os.listdir(d):
                os.rmdir(d)
        return files

    def write_release(self, rel, hosts, impls, out):
        ns, gid = rel.region.ns, rel.region.game_id
        m = [f'#include "../ppc_recomp.h"\n\n// {rel.region.name} release ({gid})\nnamespace {ns} {{\n\n'
             f'using namespace {NS};\n\nstatic const PPCFuncMapping FuncMappings[] = {{\n']
        for f in rel.funcs:
            m.append(f'\t{{ 0x{f["start"]:08X}, {hosts[f["start"]]} }},\n')
        m.append('\t{ 0, nullptr }\n};\n\n')
        m.append('// recompiled originals of the functions the runtime overrides, in game_addrs.inc order\n')
        m.append('static const PPCFunc Originals[] = {\n')
        for name, _, a in rel.addrs:
            m.append(f'\t{impls[a]},   // {name}\n' if a in impls else f'\tnullptr,   // {name}\n')
        m.append('};\n\n')
        # the address names and values let the runtime line this game's addresses up with
        # every other game's (runtime/region.cpp): the exe's address list is their union
        m.append('// this game\'s address names and this release\'s values (game_addrs.inc order)\n')
        m.append('static const char* const AddrNames[] = {\n')
        m += [f'\t"{name}",\n' for name, _, _ in rel.addrs] or ['\tnullptr\n']
        m.append('};\nstatic const uint32_t Addrs[] = {\n')
        m += [f'\t0x{a:08X},\n' for _, _, a in rel.addrs] or ['\t0\n']
        m.append('};\n\n')
        m.append('// this release\'s g_ppcDelta\nstatic const uint32_t Deltas[] = {\n')
        m += [f'\t0x{key[rel.index]:X},\n' for key in self.deltas] or ['\t0\n']
        m.append('};\n\n')
        rso = rel.rso
        rso_init = (f'0x{rso["text"]:08X}u, 0x{rso["text"] + rso["size"]:08X}u, 0x{rso["hash"]:016X}ull'
                    if rso else '0, 0, 0')
        # modules: each one's functions (by their stand-in address for those recompiled for
        # any load address), then the lists
        for mod in rel.mods:
            m.append(f'// module {mod.name}\nstatic const PPCFuncMapping Module_{mod.cname}[] = {{\n')
            for f in mod.funcs:
                m.append(f'\t{{ 0x{f["start"]:08X}, {hosts[(mod.idx, f["start"])]} }},\n')
            m.append('\t{ 0, nullptr }\n};\n\n')
        # the functions' names (the recipe's symbols), for crash and hang reports
        # (PPCFuncName): main.dol's, then each module's; "nullptr, 0" where none are known
        names_init = func_names(m, 'FuncNames', rel.funcs)
        mod_names = {mod.cname: func_names(m, f'Names_{mod.cname}', mod.funcs) for mod in rel.mods}
        swap = [mod for mod in rel.mods if not isinstance(mod, RelModuleUnit)]
        if swap:
            m.append('// the modules that take turns at one place: name, linked code begin, end, FNV-1a hash, functions\n'
                     'static const PPCModuleCode Modules[] = {\n')
            for mod in swap:
                i = mod.info
                m.append(f'\t{{ "{mod.name}", 0x{i["text"]:08X}u, 0x{i["text"] + i["size"]:08X}u, '
                         f'0x{i["hash"]:016X}ull, Module_{mod.cname}, {mod_names[mod.cname]} }},\n')
            m.append('};\n\n')
        mods_init = f'Modules, {len(swap)}' if swap else 'nullptr, 0'
        # modules recompiled for any load address: the code words the game's linker fills in
        # (left out of the hash), then name, module id, g_ppcModDelta entry, stand-in code
        # begin/end, hash, those words, functions
        for mod in rel.relmods:
            words = [(a - mod.canon_lo) // 4 for a in mod.info['masked']]
            m.append(f'static const uint32_t Masked_{mod.cname}[] = {{\n')
            for o in range(0, len(words), 16):
                m.append('\t' + ','.join(str(w) for w in words[o:o + 16]) + ',\n')
            m.append('\t0\n};\n')
        if rel.relmods:
            m.append('static const PPCRelModule RelModules[] = {\n')
            for mod in rel.relmods:
                i = mod.info
                m.append(f'\t{{ "{mod.name}", {i["module"]}u, {mod.reloc_k}u, 0x{mod.canon_lo:08X}u, 0x{mod.canon_hi:08X}u, '
                         f'0x{i["masked_hash"]:016X}ull, Masked_{mod.cname}, {len(i["masked"])}u, Module_{mod.cname}, '
                         f'{mod_names[mod.cname]} }},\n')
            m.append('};\n\n')
        relmods_init = f'RelModules, {len(rel.relmods)}' if rel.relmods else 'nullptr, 0'
        # how the staged main.dol (code mods, baked Gecko codes) differs from the installed
        # one: the program applies these bytes when it loads main.dol (runtime/kernel/boot.cpp)
        if rel.dol_patch:
            m.append('// main.dol changes: the bytes, then (file offset, size, bytes) per run\n'
                     'static const uint8_t DolPatchData[] = {\n')
            data = b''.join(d for _, d in rel.dol_patch)
            for o in range(0, len(data), 32):
                m.append('\t' + ','.join(f'0x{b:02X}' for b in data[o:o + 32]) + ',\n')
            m.append('};\nstatic const PPCDolPatch DolPatches[] = {\n')
            pos = 0
            for off, d in rel.dol_patch:
                m.append(f'\t{{ 0x{off:X}u, {len(d)}u, DolPatchData + {pos} }},\n')
                pos += len(d)
            m.append('};\n\n')
        dol_init = (f'DolPatches, {len(rel.dol_patch)}, {rel.dol_size}u' if rel.dol_patch else 'nullptr, 0, 0')
        # the game's options (tools/stage.py load_options): what the settings show, the codes
        # the program's code engine runs while one is on, and main.dol's data it puts back
        # when one is turned off (runtime/gecko/gecko.cpp)
        if rel.options:
            for n, o in enumerate(rel.options):
                rs = [r for r in rel.restores if r['option'] == n]
                if rs:
                    m.append(f'static const uint8_t OptionData{n}[] = {{ '
                             + ','.join(f'0x{b:02X}' for r in rs for b in bytes.fromhex(r['bytes'])) + ' };\n')
                    m.append(f'static const PPCOptionRestore OptionRestores{n}[] = {{\n')
                    pos = 0
                    for r in rs:
                        size = len(r['bytes']) // 2
                        m.append(f'\t{{ 0x{int(r["addr"], 16):08X}u, {size}u, OptionData{n} + {pos} }},\n')
                        pos += size
                    m.append('};\n')
            m.append('// id, name, group, about, credit, setting it follows, on by default, Gecko codes,\n'
                     '// data to put back when turned off\nstatic const PPCGameOption Options[] = {\n')
            for n, o in enumerate(rel.options):
                nr = sum(1 for r in rel.restores if r['option'] == n)
                m.append(f'\t{{ {c_str(o["id"])}, {c_str(o["name"])}, {c_str(o["group"])}, {c_str(o["about"])}, '
                         f'{c_str(o["credit"])}, {c_str(o["setting"])}, {"true" if o["default"] else "false"},\n'
                         f'\t  {c_str(o["codes"])},\n'
                         f'\t  {f"OptionRestores{n}" if nr else "nullptr"}, {nr} }},\n')
            m.append('};\n\n')
        opt_init = f'Options, {len(rel.options)}' if rel.options else 'nullptr, 0'
        # the inserted (C2) codes' words at their cave addresses: some read data from their own
        # PowerPC ("bl" to a "blrl" just before it), so the program puts them in memory there
        # (only those in the code handler's area: a code list built into main.dol is in
        # memory already, where its codes run from)
        cave_words = {c + 4 * k: w for codes in rel.inserts.values() for c, ws, *_ in codes
                      for k, w in enumerate(ws) if c < 0x80003000}
        # and those compiled into code modules from a player's code file: their caves follow
        # main.dol's in the same area (tools/gecko.py Result.module_caves)
        for e in rel.staged_info().get('module_inserted', []):
            c = int(e['cave'], 16)
            if c < 0x80003000:
                for k, w in enumerate(e['words']):
                    cave_words[c + 4 * k] = int(w, 16)
        if cave_words:
            first, last = min(cave_words), max(cave_words)
            m.append('// the inserted Gecko codes\' words, from their first cave address on\n'
                     'static const uint32_t CaveWords[] = {\n')
            words = [cave_words.get(x, 0) for x in range(first, last + 4, 4)]
            for o in range(0, len(words), 8):
                m.append('\t' + ', '.join(f'0x{w:08X}u' for w in words[o:o + 8]) + ',\n')
            m.append('};\n\n')
            opt_init += f', CaveWords, 0x{first:08X}u, {len(words)}'
        else:
            opt_init += ', nullptr, 0, 0'
        # the versions the launcher offers (options.json "presets"): name, what it is, and the
        # options it turns on (indices into Options, comma-separated; the rest go off)
        if rel.presets:
            m.append('// presets: id, name, about, the options it turns on\nstatic const PPCGamePreset Presets[] = {\n')
            for p in rel.presets:
                m.append(f'\t{{ {c_str(p["id"])}, {c_str(p["name"])}, {c_str(p["about"])}, '
                         f'"{",".join(str(i) for i in p["options"])}" }},\n')
            m.append('};\n\n')
            opt_init += f', Presets, {len(rel.presets)}'
        else:
            opt_init += ', nullptr, 0'
        opt_init += ', ' + relmods_init
        # the disc's own Gecko code list (a modded disc's main.dol, tools/stage.py): the program's
        # code engine runs its data writes and ifs every frame (its code writes are compiled in)
        gct = bytes.fromhex(rel.staged_info().get('builtin_gct', ''))
        lists = rel.staged_info().get('builtin_lists') or []
        if lists:
            # a launcher's lists (tools/stage.py launcher_codes): "RCGL", then per list its
            # address (big-endian) and size, then its .gct (runtime/gecko/gecko.cpp)
            gct = b'RCGL' + b''.join(struct.pack('>II', int(e['addr'], 16), len(e['gct']) // 2) + bytes.fromhex(e['gct'])
                                     for e in lists)
        if gct:
            m.append('// the disc\'s own Gecko code list (.gct)\nstatic const uint8_t BuiltinGct[] = {\n')
            for o in range(0, len(gct), 32):
                m.append('\t' + ','.join(f'0x{b:02X}' for b in gct[o:o + 32]) + ',\n')
            m.append('};\n\n')
            opt_init += f', BuiltinGct, {len(gct)}u'
        else:
            opt_init += ', nullptr, 0'
        # the patch sites this build checks (tools/patch_sites.py), so the program only tells
        # the player about others
        opt_init += ', ' + (c_str(rel.patch_text) if rel.patch_text else 'nullptr')
        opt_init += ', ' + names_init
        m.append('// rso: the HOME menu module recompiled at its boot-time link address (tools/rso.py),\n'
                 '// text begin, end and FNV-1a hash; used only once the module in memory matches.\n'
                 '// Then the modules that take turns at one place, the main.dol changes, and the\n'
                 '// code mods built in ("folder=fingerprint" lines), the game options.\n'
                 f'extern const PPCRegionCode Code = {{ "{gid}", {rel.index}, FuncMappings, Originals, '
                 f'{len(rel.addrs)}, AddrNames, Addrs, Deltas, {len(self.deltas)}, {rso_init}, {mods_init}, '
                 f'{dol_init}, "{rel.code_mods}", {opt_init} }};\n\n'
                 f'}}   // namespace {ns}\n')
        out(f'{ns}/ppc_func_mapping.cpp', ''.join(m))

        sym = ['#pragma once\n// Known symbol addresses\n']
        seen = set()
        for f in rel.funcs:
            n = f.get('name') or f.get('sym')
            if not n:
                continue
            cid = ''.join(c if c.isalnum() or c == '_' else '_' for c in n)
            if cid in seen:
                continue
            seen.add(cid)
            sym.append(f'#define SYM_{cid} 0x{f["start"]:08X}\n')
        out(f'{ns}/ppc_symbols.h', ''.join(sym))


def main():
    regions = sorted({by_id(x) for x in sys.argv[1:]}, key=REGIONS.index)
    if not regions:
        sys.exit(__doc__)
    rels = [Release(r) for r in regions]
    gen = Generator(rels)
    gen.pair()
    with process_pool(len(rels)) as pool:
        bodies = pool.map(release_bodies, [(r.region.game_id, r.names) for r in rels])
    saved = gen.share_modules(bodies) if len(rels) > 1 else 0
    files = gen.write(bodies, os.path.join(WORK, 'generated', GAME))   # one folder per game (recipes.WORK)
    st = gen.stats
    print(f'{", ".join(r.region.game_id for r in rels)}: wrote {len(files)} source files; functions: '
          f'{st["shared"]} shared, {st["per release"]} per release, {st["single"]} in one release; '
          f'{st["delta"]} instructions with release offsets ({len(gen.deltas)} offsets), '
          f'{st["select"]} picked by release; {saved} module function copies shared', file=sys.stderr)


if __name__ == '__main__':
    main()
