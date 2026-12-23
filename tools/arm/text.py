# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes a decoded ARM or Thumb instruction as assembly: for the comments in generated code, for a
person looking at a function, and for the test that hands the text to an assembler and expects the
same bits back (tools/tests/test_arm_isa.py).

  text(insn, address, thumb)    'addseq r0, r1, r2, lsl #3'; jumps show the address they go to

The spelling is today's ("unified") one, the same for ARM and Thumb. An instruction of an extension
file comes from that file's own text() if it has one, else as its number.
"""
from arm import isa
from arm.isa import CONDITIONS, COMPARES, PC


def reg(n):
    return {13: 'sp', 14: 'lr', 15: 'pc'}.get(n, f'r{n}')


def reglist(mask):
    out, n = [], 0
    while n < 16:
        if mask >> n & 1:
            last = n
            while last < 12 and mask >> (last + 1) & 1:
                last += 1
            out.append(reg(n) if last == n else f'{reg(n)}-{reg(last)}')
            n = last
        n += 1
    return '{' + ', '.join(out) + '}'


def _operand(insn, exact):
    if insn.rm is None:
        if exact and insn.size == 4:
            return f'#{insn.word & 0xFF}, #{insn.word >> 7 & 30}'     # the byte and its turn, as encoded
        return f'#{insn.imm}' if insn.imm < 4096 else f'#0x{insn.imm:x}'
    out = reg(insn.rm)
    if insn.shift:
        kind, amount = insn.shift
        out += ', rrx' if kind == 'rrx' else f', {kind} ' + (reg(insn.rs) if amount is None else f'#{amount}')
    return out


def _address(insn):
    m = insn.mem
    sign = '' if m.add else '-'
    if insn.rm is None:
        offset = '' if not insn.imm and m.add and insn.rn != PC else f', #{sign}{insn.imm}'
    else:
        offset = f', {sign}{reg(insn.rm)}'
        if insn.shift:
            kind, amount = insn.shift
            offset += ', rrx' if kind == 'rrx' else f', {kind} #{amount}'
    if not m.index:
        return f'[{reg(insn.rn)}]{offset or ", #0"}'
    return f'[{reg(insn.rn)}{offset}]' + ('!' if m.writeback else '')


def text(insn, address=0, thumb=False, exact=False):
    """exact: keep what only the encoding knows (how an ARM constant is put together)."""
    if insn.ext:
        own = getattr(isa.extension(insn.ext), 'text', None)
        return own(insn, address, thumb) if own else f'.inst 0x{insn.word:0{insn.size * 2}x}    @ {insn.op}'
    c = '' if insn.cond == isa.ALWAYS else CONDITIONS[insn.cond]
    s = 's' if insn.sets_flags and insn.op not in COMPARES else ''
    name = insn.op.lower()
    if insn.op in isa.DATA_OPS:
        if thumb and insn.op == 'MOV' and insn.shift:
            kind, amount = insn.shift
            return f'{kind}{s} {reg(insn.rd)}, {reg(insn.rm)}, ' + (reg(insn.rs) if amount is None else f'#{amount}')
        parts = [reg(r) for r in (insn.rd, insn.rn) if r is not None]
        if thumb and len(parts) == 2 and parts[0] == parts[1] and insn.word >> 12 >= 2 and insn.op != 'RSB':
            parts.pop()     # (Thumb's two-operand forms)
        return f'{name}{s}{c} ' + ', '.join(parts + [_operand(insn, exact)])
    if insn.op == 'ADR':
        return f'adr {reg(insn.rd)}, #{insn.imm}'
    if insn.op in ('MUL', 'MLA'):
        if thumb:
            return f'muls {reg(insn.rd)}, {reg(insn.rm)}, {reg(insn.rd)}'
        return f'{name}{s}{c} {reg(insn.rd)}, {reg(insn.rm)}, {reg(insn.rs)}' + (f', {reg(insn.ra)}' if insn.ra is not None else '')
    if insn.op in ('UMULL', 'UMLAL', 'SMULL', 'SMLAL'):
        return f'{name}{s}{c} {reg(insn.rd)}, {reg(insn.rt2)}, {reg(insn.rm)}, {reg(insn.rs)}'
    if insn.op in ('SWP', 'SWPB'):
        return f'{name}{c} {reg(insn.rd)}, {reg(insn.rm)}, [{reg(insn.rn)}]'
    if insn.op in ('LDR', 'STR'):
        m = insn.mem
        kind = ('s' if m.signed else '') + {1: 'b', 2: 'h', 4: ''}[m.size] + ('t' if m.user else '')
        return f'{name}{kind}{c} {reg(insn.rd)}, {_address(insn)}'
    if insn.op in ('LDM', 'STM'):
        m = insn.mem
        if thumb:
            if insn.rn == 13:
                return f'{"push" if m.store else "pop"} {reglist(insn.reglist)}'
            return f'{name} {reg(insn.rn)}{"!" if m.writeback else ""}, {reglist(insn.reglist)}'
        return (f'{name}{"i" if m.add else "d"}{"b" if m.index else "a"}{c} {reg(insn.rn)}{"!" if m.writeback else ""}, '
                f'{reglist(insn.reglist)}' + ('^' if m.user else ''))
    if insn.op in ('B', 'BL', 'BLX') and insn.target is not None:
        if exact:
            return f'{name}{c} #{insn.target}'
        return f'{name}{c} 0x{isa.target_of(insn, address, thumb)[0]:08x}'
    if insn.op == 'BX':
        return f'bx{c} {reg(insn.rm)}'
    if insn.op == 'SVC':
        return f'svc{c} #{insn.imm}'
    if insn.op == 'MRS':
        return f'mrs{c} {reg(insn.rd)}, {"spsr" if insn.imm else "apsr"}'
    if insn.op == 'MSR':
        fields = ''.join(f for i, f in enumerate('cxsf') if insn.reglist >> i & 1)
        return f'msr{c} {"spsr" if insn.lsb else "cpsr"}_{fields}, {_operand(insn, exact)}'
    return f'.inst 0x{insn.word:0{insn.size * 2}x}    @ {insn.op}'
