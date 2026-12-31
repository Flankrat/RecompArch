# SPDX-License-Identifier: GPL-3.0-or-later
"""Which of a game's console layers could be native: its SDK libraries vs the hardware it touches.

  python tools/native_layers.py <main.dol> <functions.json> <sdk_libs.txt> [--report <native_report.txt>]
                                [--out <native_layers.txt>]
  python tools/native_layers.py -h

Part of the fully native mode (docs/fully-native.md): a game gets closer to a PC port as each
Nintendo SDK library it uses (GX graphics, VI video, AX/DSP sound, DVD disc, PAD controllers,
CARD memory card, OS) is replaced by native code, so its part of the console's hardware is no
longer used. A layer can only be replaced for a game whose hardware access all goes through
that library. This finds, without running the game:

  sdk functions  the library's functions the build named (tools/sdk_libs.py, sdk_libs.txt), and
                 the unnamed ones lying between two of the same library's (the linker keeps a
                 library's code together: small static helpers the pack can't key)
  bypasses       functions that are NOT named SDK library functions but still read or write that
                 layer's hardware registers: a load or store through an address made with lis
                 (0xCC00 / 0xCD00, plus addi), or loaded from a global the SDK keeps one in
                 (GX's __cpReg / __peReg, found where a hardware address is stored to a global): unnamed library code (a library build the
                 reference pack lacks) or the game's own hardware code. Either keeps the layer
                 emulated until it is named or handled.
  inline pipe    stores to the GPU command port (0xCC008000) in functions that aren't GX's own:
                 GX's vertex macros, compiled into the game's code. A native GX layer turns each
                 into a direct call (they don't block it; they are its work list).

and, with --report (runtime/native_report.h: written while playing, native_report.txt in the
installed game's data), how often the game really reached each layer's hardware per second.

Verdict per layer: "ready" when the library is named and nothing bypasses it (it can be made
native for this game), "blocked" otherwise, with the reasons. tools/build_generated.py writes
out/<ID>/native_layers.txt for every release.
"""
import argparse
import json
import os
import struct
import sys

if __name__ == '__main__' and ('-h' in sys.argv or '--help' in sys.argv):
    print(__doc__)
    sys.exit(0)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import blood_library   # noqa: E402
import blood_lift   # noqa: E402
import blood_run   # noqa: E402
from dol import Dol   # noqa: E402

# The layers: the SDK libraries (name prefixes in sdk_libs.txt) and the hardware blocks
# (runtime/hw/mmio.cpp Block names, as in native_report.txt) each one is the only user of.
LAYERS = [
    ('graphics', ('GX', '__GX'), ('CP', 'PE', 'GXFIFO', 'EFB', 'PIFIFO', 'MIPERF')),
    ('video', ('VI', '__VI'), ('VI',)),
    # (Dsp/__Dsp: JAudio's own DSP interface, DspBoot, __DspSync, ...: Nintendo's sound library too)
    ('sound', ('AX', '__AX', 'DSP', '__DSP', 'Dsp', '__Dsp', 'AR', '__AR', 'ARQ', 'AI', '__AI'), ('DSP', 'AI')),
    ('disc', ('DVD', '__DVD', 'DI'), ('DI', 'HLW_DI')),
    ('controllers', ('PAD', '__PAD', 'SI', '__SI', 'WPAD', '__WPAD', 'KPAD'), ('SI',)),
    ('memory card', ('CARD', '__CARD', 'EXI', '__EXI'), ('EXI',)),
    ('os', ('OS', '__OS'), ('PI', 'MI')),
]


def block_of(addr):
    """runtime/hw/mmio.cpp's Block of a hardware address (None: not hardware), with a few corners
    of a block split off where a different library owns them (EXI2, PIFIFO, MIPERF)."""
    if 0xC8000000 <= addr < 0xCC000000:
        return 'EFB'
    if (addr >> 24) == 0xCD:
        o = addr & 0xFFFFFF
        if 0x6000 <= o < 0x7000:
            return ('HLW_DI', 'SI', 'EXI', 'AI')[(o >> 10) & 3]
        if 0x8000 <= o < 0x9000:
            return 'GXFIFO'
        return 'HLW'
    if (addr >> 24) == 0xCC:
        o = addr & 0xFFFFFF
        if 0x8000 <= o < 0x9000:
            return 'GXFIFO'
        if (o >> 12) == 6:
            # (the EXI's channel 2, 0x6828-0x683B, has no memory card slot: only debugging
            # hardware, the SDK's DB link or SN Systems' link driver. No layer's)
            if 0x6828 <= o < 0x683C:
                return 'EXI2'
            return ('DI', 'SI', 'EXI', 'AI')[(o >> 10) & 3]
        # (two corners of the PI and MI blocks are the graphics library's, not the OS's: the PI's
        # CPU FIFO registers, 0x0C-0x17, which GX points at its command FIFO, and the MI's
        # performance counters, 0x22 on, which GX's memory metrics read and clear)
        if (o >> 12) == 3 and 0x0C <= (o & 0xFFF) < 0x18:
            return 'PIFIFO'
        if (o >> 12) == 4 and (o & 0xFFF) >= 0x22:
            return 'MIPERF'
        return {0: 'CP', 1: 'PE', 2: 'VI', 3: 'PI', 4: 'MI', 5: 'DSP'}.get(o >> 12)
    return None


STORES = (36, 37, 38, 39, 44, 45, 47, 52, 53, 54, 55)
NOT_RD = STORES + (16, 18, 19, 10, 11)   # (opcodes whose rD field isn't a register written)


_last_words = [None, None]


def _words(dol):
    """{address: word} of the program's code; the last program's is kept (several rules ask for the same one)."""
    if _last_words[0] is None or _last_words[0] != dol.raw:
        _last_words[:] = dol.raw, _read_words(dol)
    return _last_words[1]


def _read_words(dol):
    words = {}
    for s in dol.text:
        if s.embedded or s.container:
            continue
        words.update(zip(range(s.addr, s.addr + s.size, 4), struct.unpack_from(f'>{s.size // 4}I', s.data)))
    return words


def _words_between(dol, start, end):
    """What _words has from start up to end, read from the program: for a rule that looks at a few functions only."""
    words = {}
    for s in dol.text:
        if s.embedded or s.container:
            continue
        first, last = max(0, -(-(start - s.addr) // 4)), min(s.size // 4, -(-(end - s.addr) // 4))
        if first < last:
            words.update(zip(range(s.addr + 4 * first, s.addr + 4 * last, 4), struct.unpack_from(f'>{last - first}I', s.data, 4 * first)))
    return words


def _walk(words, f, ptrs, on_access, on_store_hw):
    """One function, in order: the registers known to hold a hardware address (from lis/addi/
    ori, or loaded from a global in ptrs), each D-form access through one (on_access(block, store, address)),
    and each store of one to a global (on_store_hw(key, value)). A global is keyed ('r13', d) /
    ('r2', d) for the small-data areas, or by its address when its base came from a lis."""
    val = {}    # register -> hardware address it holds
    addr = {}   # register -> any other constant address it holds (lis of a non-hardware half)
    for a in range(f['start'], f['end'], 4):
        w = words.get(a)
        if w is None:
            continue
        op, rd, ra = w >> 26, (w >> 21) & 31, (w >> 16) & 31
        simm = ((w & 0xFFFF) ^ 0x8000) - 0x8000
        if (op == 18 and (w & 1)) or w in (0x4E800421, 0x4E800021):   # bl / bctrl / blrl
            for r in [0] + list(range(3, 13)):
                val.pop(r, None)
                addr.pop(r, None)   # (a call: the volatile registers hold something else after it)
            continue
        if op == 15 and ra == 0:   # lis rD,imm
            hi = (w & 0xFFFF) << 16
            val.pop(rd, None)
            addr.pop(rd, None)
            (val if 0xC8000000 <= hi < 0xCE000000 else addr)[rd] = hi
            continue
        if op == 14 and ra in val:   # addi rD,rA,imm on a hardware address
            v = (val[ra] + simm) & 0xFFFFFFFF
            val.pop(rd, None)
            addr.pop(rd, None)
            val[rd] = v
            continue
        key = None
        if 32 <= op <= 55:
            key = ('r13', simm) if ra == 13 else ('r2', simm) if ra == 2 else \
                (addr[ra] + simm) & 0xFFFFFFFF if ra in addr else None
        if 32 <= op <= 55 and ra in val:   # a load or store at a hardware address
            a = (val[ra] + simm) & 0xFFFFFFFF
            b = block_of(a)
            if b:
                on_access(b, op in STORES, a)
        elif op in (36, 37) and rd in val and key is not None:   # stw of a hardware address to a global
            on_store_hw(key, val[rd])
        elif op == 32 and key is not None and key in ptrs:   # lwz of a global holding one
            addr.pop(rd, None)
            val[rd] = ptrs[key]
            continue
        if op not in NOT_RD:
            val.pop(rd, None)   # (the register written with something else)
            addr.pop(rd, None)


# Registers the runtime keeps only in its hardware state, which every native function reads
# afresh: the interrupt controller's cause and mask, and the DSP's control register (its
# interrupt bits and masks, reset, halt). Game code that acknowledges or masks an interrupt in
# them itself (Animal Crossing's own DSP interrupt handler, Rogue Leader's own dispatcher) does
# what the library would, so it doesn't block a layer (scan's skip_shared)
SHARED_REGS = (0xCC003000, 0xCC003004, 0xCC00500A)


_last_accesses = [None, None, None]


def _accesses(dol, funcs):
    """the accesses of a program found by the Blood program (tools/blood_lift.py), the last
    program's kept: scan() is asked several times about the same one. None: use the Python walk."""
    if _last_accesses[0] != dol.raw or _last_accesses[1] != funcs:
        found = blood_lift.hardware_accesses(dol, funcs)
        if found is None:
            return None
        _last_accesses[:] = dol.raw, funcs, found
    return _last_accesses[2]


def scan(dol, funcs, stores_only=False, skip_shared=False):
    """{block: set of function starts} of the functions that access each hardware block (with
    stores_only, that write to it; with skip_shared, not counting SHARED_REGS). Two passes: the
    globals the SDK keeps hardware addresses in (GX's __cpReg / __peReg, set once in GXInit,
    then loaded wherever a register is read), then every access through a lis-made address or
    one loaded from such a global."""
    accesses = _accesses(dol, funcs)
    if accesses is None:
        return _python_scan(dol, funcs, stores_only, skip_shared)
    out = {}
    for start, address, store in accesses:
        block = block_of(address)
        if block and (store or not stores_only) and not (skip_shared and (address & ~1) in SHARED_REGS):
            out.setdefault(block, set()).add(start)
    if blood_run.checking() and out != _python_scan(dol, funcs, stores_only, skip_shared):
        sys.exit('tools/native_layers.py: Blood and Python find different hardware accesses (RECOMP_BLOOD=check)')
    return out


def _python_scan(dol, funcs, stores_only, skip_shared):
    """scan() in Python."""
    words = _words(dol)
    ptrs = {}
    for f in funcs:
        _walk(words, f, {}, lambda b, st, a: None, lambda k, v: ptrs.__setitem__(k, v))
    out = {}

    def note(b, store, a, s):
        if (store or not stores_only) and not (skip_shared and (a & ~1) in SHARED_REGS):
            out.setdefault(b, set()).add(s)
    for f in funcs:
        _walk(words, f, ptrs, lambda b, st, a, s=f['start']: note(b, st, a, s), lambda k, v: None)
    return out


def read_names(path):
    """{address: name} from sdk_libs.txt ("ADDRESS NAME" lines)."""
    out = {}
    if path and os.path.exists(path):
        for line in open(path):
            p = line.split()
            if len(p) >= 2:
                out[int(p[0], 16)] = p[1]
    return out


def read_report(path):
    """native_report.txt: ({block: accesses per second}, {other key: value line})."""
    hw, other = {}, {}
    if path and os.path.exists(path):
        for line in open(path, errors='replace'):
            p = line.split()
            if not p or p[0].startswith('#'):
                continue
            if p[0] == 'hw' and len(p) >= 5:
                hw[p[1]] = float(p[4])
            else:
                other[p[0]] = ' '.join(p[1:])
    return hw, other


def library_of(name):
    """The LAYERS entry a library function's name belongs to (None: not one of them). The ARC
    library (U8 archives: ARCOpen, ARCGetStartAddrInMem) only shares AR's prefix: no layer's."""
    if name.startswith('ARC'):
        return None
    # (a static function without its library's prefix counts as its library's: LAYER_STATICS.
    # Else between_named's run of a library breaks at it: Enter the Matrix's EXIInit, between
    # TCIntrruptHandler and EXILock, and its cbForStateMotorStopped, before stateBusy, were taken
    # for the game's code writing the EXI's and the DI's registers, and blocked both layers)
    name = LAYER_STATICS.get(name, name)
    for i, (_, prefixes, _) in enumerate(LAYERS):
        if name.startswith(prefixes):
            return i
    return None


# SDK libraries that are no layer's: the debugger link (DB/DBG, Odemu, AmcExi2, HIO) and
# CodeWarrior's debug kernel (MetroTRK). Their code
# touches the EXI and the PI (its debug interrupt); a small static helper of theirs that the
# reference pack can't name (DBGReadMailbox and DBGReadStatus differ only in a constant) sits
# between their named functions
OTHER_LIBRARIES = ('DBG', 'DB', '__DB', 'Odemu', 'Amc', 'HIO', '__HIO', 'DbgHandler', 'TRK', '__TRK',
                   'InitMetroTRK', 'EnableMetroTRK')
# (and a layer's library at most this many: its static helpers, which run to 83 in a row (Super
# Mario Sunshine's JAudio DSP code, AXFX's reverbs). More is the game's own code between two
# functions named alike by chance: Clone Wars' 916 between OSInitMutex and a lookalike
# OSSetSaveRegion, Melee's 205 between OSGetSaveRegion and OSReport_PrintSpaces, its graphics
# drawing among them)
LAYER_GAP = 100
OTHER_GAP = 4   # (at most this many unnamed functions between two of theirs: only helpers. DB's
                # mailbox and status helpers between DBGRead and DBGEXIImm are four, in Enter
                # the Matrix and Call of Duty 2)


def library_key(name):
    """A layer's index for its library's functions (library_of), 'debugger' for OTHER_LIBRARIES',
    else None."""
    i = library_of(name)
    if i is not None:
        return i
    return 'debugger' if name.startswith(OTHER_LIBRARIES) else None


def between_named(funcs, names):
    """{function start: layer index, or 'debugger' (library_key)} of the unnamed functions that
    sit between two named functions of the same library. The linker keeps each SDK library's code together (its
    object files in order), so a small static helper the reference pack can't name (its code
    too common to key: GXClearGPMetric, VI's getCurrentFieldEvenOdd) lies inside its library's
    run of named functions."""
    starts = sorted(f['start'] for f in funcs)
    out, prev = {}, None
    pending = []
    for a in starts:
        if a in names:
            lib = library_key(names[a])
            if prev is not None and lib is not None and lib == prev and \
                    len(pending) <= (LAYER_GAP if isinstance(lib, int) else OTHER_GAP):
                for p in pending:
                    out[p] = lib
            prev, pending = lib, []
        else:
            pending.append(a)
    return out


# SN Systems' ProDG debug kernel: third-party games built with ProDG (Spider-Man 2, Call of Duty,
# Batman Begins) link it into the retail program. OSInit calls its init, which looks for the SN
# debugger and stays idle when there is none; its code (a command loop over the DVD or EXI link,
# a memory-card-slot EXI driver, exception patching) touches the PI, VI, MI, DI and EXI, but it
# isn't Nintendo's SDK, so the reference pack has no names for it. Its strings name it.
# (Not OSInit's own ">>> OSINIT: exception %d vectored to debugger": every game has that one.)
SN_MARKERS = (b'Waiting for SN Debugger', b'snPause()')
SN_GAP = 48       # (at most this many functions between two of its own: one stretch of its code)
SN_TABLE = 0x200  # (its command and link-driver tables follow its strings this closely in the data.
# Not before them: Call of Duty's data there holds the game's own function pointers. Rogue
# Squadron III's link driver table does sit before them, so its memory card layer stays blocked)


def _loads(words, f):
    """(register, value) of each address built in a function with lis + addi or lis + ori."""
    hi, out = {}, []
    for a in range(f['start'], f['end'], 4):
        w = words.get(a, 0)
        op = w >> 26
        if op == 15 and (w >> 16) & 31 == 0:   # lis rD,imm
            hi[(w >> 21) & 31] = (w & 0xFFFF) << 16
            continue
        if op == 14:     # addi rD,rA,simm (signed low half)
            dst, src, lo = (w >> 21) & 31, (w >> 16) & 31, ((w & 0xFFFF) ^ 0x8000) - 0x8000
        elif op == 24:   # ori rA,rS,uimm (the destination is the second field)
            dst, src, lo = (w >> 16) & 31, (w >> 21) & 31, w & 0xFFFF
        else:
            continue
        if src in hi:
            out.append((dst, (hi[src] + lo) & 0xFFFFFFFF))
            if dst == src:
                hi.pop(src, None)   # (the register holds the whole address now)
    return out


def _branch_target(a, w):
    """The target of the b/bl (op 18) or bc (op 16) at a, or None."""
    op = w >> 26
    if op == 18:
        li = w & 0x3FFFFFC
        li -= 0x4000000 if li & 0x2000000 else 0
        return (li if w & 2 else a + li) & 0xFFFFFFFF
    if op == 16:
        bd = w & 0xFFFC
        bd -= 0x10000 if bd & 0x8000 else 0
        return (bd if w & 2 else a + bd) & 0xFFFFFFFF
    return None


_last_uses = [None, None, None]


def _uses(dol, funcs):
    """(loads, refs, members) of a program (_loads of every function, _references): from the Blood program when it can be
    used (tools/blood_library.py). The last program's are kept: three rules ask for them. funcs in order of their starts."""
    if _last_uses[0] is None or _last_uses[0] != dol.raw or _last_uses[1] != funcs:
        found = blood_library.references(dol, funcs)
        if found is None or blood_run.checking():
            words = _words(dol)
            loads = {f['start']: _loads(words, f) for f in funcs}
            python = loads, *_references(dol, funcs, words, loads, {f['start']: i for i, f in enumerate(funcs)})
            if found is not None and (python != found or list(python[1]) != list(found[1])):
                sys.exit('tools/native_layers.py: Blood and Python find different references (RECOMP_BLOOD=check)')
            found = python
        _last_uses[:] = dol.raw, funcs, found
    return _last_uses[2]


def _references(dol, funcs, words, loads, pos):
    """({function start: set of who refers to it}, [set of a data table's functions]): the
    functions that call or branch to it, build its address (lis + addi/ori) or run into it (no
    blr or b at their end); ('table', i) for a run of function pointers in the data (members[i]),
    None for a lone pointer there."""
    refs = {}
    for f in funcs:
        for a in range(f['start'], f['end'], 4):
            t = _branch_target(a, words.get(a, 0))
            if t is not None and t in pos and t != f['start']:
                refs.setdefault(t, set()).add(f['start'])
        for _, v in loads[f['start']]:
            if v in pos:
                refs.setdefault(v, set()).add(f['start'])
        last = words.get(f['end'] - 4, 0)
        if f['end'] in pos and not ((last >> 26) == 18 and not last & 1) and last not in (0x4E800020, 0x4C000064):
            refs.setdefault(f['end'], set()).add(f['start'])   # (no blr / b at its end: runs into the next)
    members = []
    for s in dol.data:
        run = []
        for o in range(0, (s.size & ~3) + 4, 4):
            v = struct.unpack_from('>I', s.data, o)[0] if o < (s.size & ~3) else None
            if v in pos:
                run.append(v)
                continue
            if run:
                members.append(set(run))
                for x in run:
                    refs.setdefault(x, set()).add(('table', len(members) - 1) if len(run) > 1 else None)
                run = []
    return refs, members


def unreferenced(dol, funcs):
    """The function starts nothing refers to (_references; not the entry point): code no path
    reaches, such as an SDK library's helpers the game never calls left after its last named
    function (Enter the Matrix's four after DBGEXIImm). Its hardware use can't happen."""
    _, refs, _ = _uses(dol, sorted(funcs, key=lambda f: f['start']))
    return {a for a in (f['start'] for f in funcs) if a not in refs and a != dol.entry}


def sn_kernel(dol, funcs, names):
    """The function starts of SN Systems' debug kernel (set; empty without its strings). Seeds:
    the functions that load one of its strings, the ones that use its state block (the address
    its code keeps in r31: the one set most often near those) and the functions its
    tables near its strings point at. Each stretch of seeds less than SN_GAP functions apart is
    its code (a linker keeps a library's object files together) unless a named SDK function
    lies between; then the functions at each stretch's ends join while everything that calls,
    branches to or points at them is kernel code (its static helpers)."""
    marks = []
    for s in dol.data:
        for m in SN_MARKERS:
            i = s.data.find(m)
            while i >= 0:
                j = i
                while j > 0 and s.data[j - 1] != 0:
                    j -= 1   # (back to the string's start: what the code loads)
                marks.append(s.addr + j)
                i = s.data.find(m, i + 1)
    if not marks:
        return set()
    funcs = sorted(funcs, key=lambda f: f['start'])
    starts = [f['start'] for f in funcs]
    pos = {a: i for i, a in enumerate(starts)}
    loads, refs, members = _uses(dol, funcs)
    marks = set(marks)
    seeds = {a for a, ls in loads.items() if a != dol.entry and any(v in marks for _, v in ls)}
    bases = {}   # (r31 values set near the string loaders: its state block's address is the commonest)
    near = {starts[i] for a in seeds for i in range(max(0, pos[a] - SN_GAP), min(len(starts), pos[a] + SN_GAP))}
    for a in near:
        for r, v in loads[a]:
            if r == 31 and v not in pos:
                bases[v] = bases.get(v, 0) + 1
    if bases and max(bases.values()) >= 2:
        k = max(bases, key=lambda v: (bases[v], v))
        # (its size: past the furthest r31 offset read or written by the functions that set it)
        size = 8 + max([((w & 0xFFFF) ^ 0x8000) - 0x8000 for a in near if (31, k) in loads[a]
                        for f in (funcs[pos[a]],)
                        for w in _words_between(dol, f['start'], f['end']).values()
                        if 32 <= w >> 26 <= 55 and (w >> 16) & 31 == 31 and (w & 0x8000) == 0] or [0])
        seeds |= {a for a, ls in loads.items() if any(k <= v < k + size for _, v in ls)}
    tables = set()   # (the function pointers just after one of its strings)
    for s in dol.data:
        for m in marks:
            if s.addr <= m < s.addr + s.size:
                for o in range((m - s.addr) & ~3, min(s.size, m - s.addr + SN_TABLE) & ~3, 4):
                    v = struct.unpack_from('>I', s.data, o)[0]
                    if v in pos:
                        tables.add(v)
    seeds |= tables
    seeds -= set(names)
    seeds.discard(dol.entry)
    if not seeds:
        return set()
    # each stretch of seeds: everything between two of them, without a named function between
    out, order = set(), sorted(pos[a] for a in seeds)
    for x, y in zip(order, order[1:]):
        if y - x <= SN_GAP and not any(starts[i] in names for i in range(x, y)):
            out.update(starts[x:y + 1])
    out |= seeds

    # Its code at a stretch's ends that only it reaches. Taken as a whole, not one function at
    # a time, since its helpers can refer to each other (and to stubs nothing calls between
    # them: 50 small functions before Batman Begins' kernel that only it reaches). So: every unnamed function within
    # SN_GAP of a stretch's end is a candidate; a candidate referred to by anything but the
    # kernel or another candidate (a pointer table counts as the kernel's when one of its
    # entries is; one nothing refers to stays) is dropped, until none is; then the candidates
    # in an unbroken row from each
    # end join (the greatest set that only the kernel reaches).
    while True:
        cand = set()
        for a in out:
            for step in (-1, 1):
                i = pos[a] + step
                while 0 <= i < len(starts) and abs(i - pos[a]) <= SN_GAP and starts[i] not in out \
                        and starts[i] not in names and starts[i] != dol.entry:
                    cand.add(starts[i])
                    i += step
        known = out | cand

        def inside(r):
            return r in known or (isinstance(r, tuple) and members[r[1]] & known)
        changed = True
        while changed:
            changed = False
            for c in list(cand):
                r = refs.get(c, set())   # (none at all: code nothing reaches, which can stay in the row)
                if not all(inside(x) for x in r):
                    cand.discard(c)
                    known = out | cand
                    changed = True
        joined = set()
        for a in out:
            for step in (-1, 1):
                i, bridge = pos[a] + step, []
                while 0 <= i < len(starts) and starts[i] in cand:
                    if refs.get(starts[i]):
                        joined.update(bridge + [starts[i]])   # (one nothing reaches joins only between two that do)
                        bridge = []
                    else:
                        bridge.append(starts[i])
                    i += step
        if not joined:
            return out
        out |= joined


HELPER_NEAR = 4   # (a library's helper has one of that library's functions this close, in functions)


def library_helpers(dol, funcs, names, inside):
    """{function start: layer index or 'debugger'} of the unnamed functions that only an SDK
    library's own code calls: every reference to it is a call, branch or fall-through from
    named functions (or ones already counted, inside) of one library, none from the game and no
    pointer to it anywhere. A library's static helpers: the reference pack can't name them when
    their code is too short or too common to key, and when they sit at the end of their library
    (SI's CompleteTransfer in Brawl, before SIInterruptHandler) between_named doesn't see them.
    The game's own code is never called that way (a library calls the game only through a
    callback's pointer). It must also lie among that library's code (HELPER_NEAR). Repeated, so
    a helper's own helpers next to it join too."""
    funcs = sorted(funcs, key=lambda f: f['start'])
    starts = [f['start'] for f in funcs]
    pos = {a: i for i, a in enumerate(starts)}
    _, refs, _ = _uses(dol, funcs)
    out = {}

    def key(a):
        if a in names:
            return library_key(names[a])
        return inside.get(a, out.get(a))
    grew = True
    while grew:
        grew = False
        for a, r in refs.items():
            if a in names or a in inside or a in out or not r:
                continue
            if any(x is None or isinstance(x, tuple) for x in r):
                continue   # (a pointer to it: a callback anyone may call)
            keys = {key(x) for x in r}
            if len(keys) != 1 or None in keys:
                continue
            k = keys.pop()
            # (and it lies among its library's code: one of the HELPER_NEAR functions on either
            # side is that library's. A game function the library seems to call, as main from a
            # named __start, is elsewhere)
            i = pos[a]
            if any(key(starts[j]) == k for j in range(max(0, i - HELPER_NEAR), min(len(starts), i + HELPER_NEAR + 1)) if j != i):
                out[a] = k
                grew = True
    return out


DRAWS = ('GXBegin', 'GXCallDisplayList')   # (what code that draws calls; the GX library's own functions don't)


def hardware_neighbours(dol, funcs, names, inside, access):
    """{function start: layer index} of the unnamed functions whose hardware use is all one
    layer's and that sit among that layer's library code (HELPER_NEAR): the library's own
    functions the reference pack doesn't name in this SDK build, called by the game too, so
    library_helpers doesn't take them (GX's performance counters after GXClearGPMetric,
    GXReadXfRasMetric and kin, in Batman Begins, TimeSplitters and Excite Truck). Not one that
    starts drawing (DRAWS): that is the game drawing with its own vertex writes (Luigi's
    Mansion's 8000b014, next to a lookalike GXReadDrawSync); the library's own functions don't
    draw. access is scan's {block: function starts}."""
    blocks = {}
    for b, fs in access.items():
        for f in fs:
            blocks.setdefault(f, set()).add(b)
    starts = sorted(f['start'] for f in funcs)
    pos = {a: i for i, a in enumerate(starts)}

    def key(a):
        return library_key(names[a]) if a in names else inside.get(a)
    out = {}
    for f, bs in blocks.items():
        if f in names or f in inside or f not in pos:
            continue
        own = [li for li, (_, _, lb) in enumerate(LAYERS) if bs <= set(lb)]
        if len(own) != 1:
            continue
        end = starts[pos[f] + 1] if pos[f] + 1 < len(starts) else f + 4
        calls = {_branch_target(a, w) for a, w in _words_between(dol, f, end).items() if w >> 26 == 18 and w & 1}
        if any(names.get(c) in DRAWS for c in calls):
            continue
        i = pos[f]
        if any(key(starts[j]) == own[0] for j in range(max(0, i - HELPER_NEAR), min(len(starts), i + HELPER_NEAR + 1)) if j != i):
            out[f] = own[0]
    return out


def analyse(dol_path, funcs_path, names, report=None):
    """The layers: [{'name', 'named', 'bypass': [addr], 'inline_pipe': n, 'runtime': {block: per s},
    'ready'}] and the report's other lines."""
    dol = Dol(dol_path)
    funcs = json.load(open(funcs_path))
    access = scan(dol, funcs)
    # (only writes block a layer: a read of a register the runtime keeps as the hardware would
    # can't put the library's own picture of it out of step. Pokemon XD's code reads the CPU
    # FIFO's write pointer, Batman Begins' font code the video's cable status, nothing more.
    # Not the DSP's mailbox, whose read takes the mail)
    writes = scan(dol, funcs, stores_only=True, skip_shared=True)
    blocking = scan(dol, funcs, skip_shared=True)
    hw, other = read_report(report)
    inside = between_named(funcs, names)
    for a in sn_kernel(dol, funcs, names):
        inside.setdefault(a, 'debugger')   # (no layer's: its hardware use doesn't block one)
    dead = unreferenced(dol, funcs)   # (never runs: blocks nothing, and isn't the inline pipe's)
    inside.update(library_helpers(dol, funcs, names, inside))
    inside.update(hardware_neighbours(dol, funcs, names, inside, access))
    layers = []
    for li, (name, prefixes, blocks) in enumerate(LAYERS):
        named = sorted(a for a, n in names.items() if n.startswith(prefixes))
        named_set = set(named) | {a for a, l in inside.items() if l == li}
        all_named = set(names) | set(inside)
        bypass, reads, inline = set(), set(), 0
        for b in blocks:
            for f in blocking.get(b, ()):
                if f in dead:
                    continue
                if f in named_set or (f in all_named and b != 'GXFIFO'):
                    continue   # (the library's own code, or another SDK library's: replaced with the SDK)
                if b == 'GXFIFO' and f not in names:
                    inline += 1   # (GX's vertex macros in the game's code: the native layer's work list;
                    # an unnamed function only counted as another library's draws like the game)
                    continue
                if b != 'DSP' and f not in writes.get(b, ()):
                    reads.add(f)   # (not the DSP's: reading its mailbox takes the mail)
                    continue
                bypass.add(f)
        layers.append({'name': name, 'named': len(named), 'bypass': sorted(bypass), 'reads': sorted(reads), 'inline_pipe': inline,
                       'runtime': {b: hw[b] for b in blocks if b in hw}, 'ready': bool(named) and not bypass})
    return layers, other


# Libraries only the Wii has: a GameCube game's function named after one of them is a lookalike
WII_ONLY = ('WPAD', '__WPAD', 'KPAD', 'WUD', '__WUD', 'WENC', 'NAND', '__NAND', 'SC', '__SC',
            'IPC', '__IPC', 'IOS', 'ES_', '__ES')
# The fewest instructions a function needs to be named here by its code alone. A name in
# native_names.json reaches the runtime's overrides, which replace the game's function; a
# short function's masked code (tools/sdk_find.py code_hash) is shared by many unrelated
# ones. Star Fox Adventures' 800431a4, 7 instructions (interrupts off, read a small-data
# word, interrupts back on), matched Brawl's WPADIsMotorEnabled; the runtime's override made
# it return 0 and the game stopped drawing after its first 39 frames.
MIN_WORDS = 16


def func_blocks(dol_path, funcs_path):
    """{function start: set of hardware blocks its code reads or writes} (scan, inverted)."""
    out = {}
    for b, fs in scan(Dol(dol_path), json.load(open(funcs_path))).items():
        for f in fs:
            out.setdefault(f, set()).add(b)
    return out


def _layer_blocks(name):
    """The hardware blocks of the layer whose library a function name belongs to."""
    for _, pre, blocks in LAYERS:
        if name.startswith(pre):
            return set(blocks)
    return set()


# SDK functions that are just one hardware register access each, whose native version does that
# access in the runtime (runtime/hw/native_ipc.cpp): the Wii IPC library's accessors of the IOS
# link's registers, which its own interrupt handlers bypass (so no "ios" layer is ever ready, and
# none needs to be: an accessor keeps no picture of the hardware). Named by sdk_libs.EXACT.
REGISTER_ACCESSORS = ('IPCReadReg', 'IPCWriteReg',
                      # (and the library's two interrupt handlers, the only other code of it on those
                      # registers: their native versions keep all their state in the game's memory too)
                      'IPCInterruptHandler', 'IpcReplyHandler')
# Static functions of a library whose names have no library prefix (named by sdk_libs.EXACT or the
# reference pack's hash; EXIBios.c's TCIntrruptHandler): the prefix of the library they belong
# to, so they come with its layer
LAYER_STATICS = {'getCurrentFieldEvenOdd': 'VI', 'Read': 'DVD', 'TCIntrruptHandler': 'EXI', 'stateBusy': 'DVD', 'cbForStateBusy': 'DVD'}
# The GX library's CPU accesses of the embedded frame buffer: one EFB load or store each (the
# address built with oris 0xC800, which scan doesn't follow, so they are shorter than MIN_WORDS
# with no hardware seen). Their native versions (runtime/gx/native_gx.cpp) keep no picture of the
# hardware and check the game's words first, so like REGISTER_ACCESSORS they are given whatever
# the graphics layer's state; named by sdk_libs.EXACT or the reference pack
EFB_ACCESSORS = ('GXPeekARGB', 'GXPokeARGB', 'GXPeekZ', 'GXPokeZ')
# A game's own functions (no SDK library's) that a native override replaces, named by
# sdk_libs.EXACT by their own code: given with the layer whose hardware they use, when that
# layer is ready. Only here: for the layer analysis (library_of) they stay the game's code, so
# their accesses are still listed as the game's own (Pokemon XD's FIFO wrap check reads the CPU
# FIFO's write pointer; runtime/gx/native_gx.cpp)
GAME_OWN = {'XDFifoWrapCheck': 'GX'}


def ready_names(names, ready, sizes=None, console='gc', touches=None):
    """{name: address} of the named library functions of the ready layers (names given once: a
    name the game has twice is left out, as the runtime overrides one address per name).
    sizes: {address: instructions}; a function shorter than MIN_WORDS is left out, unless its
    code reads or writes its own layer's hardware (touches: func_blocks): that code is its
    library's own (the DSP library's mail functions, 4-6 instructions each, on the DSP's
    mailbox registers), not a lookalike. A GameCube game (console 'gc') gets no name of a
    Wii-only library."""
    prefixes = tuple(p for name, pre, _ in LAYERS if name in ready for p in pre)
    seen, out = set(), {}
    for a, n in sorted(names.items()):
        if n in REGISTER_ACCESSORS:
            # (named by their exact code, so no lookalike; and the same as one register access,
            # so nothing else touching the hardware can put them out of step: given always)
            if console != 'gc':
                out[n] = a
            continue
        if n in EFB_ACCESSORS:
            # (one EFB access each: given always, once; a name the game has twice is left out)
            if n in seen:
                out.pop(n, None)
            else:
                seen.add(n)
                out[n] = a
            continue
        # (a static function counts as its library's; a game's own one as its layer's: GAME_OWN)
        lib = LAYER_STATICS.get(n) or GAME_OWN.get(n) or n
        if not lib.startswith(prefixes):
            continue
        if console == 'gc' and n.startswith(WII_ONLY):
            continue
        if sizes is not None and sizes.get(a, 0) < MIN_WORDS and \
                not (touches and touches.get(a, set()) & _layer_blocks(lib)):
            continue
        if n in seen:
            out.pop(n, None)
            continue
        seen.add(n)
        out[n] = a
    return out


def report_text(layers, other):
    t = ['Native layers: what each SDK library would need to be made native for this game',
         '(tools/native_layers.py; docs/fully-native.md)', '=' * 60]
    for l in layers:
        rt = ', '.join(f'{b} {v:.0f}/s' for b, v in l['runtime'].items()) or 'no data from playing'
        t.append(f"{l['name']:12} {'ready' if l['ready'] else 'blocked':8} {l['named']:4} library functions named, "
                 f"{len(l['bypass'])} other functions touch its hardware"
                 + (f", {l['inline_pipe']} functions with inline GX command writes" if l['inline_pipe'] else '')
                 + f"; while playing: {rt}")
        if not l['named']:
            t.append('    blocked: none of its library functions named (tools/sdk_libs.py reference pack)')
        for a in l['bypass'][:30]:
            t.append(f'    hardware access outside the library: {a:08x}')
        for a in l.get('reads', [])[:30]:
            t.append(f'    reads its hardware outside the library (not blocking): {a:08x}')
    for k in ('interpreted', 'dsp', 'graphics', 'seconds'):
        if k in other:
            t.append(f'{k}: {other[k]}')
    return '\n'.join(t) + '\n'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('dol')
    ap.add_argument('functions')
    ap.add_argument('sdk_libs')
    ap.add_argument('--report', help='native_report.txt written while playing')
    ap.add_argument('--out')
    a = ap.parse_args()
    layers, other = analyse(a.dol, a.functions, read_names(a.sdk_libs), a.report)
    text = report_text(layers, other)
    if a.out:
        open(a.out, 'w').write(text)
    else:
        sys.stdout.write(text)
    return 0


if __name__ == '__main__':
    sys.exit(main())
