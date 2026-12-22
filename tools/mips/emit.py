# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes the functions flow.py found as C.

One C function per function of the program, so the compiler sees it whole and a native one can
take its place. Each block is a label; the function is entered at any of them through s->pc, and
leaves by setting s->pc: a call is a jump that set r31, the host's stack never grows with the
game's, and a thread switch or an interrupt is only another address. runtime/mips/mips_state.h
has the macros, mips_code.h finds the functions through the tables written here, mips_run.h runs them.

  files = write(prog, name='main')     {file name: text}

Delay slots: the branch's condition (or target) is worked out first, then the slot's instruction
runs, then the jump happens. Load delay (R3000A): a load's value waits in a local variable while
the next instruction runs, but only where that instruction could tell; where the next
instruction isn't known (a load in the slot of `jr`), the function leaves with the value in
s->pend_reg / pend_val and the dispatcher sorts it out.
"""
from .semantics import condition, hexu

UNKNOWN = object()   # "the next instruction isn't known here"


def sees_old(insn, loaded):
    """Whether it matters that the load of the registers `loaded` lands only after insn: insn reads
    one of them, or loads it again (then the first value never lands, and the instruction after
    insn still sees what was there before both)."""
    return bool((insn.reads | insn.delayed) & loaded)


class BlockWriter:
    """What a variant's emit(insn, ctx) works with (semantics.py lists what it may use), while the
    lines of one block are written. `scratch` is the plug's own: empty at every block's start."""

    def __init__(self, fw, block):
        self.fw, self.block = fw, block
        self.delay = fw.prog.variant.has('LOAD_DELAY')
        self.lines, self.scratch = [], {}
        self.pending = None      # (register, C variable): a load the current instruction must not see
        self.insn, self.slot, self.left, self._aside, self._new = None, 0, 0, False, None

    # ---- for the meaning plugs ----
    def src(self, n):
        return f'R32({n})' if n else '0u'

    def put(self, n, value):
        if n == 0:
            return []
        if self.pending and self.pending[0] == n:
            self.pending = None   # this write comes after the load's: the load's value is lost
        return [f'W32({n}, {value});']

    def load(self, insn, value):
        n = insn.rt
        if n == 0:
            return [f'(void)({value});']
        if self.pending and self.pending[0] == n:
            self.pending = None
        if self._aside:
            self._new = (n, f'ld_{insn.pc:08X}')
            return [f'{self._new[1]} = {value};']
        return [f'W32({n}, {value});']

    def old_target(self, insn):
        if self.pending and self.pending[0] == insn.rt:
            return self.pending[1]
        return self.src(insn.rt)

    def trap(self, code, bad=None, cop=0):
        land = f'W32({self.pending[0]}, {self.pending[1]}); ' if self.pending else ''
        where = f's->cop0[MIPS_C0_BADVADDR] = {bad}; ' if bad else ''
        back = f'MIPS_CYCLES(s, -{self.left}); ' if self.left else ''
        return (f'{{ {land}{where}{back}mips_raise(s, {code}, {hexu(self.insn.pc)}, {self.slot}, {cop}); '
                'return; }')

    def leave_as_is(self):
        """After an access that faulted: the console has set where to go on."""
        land = f'W32({self.pending[0]}, {self.pending[1]}); ' if self.pending else ''
        return f'{{ {land}MIPS_CYCLES(s, -{self.left}); return; }}'

    # ---- one block ----
    def _run(self, insn, following, left, slot=0):
        self.insn, self.left, self.slot, self._new = insn, left, slot, None
        self._aside = bool(self.delay and insn.delayed
                           and (following is UNKNOWN or sees_old(following, insn.delayed)))
        if self._aside:
            self.lines.append(f'uint32_t ld_{insn.pc:08X};')
        self.lines += self.fw.prog.variant.emit(insn, self)
        self._land()
        self.pending = self._new

    def _land(self):
        if self.pending:
            self.lines.append(f'W32({self.pending[0]}, {self.pending[1]});')
            self.pending = None

    def write(self):
        b, insns = self.block, self.block.insns
        count = len(insns)
        jumps = b.kind in ('branch', 'jump', 'call', 'jump_reg', 'call_reg')
        straight = insns[:-2] if jumps else insns
        for n, i in enumerate(straight):
            following = insns[n + 1] if n + 1 < count else UNKNOWN
            self._run(i, following, count - n - 1)
        if self.fw.prog.variant.block_end:
            self.lines += self.fw.prog.variant.block_end(self) or []
        if b.kind == 'trap':
            return self.lines
        if not jumps:
            self.lines += self._go(b.next)
            return self.lines

        jump, slot = insns[-2:]
        self.insn, self.left, self.slot = jump, 1, 0
        if b.kind == 'branch':
            self.lines.append(f'const int taken = {condition(jump, self)};')
        elif b.kind in ('jump_reg', 'call_reg'):
            self.lines.append(f'const uint32_t to = {self.src(jump.rs)};')
        if jump.writes:
            link = next(n for n in range(32) if jump.writes >> n & 1)
            self.lines += self.put(link, hexu(jump.pc + 8))
        self._land()
        if jump.likely:
            # the slot belongs to the taken side only
            self.lines += [f'if (!taken) {{ MIPS_CYCLES(s, -1); {" ".join(self._go(b.end))} }}']
            self._run(slot, UNKNOWN, 0, 1)
            self.lines += self._go(b.target)
            return self.lines
        self._run(slot, UNKNOWN, 0, 1)
        if b.kind == 'branch':
            self.lines += ['if (taken) {', *self._go(b.target), '}', *self._go(b.end)]
        elif b.kind in ('jump', 'call'):
            self.lines += self._go(b.target)
        else:
            self.lines += self._go_reg(b.table)
        return self.lines

    def _go(self, addr):
        """Leaves the block for a fixed address, landing a load that is still on its way when the
        instruction there doesn't read it."""
        fw, there = self.fw, self.fw.prog.insn(addr)
        land, wait = [], False
        if self.pending:
            reg, var = self.pending
            wait = there is None or sees_old(there, 1 << reg)
            land = [f'W32({reg}, {var});']
            late = f'MIPS_LEAVE_PENDING(s, {hexu(addr)}, {reg}, {var});'
            if wait:
                return [late]
        if self.block.sync:
            return ([late] if land else [f's->pc = {hexu(addr)};', 'return;'])
        if addr in fw.function.blocks:
            return land + [f'goto L_{addr:08X};']
        index = fw.index.get(addr)
        if index is None:
            return [late] if land else [f's->pc = {hexu(addr)};', 'return;']
        name = fw.fn_name(addr)
        if land:
            # (what the function starts with is only known while memory holds its bytes)
            return [f'if (s->code_ok[{fw.base} + {index}] == 1) {{', *land,
                    f'MIPS_GO(s, {hexu(addr)}, {fw.base} + {index}, {name});', '}', late]
        return [f'MIPS_GO(s, {hexu(addr)}, {fw.base} + {index}, {name});']

    def _go_reg(self, table):
        if self.pending:
            return [f'MIPS_LEAVE_PENDING(s, to, {self.pending[0]}, {self.pending[1]});']
        known = [] if self.block.sync else sorted({t for t in table if t in self.fw.function.blocks})
        out = []
        if known:
            out = ['switch (to) {', *(f'case {hexu(t)}: goto L_{t:08X};' for t in known), 'default: break;', '}']
        return out + ['s->pc = to;', 'return;']


class FunctionWriter:
    def __init__(self, prog, name):
        self.prog, self.name = prog, name
        self.base = f'mips_base_{name}'
        self.index = {f.start: n for n, f in enumerate(prog.functions)}
        self.function = None

    def fn_name(self, start):
        return f'mips_{self.name}_{start:08X}'

    def text(self, function):
        self.function = function
        out = [f'void {self.fn_name(function.start)}(MipsState* s)', '{', '    switch (s->pc)', '    {']
        blocks = [function.blocks[a] for a in sorted(function.blocks)]
        out += [f'    case {hexu(b.start)}: goto L_{b.start:08X};' for b in blocks]
        out += ['    default: return; /* (never: the tables hold only the addresses above) */', '    }']
        for b in blocks:
            out += [f'L_{b.start:08X}:', f'    MIPS_CHECK(s, {hexu(b.start)});',
                    f'    MIPS_CYCLES(s, {len(b.insns)});', '    {']
            out += ['        ' + line for line in BlockWriter(self, b).write()]
            out += ['    }']
        return '\n'.join(out + ['}', ''])


def hash_words(data, h=2166136261):
    """mips_code.h mips_hash_words."""
    for n in range(0, len(data) - 3, 4):
        h = (h ^ int.from_bytes(data[n:n + 4], 'little')) * 16777619 & 0xFFFFFFFF
    return h


def _bytes(prog, lo, hi):
    for p in prog.pieces:
        if p.base <= lo and hi <= p.end:
            return p.data[lo - p.base:hi - p.base]
    raise ValueError(f'{lo:08x}-{hi:08x} is not inside one piece')


def write(prog, name='main', bus='mips_bus.h', per_file=400):
    """The program's C files. `name`: which piece of code this is (letters, digits, _); its table is
    `mips_piece_<name>`. `bus`: the console's header."""
    fw = FunctionWriter(prog, name)
    head = f'/* made by tools/mips/emit.py: do not edit */\n#include "{bus}"\n#include "mips_ops.h"\n#include "r3000a_cop0.h"\n'
    decls = [f'extern uint32_t {fw.base};'] + [f'void {fw.fn_name(f.start)}(MipsState* s);' for f in prog.functions]
    files = {f'{name}_functions.h': '#pragma once\n' + '\n'.join(decls) + '\n'}
    for n in range(0, len(prog.functions), per_file):
        body = '\n'.join(fw.text(f) for f in prog.functions[n:n + per_file])
        files[f'{name}_code_{n // per_file}.c'] = f'{head}#include "{name}_functions.h"\n\n{body}'

    funcs, ranges, entries = [], [], []
    for n, f in enumerate(prog.functions):
        own, h = f.ranges(), 2166136261
        for lo, hi in own:
            h = hash_words(_bytes(prog, lo, hi), h)
        funcs.append(f'    {{ {fw.fn_name(f.start)}, {hexu(h)}, {len(ranges)}, {len(own)} }},')
        ranges += [(lo, hi, n) for lo, hi in own]
        entries += [(a, n) for a in f.blocks]

    def rows(values):
        return '\n'.join('    { ' + ', '.join(hexu(v) for v in row[:-1]) + f', {row[-1]} }},' for row in values)
    files[f'{name}_table.c'] = f'''{head}#include "{name}_functions.h"

uint32_t {fw.base};
static const MipsFuncInfo funcs[] = {{
{chr(10).join(funcs)}
    {{ 0, 0, 0, 0 }} }};
static const MipsRange ranges[] = {{
{rows(ranges)}
    {{ 0, 0, 0 }} }};
static const MipsRange sorted[] = {{
{rows(sorted(ranges))}
    {{ 0, 0, 0 }} }};
static const MipsEntry entries[] = {{
{rows(sorted(entries))}
    {{ 0, 0 }} }};
const MipsPiece mips_piece_{name} = {{ "{name}", &{fw.base}, funcs, ranges, sorted, entries,
    {len(funcs)}, {len(ranges)}, {len(entries)} }};
'''
    return files
