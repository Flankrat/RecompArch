#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes N64 code that n64_finder.py found as C.

One C function per function of the program, so that the compiler sees it whole and a native one can take its place
(requirement 10). Each block is a label, and a function can be entered at any of them through c->pc. It leaves by
setting c->pc: a call is a jump that set register 31. What an instruction does is in runtime/n64/vr4300_ops.h, one
C function op_NAME(c, word) each; here is only the order: delay slots, branches, exceptions, where a block goes.

  files = write(prog, name)     {file name: text}; the table for vr4300_run.h is n64_piece_NAME
  interpreter()                 n64_interp.c: n64_step, from the same instruction table (vr4300.py)

Exceptions are precise (requirement 5): what comes before the instruction is in N64Cpu, nothing after it is, and
c->pc is at the handler. Code that isn't found is interpreted (requirement 8).

  python n64_emit.py game.z64 --out folder [--loaded OFFSET:ADDRESS:SIZE]...      all pieces of a cartridge
"""
import argparse
import os
import re
import sys

if __package__ in (None, ''):
    sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    from mips import isa, vr4300
else:
    from . import isa, vr4300

HEAD = '/* made by tools/mips/n64_emit.py: do not edit */\n#include "vr4300_run.h"\n'
FORMATS = {'s': 'F_S', 'd': 'F_D', 'w': 'F_W', 'l': 'F_L'}
# can't raise an exception, whatever the registers hold (and coprocessor 0 and 1 always can)
QUIET_FORMS = {'d,s,t', 'd,t,sa', 'd,t,s', 't,s,imm', 't,s,uimm', 't,uimm', 'd', 's', 's,t'}
CONDITIONS = {
    'beq': 'c->r[{s}] == c->r[{t}]', 'bne': 'c->r[{s}] != c->r[{t}]', 'blez': '(int64_t)c->r[{s}] <= 0',
    'bgtz': '(int64_t)c->r[{s}] > 0', 'bltz': '(int64_t)c->r[{s}] < 0', 'bgez': '(int64_t)c->r[{s}] >= 0',
    'bc1f': '!(c->fcr31 >> 23 & 1)', 'bc1t': '(c->fcr31 >> 23 & 1)'}


JUMPS = 'branch', 'jump', 'call', 'jump_reg', 'call_reg'


def hexu(v):
    return f'0x{v & 0xFFFFFFFF:08X}u'


def call(op, word):
    """The C expression that does instruction `op`; `word` a constant or the interpreter's variable."""
    name, _, fmt = op.partition('.')
    if name == 'c':
        return f'n64_compare(c, {word}, {FORMATS[op[-1]]})'
    if name in ('add', 'sub', 'mul', 'div') and fmt:
        return f'n64_float2(c, {word}, {("add", "sub", "mul", "div").index(name)}, {FORMATS[fmt]})'
    if name in ('sqrt', 'abs', 'neg') and fmt:
        return f'n64_float1(c, {word}, {("sqrt", "abs", "neg").index(name)}, {FORMATS[fmt]})'
    if name == 'mov':
        return f'op_mov_fmt(c, {word})'
    if name in ('cvt', 'round', 'trunc', 'ceil', 'floor'):
        to, _, of = fmt.partition('.')
        mode = ('round', 'trunc', 'ceil', 'floor', 'cvt').index(name)
        return f'n64_convert(c, {word}, {FORMATS[of]}, {FORMATS[to]}, {mode})'
    return f'op_{op.replace(".", "_")}(c, {word})'


def condition(op, s, t):
    """Whether a branch is taken, from the registers before its delay slot."""
    return CONDITIONS[re.sub('(al)?l?$', '', op) if op not in CONDITIONS else op].format(s=s, t=t)


def can_raise(row):
    return row.traps or row.cop is not None or row.mem is not None or row.form not in QUIET_FORMS


def calls_the_console(i):
    """io_read, io_write, cop0_read or cop0_write (vr4300_ops.h): time may be asked for."""
    return i.row.mem is not None or i.op in ('mtc0', 'dmtc0', 'tlbwr') or i.op in ('mfc0', 'dmfc0') and i.rd in (1, 9)


def may_stop(i):
    """The console may call n64_stop in there. (After Count or Random is read nothing has to be worked out anew.)"""
    return i.row.mem is not None or i.op in ('mtc0', 'dmtc0')


class Writer:
    def __init__(self, prog, name):
        self.prog, self.name, self.function = prog, name, None

    def symbol(self, start):
        return f'n64_{self.name}_{start:08X}'

    def one(self, i, left, slot=0):
        """One instruction that isn't a branch."""
        if not i.word:
            return []
        what = call(i.op, hexu(i.word))
        if not can_raise(i.row):
            return [f'{what};']
        out = [f'N64_TRY(c, {what}, {hexu(i.pc)}, {slot}, {left});']
        if left and calls_the_console(i):   # (n64_now has to be exact in there)
            out = [f'c->ahead = {left};', *out, 'c->ahead = 0;']
            if may_stop(i):                 # (left == 0: the next block finds nothing left)
                out.append(f'N64_STOPPED(c, {hexu(i.pc + 4)}, {left});')
        return out

    def go(self, address, block):
        """On to a fixed address. After an instruction that may change what is mapped or let an interrupt in, the
        caller has to look first."""
        if address in self.function.blocks and not block.sync:
            return [f'goto L_{address & 0xFFFFFFFF:08X};']
        return [f'c->pc = SX({hexu(address)});', 'return;']

    def block(self, b):
        insns = b.insns
        jumps = b.kind in JUMPS
        out = []
        for n, i in enumerate(insns):       # (a finder may give data that only looks like code)
            if i.flow in JUMPS and not (jumps and n == len(insns) - 2 and insns[-1].flow not in (*JUMPS, 'eret')):
                for k, x in enumerate(insns[:n]):
                    out += self.one(x, len(insns) - k - 1)
                rest = len(insns) - n - 2   # (what was counted and isn't run here)
                return out + ([f'c->budget += {rest};'] if rest else []) + [f'N64_STEP_JUMP(c, {hexu(i.pc)});']
        straight = insns[:-2] if jumps else insns
        for n, i in enumerate(straight):
            out += self.one(i, len(insns) - n - 1)
        if b.kind == 'eret' or insns[-1].flow == 'trap' and not jumps:
            return out + ['return;']        # (op_eret has set c->pc)
        if not jumps:
            return out + self.go(b.next, b)
        i, slot = insns[-2:]
        if b.kind == 'branch':
            if i.row.cop == 1:
                out.append(f'N64_TRY(c, n64_need(c, 1), {hexu(i.pc)}, 0, 1);')
            out.append(f'const int taken = {condition(i.op, i.rs, i.rt)};')
        elif b.kind in ('jump_reg', 'call_reg'):
            out.append(f'const uint64_t to = c->r[{i.rs}];')
        if i.writes:
            link = next(n for n in range(32) if i.writes >> n & 1)
            out.append(f'c->r[{link}] = SX({hexu(i.pc + 8)});')
        if i.likely:                        # (the slot belongs to the taken side; it isn't run otherwise)
            out += ['if (!taken) {', 'c->budget += 1;', *self.go(b.end, b), '}']
        out += self.one(slot, 0, 1)
        if b.kind == 'branch' and not i.likely:
            out += ['if (!taken) {', *self.go(b.end, b), '}']
        if b.kind in ('jump_reg', 'call_reg'):
            known = sorted({t for t in b.table if t in self.function.blocks}) if not b.sync else ()
            if known:
                out += ['if (to == SX(to)) switch ((uint32_t)to) {',
                        *(f'case {hexu(t)}: goto L_{t:08X};' for t in known), 'default: break;', '}']
            return out + ['c->pc = to;', 'return;']
        return out + self.go(b.target, b)

    def text(self, function):
        self.function = function
        blocks = [function.blocks[a] for a in sorted(function.blocks)]
        out = [f'void {self.symbol(function.start)}(N64Cpu* c)', '{', '    switch ((uint32_t)c->pc) {']
        out += [f'    case {hexu(b.start)}: goto L_{b.start:08X};' for b in blocks]
        out += ['    default: return;    /* (never: the table holds only these) */', '    }']
        for b in blocks:
            out += [f'L_{b.start:08X}: {{', f'    N64_BLOCK(c, {hexu(b.start)}, {len(b.insns)});']
            out += ['    ' + line for line in self.block(b)] + ['}']
        return '\n'.join(out + ['}', ''])


def checksum(words):
    """vr4300_run.h n64_checksum."""
    h = 0xCBF29CE484222325
    for w in words:
        h = (h ^ w) * 0x100000001B3 & 0xFFFFFFFFFFFFFFFF
    return h


def write(prog, name='main', per_file=300):
    """The C files of one piece of code. `name`: letters, digits and _."""
    if not re.fullmatch(r'\w+', name, re.ASCII):
        raise ValueError(f'{name!r} is no C name')
    w = Writer(prog, name)
    functions = prog.functions
    files = {}
    for n in range(0, len(functions), per_file):
        files[f'{name}_code_{n // per_file}.c'] = HEAD + '\n' + '\n'.join(map(w.text, functions[n:n + per_file]))
    rows, ranges, entries = [], [], []
    for n, f in enumerate(functions):
        own = f.ranges()
        total = checksum(prog.word(a) for lo, hi in own for a in range(lo, hi, 4))
        rows.append(f'    {{ {w.symbol(f.start)}, {hexu(f.start)}, {len(ranges)}, {len(own)}, 0x{total:016X}ull }},')
        ranges += own
        entries += [(a, n) for a in f.blocks]
    lines = [HEAD, *(f'void {w.symbol(f.start)}(N64Cpu* c);' for f in functions),
             f'static const N64Function functions_{name}[] = {{', *rows, '    { 0, 0, 0, 0, 0 } };',
             f'static const N64Range ranges_{name}[] = {{', *(f'    {{ {hexu(a)}, {hexu(b)} }},' for a, b in ranges), '    { 0, 0 } };',
             f'static const N64Entry entries_{name}[] = {{', *(f'    {{ {hexu(a)}, {n} }},' for a, n in sorted(entries)), '    { 0, 0 } };',
             f'static uint8_t state_{name}[{len(functions) + 1}];',
             f'const N64Piece n64_piece_{name} = {{ "{name}", functions_{name}, ranges_{name}, entries_{name},'
             f'    {len(functions)}, {len(entries)}, state_{name} }};', '']
    files[f'{name}_table.c'] = '\n'.join(lines)
    return files


def interpreter():
    """n64_step: decodes with the table the finder and the writer use, and calls the same functions of
    vr4300_ops.h. A branch or jump and its delay slot are two steps."""
    out = [HEAD.replace('#include', '#define N64_MODES 1\n#include', 1), 'int n64_step(N64Cpu* c)', '{',
           '    const uint64_t pc = c->pc;', '    const unsigned slot = c->in_branch;', '    uint64_t next = slot ? c->branch : pc + 4, v;',
           '    uint32_t p, w;', '    int bad;', '    c->in_branch = 0;',
           '    if (pc & 3) bad = n64_bad(c, X_ADEL, pc);',
           '    else if (n64_address(c, pc, 0, &p)) bad = 1;',
           '    else if (n64_phys_read(c, p, 4, &v)) bad = n64_bad(c, X_ADEL, pc);',
           '    else {', '        w = (uint32_t)v;', '        switch (w >> 26) {']
    for opcode, rows in sorted(vr4300.VR4300._by_op.items()):
        out.append(f'        case {opcode}:')
        for row in rows:                    # (those that fix most bits come first)
            out += [f'            if ((w & {hexu(row.mask)}) == {hexu(row.match)}) {{ '
                    + ' '.join(_interpreted(row)) + ' goto done; }']
        out.append('            goto none;')
    return '\n'.join(out + [
        '        default: goto none;', '        }', '    none:       /* (word group 18: coprocessor 2, which this processor doesn\'t have) */',
        '        bad = w >> 26 == 18 && n64_need(c, 2) ? 1 : n64_x(c, X_RI);', '    done:;', '    }',
        '    if (bad) { n64_raise(c, pc, slot); return 1; }', '    c->pc = next;', '    return 0;', '}', ''])


def _interpreted(row):
    flow = row.flow
    if flow == 'eret':
        return ['bad = op_eret(c, w); next = c->pc;']
    if flow not in JUMPS:
        what = call(row.name, 'w')
        if vr4300.only_64_bit(row):
            what = f'n64_need(c, {row.cop}) || n64_narrow(c) || {what}' if row.cop is not None else f'n64_narrow(c) || {what}'
        return [f'bad = {what};']
    out = ['bad = 0;']
    if flow == 'branch':
        if row.cop == 1:
            out.append('if ((bad = n64_need(c, 1))) goto done;')
        out.append(f'const int taken = {condition(row.name, "RS(w)", "RT(w)")};')
        if 'link' in row.form:
            out.append('c->r[31] = pc + 8;')
        if row.likely:
            return out + ['if (taken) { c->branch = pc + 4 + ((uint64_t)IMM(w) << 2); c->in_branch = 1; } else next += 4;']
        return out + ['c->branch = taken ? pc + 4 + ((uint64_t)IMM(w) << 2) : pc + 8; c->in_branch = 1;']
    if flow in ('jump', 'call'):
        to = '((pc + 4) & ~0xFFFFFFFull) | (uint64_t)(w & 0x3FFFFFF) << 2'
    else:
        out.append('const uint64_t to = c->r[RS(w)];')
        to = 'to'
    if flow == 'call':
        out.append('c->r[31] = pc + 8;')
    elif flow == 'call_reg':
        out.append('n64_put(c, RD(w), pc + 8);')
    return out + [f'c->branch = {to}; c->in_branch = 1;']


def main(argv=None):
    from mips import n64_code
    p = argparse.ArgumentParser(description='Writes the code found in an N64 cartridge file as C.')
    p.add_argument('file')
    p.add_argument('--out', required=True, help='folder for the C files (made if needed)')
    p.add_argument('--loaded', action='append', default=[], type=n64_code.read_record, metavar='OFFSET:ADDRESS:SIZE',
                   help='as for n64_code.py')
    a = p.parse_args(argv)
    with open(a.file, 'rb') as f:
        found = n64_code.Cartridge(f.read(), a.loaded).find()
    os.makedirs(a.out, exist_ok=True)
    files, names = {'n64_interp.c': interpreter()}, []
    for q in found.pieces:
        names.append(f'{q.offset:x}_{q.address:08x}')
        files.update(write(q.program, names[-1]))
    files['n64_pieces.c'] = '\n'.join([
        HEAD, *(f'extern const N64Piece n64_piece_{n};' for n in names),
        'const N64Piece* const n64_pieces[] = { ' + ''.join(f'&n64_piece_{n}, ' for n in names) + '0 };',
        f'const int n64_piece_count = {len(names)};', ''])
    for name, text in files.items():
        with open(os.path.join(a.out, name), 'w', encoding='utf-8', newline='\n') as f:
            f.write(text)
    print(f'{len(found.pieces)} pieces, {sum(len(q.functions) for q in found.pieces)} functions, {len(files)} files'
          + ('' if found.complete else '; NOT COMPLETE: a limit was reached'))


if __name__ == '__main__':
    main()
