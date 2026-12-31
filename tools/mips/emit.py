# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes the functions flow.py found as C.

One C function per function of the program, so the compiler sees it whole and a native one can
take its place. Each block is a label; the function is entered at any of them through s->pc, and
leaves by setting s->pc: a call is a jump that set r31, the host's stack never grows with the
game's, and a thread switch or an interrupt is only another address. runtime/mips/mips_state.h
has the macros, mips_code.h finds the functions through the tables written here, mips_run.h runs them.

  files = write(prog, name='main')     {file name: text}

A program that moves (flow.Piece's relocs) is written with the addresses it was built for, and `D`,
how far it lies from them, added wherever an address leaves the C code.

Delay slots: the branch's condition (or target) is worked out first, then the slot's instruction
runs, then the jump happens. Load delay (R3000A): a load's value waits in a local variable while
the next instruction runs, but only where that instruction could tell; where the next
instruction isn't known (a load in the slot of `jr`), the function leaves with the value in
s->pend_reg / pend_val and the dispatcher sorts it out.
"""
import bisect

from .flow import RELOC_FIELD, _blood, goes_always
from .semantics import hexu

RELOC_LETTER = {'hi': 'h', 'lo': 'l', '16': 'l', '26': 'j', '32': 'w'}

UNKNOWN = object()   # "the next instruction isn't known here"


def sees_old(insn, loaded):
    """Whether it matters that the load of the registers `loaded` lands only after insn: insn reads
    one of them, or loads it again (then the first value never lands, and the instruction after
    insn still sees what was there before both)."""
    return bool((insn.reads | insn.delayed) & loaded)


def _shows_time(insn):
    """Whether what it does depends on the time it runs at, or sets a time."""
    return bool(insn.mem or insn.row.cop is not None or insn.row.hilo or insn.flow in ('trap', 'eret', 'sync'))


class BlockWriter:
    """What a variant's emit(insn, ctx) works with (semantics.py lists what it may use), while the
    lines of one block are written. `scratch` is the plug's own: empty at every block's start."""

    def __init__(self, fw, block):
        self.fw, self.block = fw, block
        self.delay = fw.prog.variant.has('LOAD_DELAY')
        self.lines, self.scratch = [], {}
        self.pending = None      # (register, C variable): a load the current instruction must not see
        self.interpret_next = False   # set by block_end: whatever comes next is the interpreter's
        self.insn, self.slot, self.left, self._aside, self._new = None, 0, 0, False, None
        # the load that the instructions after it may overlap: its register, whether the next one still can't, how many have
        self.waits = fw.prog.variant.has('WAITS')
        self.over, self.over_new, self.overlapped, self.after_load = None, False, 0, False

    # ---- for the meaning plugs ----
    def src(self, n):
        return f'R32({n})' if n else '0u'

    def put(self, n, value, macro='W32'):
        if n == 0:
            return []
        if self.pending and self.pending[0] == n:
            self.pending = None   # this write comes after the load's: the load's value is lost
        return [f'{macro}({n}, {value});']

    def full(self, n):
        """The whole register, where registers are wider than 32 bits."""
        return self.src(n) if self.fw.prog.variant.bits == 32 else f'RFULL({n})' if n else '0ull'

    def put_full(self, n, value):
        return self.put(n, value, 'W32' if self.fw.prog.variant.bits == 32 else 'WFULL')

    def pc(self, insn):
        """The address of an instruction."""
        return self.fw.at(insn.pc)

    def imm(self, insn, full=False):
        """The immediate as the instruction uses it: sign-extended, or not for ANDI, ORI, XORI. full:
        as wide as a register."""
        wide = full and self.fw.prog.variant.bits == 64
        kind, target = self.fw.prog.relocs.get(insn.pc, (None, 0))
        unsigned = insn.row.form == 't,s,uimm'
        if kind is None:
            v = insn.uimm if unsigned else insn.imm
            return f'0x{v & 0xFFFFFFFFFFFFFFFF:X}ull' if wide else hexu(v)
        if kind not in ('lo', '16'):
            raise ValueError(f'a relocation of kind {kind} at {insn}')
        there = self.fw.at(target)
        if unsigned:
            return f'({there} & 0xFFFFu)'
        return f'MIPS_SX32(MIPS_LO16({there}))' if wide else f'MIPS_LO16({there})'

    def upper(self, insn):
        """LUI's value (32 bits)."""
        kind, target = self.fw.prog.relocs.get(insn.pc, (None, 0))
        if kind is None:
            return hexu(insn.uimm << 16)
        if kind != 'hi':
            raise ValueError(f'a relocation of kind {kind} at {insn}')
        return f'MIPS_HI16({self.fw.at(target)})'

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
        return (f'{{ {land}{where}{back}mips_raise(s, {code}, {self.pc(self.insn)}, {self.slot}, {cop}); '
                'return; }')

    def leave_as_is(self):
        """After an access that faulted: the console has set where to go on."""
        land = f'W32({self.pending[0]}, {self.pending[1]}); ' if self.pending else ''
        return f'{{ {land}MIPS_CYCLES(s, -{self.left}); return; }}'

    # ---- waits (feature WAITS): the processor goes on while a load is on its way, until something needs its register ----
    def _overlap(self, insn):
        """Before `insn`: its cache line, where it begins one; accounts for the overlap so far where time can be seen, and
        ends it where the register is named."""
        if insn.pc % 16 == 0 and insn is not self.block.insns[0]:
            # another line of the instruction cache: if it isn't there, nothing overlaps the last load any more, unless that
            # is the instruction just before
            self._overlap_done()
            self.lines.append(f'MIPS_CACHE_LINE{"_AFTER_LOAD" if self.over is not None and self.over_new else ""}(s, {self.pc(insn)});')
        if self.over is None:
            return
        named = not self.over_new and (insn.reads | insn.writes | insn.delayed) >> self.over & 1
        if not self.over_new:
            self.overlapped += 1
        self.over_new = False
        if named or _shows_time(insn):
            self._overlap_done()
        if named:
            self.lines.append('MIPS_OVERLAP_END(s);')
            self.over = None

    def _overlap_done(self):
        if self.overlapped:
            self.lines.append(f'MIPS_OVERLAP(s, {self.overlapped});')
            self.overlapped = 0

    def _overlap_ahead(self, addr):
        """Before going on at addr: how many of the instructions there still overlap the last load. Where a line of the
        instruction cache begins that isn't there, that ends, but not for the instruction right after the load."""
        if self.over is None:
            return []
        n, new, lines = 0, self.over_new, []
        for a, names in self.fw.may_overlap(addr):
            if not new and a is not None and (a == addr or a % 16 == 0):
                lines.append((n, self.fw.at(a)))
            n += not new
            named = not new and names >> self.over & 1
            new = False
            if named:
                break
        count = str(n)
        for before, line in reversed(lines):
            count = f'MIPS_IS_CACHED(s, {line}) ? {count} : {before}'
        return [f'MIPS_OVERLAP_AHEAD(s, {count});'] if n else []

    def _overlap_left(self):
        """Before going on at an address only the run knows (a return, a call through a pointer): which register is still on
        its way. The function that is entered there counts what overlaps (FunctionWriter.text)."""
        return [] if self.over is None else [f'MIPS_OVERLAP_LEFT(s, {self.over}, {int(self.over_new)});']

    # ---- one block ----
    def _run(self, insn, following, left, slot=0):
        self.insn, self.left, self.slot, self._new = insn, left, slot, None
        if self.waits:
            self._overlap(insn)
        self._aside = bool(self.delay and insn.delayed
                           and (following is UNKNOWN or sees_old(following, insn.delayed)))
        if self._aside:
            self.lines.append(f'uint32_t ld_{insn.pc:08X};')
        self.lines += self.fw.prog.variant.emit(insn, self)
        self._land()
        self.pending = self._new
        if self.waits:
            if insn.delayed or (insn.mem and not insn.mem[2]):
                self.over, self.over_new, self.overlapped = insn.rt, True, 0
            self.after_load = bool(insn.delayed)

    def _land(self):
        if self.pending:
            self.lines.append(f'W32({self.pending[0]}, {self.pending[1]});')
            self.pending = None

    def write(self):
        b, insns = self.block, self.block.insns
        cost = self.fw.prog.variant.cost
        count = len(insns)
        still = [sum(cost(i) for i in insns[n + 1:]) for n in range(count)]   # what comes after each costs
        jumps = b.kind in ('branch', 'jump', 'call', 'jump_reg', 'call_reg')
        straight = insns[:-2] if jumps else insns
        for n, i in enumerate(straight):
            following = insns[n + 1] if n + 1 < count else UNKNOWN
            if i.flow == 'trap':   # (a system call done natively goes on after it)
                self.lines.append(f's->pc = {self.fw.at(i.pc + 4)};')
            self._run(i, following, still[n])
        if self.fw.prog.variant.block_end:
            self.lines += self.fw.prog.variant.block_end(self) or []
        if b.kind in ('trap', 'eret'):
            return self.lines + self._flag() + ['return;']
        if not jumps:
            self._overlap_done()
            self.lines += self._go(b.next, True)
            return self.lines

        jump, slot = insns[-2:]
        self.insn, self.left, self.slot = jump, cost(slot), 0
        if self.waits:
            self._overlap(jump)
            self.after_load = False
        if b.kind == 'branch':
            self.lines.append(f'const int taken = {self.fw.prog.variant.condition(jump, self)};')
        elif b.kind in ('jump_reg', 'call_reg'):
            self.lines.append(f'const uint32_t to = {self.src(jump.rs)};')
        if jump.writes:
            link = next(n for n in range(32) if jump.writes >> n & 1)
            self.lines += self.put(link, self.fw.at(jump.pc + 8))
        self._land()
        slot_pc = []
        if slot.flow == 'trap':   # (so that a system call done natively knows where to go on)
            target = 'to' if b.target is None else self.fw.at(b.target)
            if b.kind == 'branch' and not jump.likely:
                target = f'taken ? {target} : {self.fw.at(b.end)}'
            slot_pc = [f's->pc = {target};']
        if jump.likely:
            # the slot belongs to the taken side only
            back = '' if self.fw.prog.variant.skipped_slot_costs else f'MIPS_CYCLES(s, -{cost(slot)}); '
            self.lines += [f'if (!taken) {{ {back}{" ".join(self._go(b.end, True))} }}', *slot_pc]
            self._run(slot, UNKNOWN, 0, 1)
            self.lines += self._again() + self._go(b.target)
            return self.lines
        self.lines += slot_pc
        self._run(slot, UNKNOWN, 0, 1)
        self._overlap_done()
        if b.kind == 'branch':
            self.lines += ['if (taken) {', *self._again(), *self._go(b.target), '}', *self._go(b.end, True)]
        elif b.kind in ('jump', 'call'):
            self.lines += self._go(b.target)
        else:
            self.lines += self._go_reg(b.table)
        return self.lines

    def _again(self):
        """Before a branch back to its own block's start: what the console wants done there."""
        again = self.fw.prog.variant.again
        return again(self) if again and self.block.target == self.block.start else []

    def _flag(self):
        return ['MIPS_TO_INTERPRETER(s);'] if self.interpret_next else []

    def _go(self, addr, falls=False):
        """Leaves the block for a fixed address, landing a load that is still on its way when the
        instruction there doesn't read it. falls: not by a jump that was taken."""
        fw, there = self.fw, self.fw.prog.insn(addr)
        if addr in fw.prog.imports:
            return self._import(addr)
        return self._overlap_ahead(addr) + self._go_there(addr, there, falls)

    def _go_there(self, addr, there, falls):
        fw = self.fw
        land, wait = [], False
        if self.pending:
            reg, var = self.pending
            wait = there is None or sees_old(there, 1 << reg)
            land = [f'W32({reg}, {var});']
            late = f'MIPS_LEAVE_PENDING(s, {fw.at(addr)}, {reg}, {var});'
            if wait:
                return self._flag() + [late]
        if self.block.sync or self.interpret_next:
            return self._flag() + ([late] if land else [f's->pc = {fw.at(addr)};', 'return;'])
        if addr in fw.function.blocks:
            if falls and fw.check == 'taken' and fw.prog.variant.runs_past(self.block.insns[-2] if self.block.kind == 'branch' else None):
                fw.fallen.add(addr)
                return land + [f'goto F_{addr:08X};']
            return land + [f'goto L_{addr:08X};']
        index = fw.index.get(addr)
        if index is None:
            return [late] if land else [f's->pc = {fw.at(addr)};', 'return;']
        name = fw.fn_name(addr)
        if land:
            # (what the function starts with is only known while memory holds its bytes)
            return [f'if (s->code_ok[{fw.base} + {index}] == 1) {{', *land,
                    f'MIPS_GO(s, {fw.at(addr)}, {fw.base} + {index}, {name});', '}', late]
        return [f'MIPS_GO(s, {fw.at(addr)}, {fw.base} + {index}, {name});']

    def _import(self, addr):
        """A call of the console's system. The stub's two instructions (jr ra and what the console put
        in its slot) are charged, not run."""
        fw, out = self.fw, []
        if self.pending:
            out = [f'W32({self.pending[0]}, {self.pending[1]});']
        out += [*self._flag(), f's->pc = {self.src(31)};', 'MIPS_CYCLES(s, 2);',
                f'MIPS_IMPORT(s, &mips_imports_{fw.name}[{sorted(fw.prog.imports).index(addr)}]);']
        back = self.block.end
        if self.block.kind == 'call' and back in fw.function.blocks and not self.block.sync and not self.interpret_next:
            out.append(f'if (s->pc == {fw.at(back)}) goto L_{back:08X};')
        return out + ['return;']

    def _go_reg(self, table):
        left = self._overlap_left()
        if self.pending:
            return left + self._flag() + [f'MIPS_LEAVE_PENDING(s, to, {self.pending[0]}, {self.pending[1]});']
        known = [] if self.block.sync or self.interpret_next else sorted({t for t in table if t in self.fw.function.blocks})
        out = []
        if known:
            out = [f'switch (to{self.fw.back}) {{', *(f'case {hexu(t)}: {" ".join([*self._overlap_ahead(t), f"goto L_{t:08X};"])}' for t in known), 'default: break;', '}']
        return out + left + self._flag() + ['s->pc = to;', 'return;']


class FunctionWriter:
    def __init__(self, prog, name, check='block'):
        self.prog, self.name, self.check = prog, name, check
        self.base = f'mips_base_{name}'
        self.index = {f.start: n for n, f in enumerate(prog.functions)}
        self.back = ' - D' if prog.moves else ''   # from a run-time address to the one in the tables
        self.function, self.fallen = None, set()

    def at(self, addr):
        """An address of the program at run time."""
        return f'({hexu(addr)} + D)' if self.prog.moves else hexu(addr)

    def fn_name(self, start):
        return f'mips_{self.name}_{start:08X}'

    def may_overlap(self, addr, most=8):
        """[(address, the registers it names)]: the instructions from addr on that a load made before them may overlap, as long as
        they don't name its register: up to the first where time can be seen, `most` at most. Beyond a jump the address is None (its
        block looks after the instruction cache itself: a missing line ends the overlap); where a branch may go either way, what
        either way names."""
        out, jump = [], None
        for a in range(addr, addr + 4 * most, 4):
            insn = self.prog.insn(a)
            if insn is None:
                return out
            out.append((a, insn.reads | insn.writes | insn.delayed))
            if _shows_time(insn):
                return out
            if jump is not None:
                break
            jump = insn if insn.has_slot else None
        else:
            return out
        if jump.target is None or jump.likely:
            return out
        ways = [jump.target] if jump.flow != 'branch' or goes_always(jump) else [jump.target, a + 4]
        if any(w in self.prog.imports for w in ways):
            return out
        after = [[names for _, names in self.may_overlap(w, most - len(out))] for w in ways]
        return out + [(None, either[0] | either[-1]) for either in zip(*after)]

    def _entry(self, b, returns):
        """One line of the switch a function is entered through. Where a return or a pointer may lead, a load can still be on its
        way (BlockWriter._overlap_left): the instructions here that don't name its register overlap it."""
        go = f'goto L_{b.start:08X};'
        named = self.may_overlap(b.start) if b.start in returns else None
        if not named:
            return f'    case {hexu(b.start)}: {go}'
        masks = ', '.join(hexu(m & 0xFFFFFFFF) for _, m in named)
        here = sum(a is not None for a, _ in named)
        return (f'    case {hexu(b.start)}: if (over) {{ static const uint32_t named[] = {{ {masks} }}; '
                f'MIPS_OVERLAP_HERE(s, over, {self.at(b.start)}, named, {here}, {len(named)}); }} {go}')

    def text(self, function):
        self.function, self.fallen = function, set()
        blocks = [function.blocks[a] for a in sorted(function.blocks)]
        texts = [BlockWriter(self, b).write() for b in blocks]
        out = [f'void {self.fn_name(function.start)}(MipsState* s)', '{']
        if self.prog.moves:
            out += [f'    const uint32_t D = s->code_move[mips_number_{self.name}];']
        returns = set()
        if self.prog.variant.has('WAITS'):
            out += ['    const uint32_t over = MIPS_OVERLAP_TAKE(s);', '    (void)over;']
            returns = {function.start} | {b.end for b in blocks if b.kind in ('call', 'call_reg')}
        out += [f'    switch (s->pc{self.back})', '    {']
        out += [self._entry(b, returns) for b in blocks]
        out += ['    default: return; /* (never: the tables hold only the addresses above) */', '    }']
        for b, text in zip(blocks, texts):
            out += [f'L_{b.start:08X}:', f'    MIPS_CHECK(s, {self.at(b.start)});']
            if b.start in self.fallen:
                out += [f'F_{b.start:08X}:']
            if self.prog.variant.has('WAITS'):   # (the lines it enters further on: _overlap)
                out += [f'    MIPS_CACHE_LINE(s, {self.at(b.start)});']
            out += [f'    MIPS_CYCLES(s, {sum(self.prog.variant.cost(i) for i in b.insns)});']
            out += ['    {']
            out += ['        ' + line for line in text]
            out += ['    }']
        return '\n'.join(out + ['}', ''])


def hash_words(data, h=2166136261):
    """mips_code.h mips_hash_words."""
    for n in range(0, len(data) - 3, 4):
        h = (h ^ int.from_bytes(data[n:n + 4], 'little')) * 16777619 & 0xFFFFFFFF
    return h


def _around(ranges, a):
    """The ranges (sorted) that may hold a: two at most share a delay slot."""
    k = bisect.bisect_right(ranges, (a, 0xFFFFFFFF, 0))
    return [(lo, hi) for lo, hi, _ in ranges[max(k - 3, 0):k]]


def _string(text):
    return '"' + ''.join(c if c.isalnum() and c.isascii() or c in '_- .' else f'\\{ord(c) & 255:03o}' for c in text) + '"'


def _bytes(prog, lo, hi):
    """The program's bytes, with the fields the console's loader fills in left at 0."""
    for p in prog.pieces:
        if p.base <= lo and hi <= p.end:
            data = bytearray(p.data[lo - p.base:hi - p.base])
            order = 'little' if prog.variant.little else 'big'
            for a in range(lo, hi, 4) if prog.relocs else ():
                if a in prog.relocs:
                    w = int.from_bytes(data[a - lo:a - lo + 4], order) & ~RELOC_FIELD[prog.relocs[a][0]]
                    data[a - lo:a - lo + 4] = w.to_bytes(4, order)
            return bytes(data)
    raise ValueError(f'{lo:08x}-{hi:08x} is not inside one piece')


def write(prog, name='main', bus='mips_bus.h', per_file=400, check='block', suffix='.c'):
    """The program's C files. `name`: which piece of code this is (letters, digits, _); its table is
    `mips_piece_<name>`. `bus`: the console's header. `check`: where a function looks whether its time
    is over: at the start of every 'block', or only where a 'taken' jump lands (then code after an
    untaken branch runs on, as in emulators that count time at jumps). `suffix`: '.cpp' for a console
    whose own macros are C++."""
    assert check in ('block', 'taken'), check
    head = f'/* made by tools/mips/emit.py: do not edit */\n#include "{bus}"\n#include "mips_ops.h"\n'
    head += ''.join(f'#include "{h}"\n' for h in prog.variant.headers)
    blood = _blood()
    texts = blood and blood.write(prog, name, head, per_file, check, _string)
    if texts is None:
        return _write(prog, name, head, per_file, check, suffix)
    files = dict(zip([f'{name}_functions.h', *(f'{name}_code_{n}{suffix}' for n in range(len(texts) - 2)), f'{name}_table{suffix}'], texts))
    if blood.blood_run.checking():
        blood.same_files(_write(prog, name, head, per_file, check, suffix), files)
    return files


def _write(prog, name, head, per_file, check, suffix):
    """write(), in Python."""
    fw = FunctionWriter(prog, name, check)
    decls = [f'extern uint32_t {fw.base};', f'extern uint32_t mips_number_{name};',
             f'extern const MipsImport mips_imports_{name}[];', f'extern const MipsPiece mips_piece_{name};'] + [f'void {fw.fn_name(f.start)}(MipsState* s);' for f in prog.functions]
    files = {f'{name}_functions.h': '#pragma once\n' + '\n'.join(decls) + '\n'}
    for n in range(0, len(prog.functions), per_file):
        body = '\n'.join(fw.text(f) for f in prog.functions[n:n + per_file])
        files[f'{name}_code_{n // per_file}{suffix}'] = f'{head}#include "{name}_functions.h"\n\n{body}'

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
    imports = [f'    {{ {hexu(a)}, {_string(library)}, {hexu(number)} }},'
               for a, (library, number) in sorted(prog.imports.items())]
    # only the fields inside compiled code: the lookup reads these, not the console's loader
    code = sorted(ranges)
    inside = [(a, target, f"'{RELOC_LETTER[kind]}'") for a, (kind, target) in sorted(prog.relocs.items())
              if any(lo <= a < hi for lo, hi in _around(code, a))]
    files[f'{name}_table{suffix}'] = f'''{head}#include "{name}_functions.h"

uint32_t {fw.base};
uint32_t mips_number_{name};
static const MipsReloc relocs[] = {{
{rows(inside)}
    {{ 0, 0, 0 }} }};
const MipsImport mips_imports_{name}[] = {{
{chr(10).join(imports)}
    {{ 0, 0, 0 }} }};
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
    {len(funcs)}, {len(ranges)}, {len(entries)},
    &mips_number_{name}, relocs, mips_imports_{name}, {len(inside)}, {len(imports)}, {int(not prog.variant.little)} }};
'''
    return files
