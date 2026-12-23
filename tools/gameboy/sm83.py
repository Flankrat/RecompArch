# SPDX-License-Identifier: GPL-3.0-or-later
"""The Game Boy's processor (Sharp SM83): what each instruction is and does, as C text.

Two uses of the same meanings:
  emit(code, Fixed(...))    recompiled code: the instruction's bytes are known, so its operands and
                            jump targets are constants (gb_recomp.py)
  emit(code, Dynamic())     one function per opcode with operands read while running: a second
                            interpreter, for checking the meanings against outside tests
                            (tools/gb_test/sst_check.py)

The order of the memory accesses inside an instruction is part of its meaning here: each RD, WR,
IDLE, OAM and IMM is one machine cycle (runtime/gameboy/gbr_abi.h). The order follows SameBoy's
Core/sm83_cpu.c (Expat licence, commit ea667ad), the reference for the Game Boy and Game Boy
Color; the code itself is written anew.

HALT, STOP and the eleven opcodes the processor doesn't have are not translated: flow() calls them
'stop', and the running code hands them to the core's interpreter.
"""

R8 = ['HI(BC)', 'LO(BC)', 'HI(DE)', 'LO(DE)', 'HI(HL)', 'LO(HL)', None, 'HI(AF)']
SET8 = ['SETHI(BC, %s);', 'SETLO(BC, %s);', 'SETHI(DE, %s);', 'SETLO(DE, %s);',
        'SETHI(HL, %s);', 'SETLO(HL, %s);', 'WR(HL, %s);', 'SETHI(AF, %s);']
R16 = ['BC', 'DE', 'HL', 'SP']
R16_STACK = ['BC', 'DE', 'HL', 'AF']
COND = ['!(AF & GBR_Z)', '(AF & GBR_Z)', '!(AF & GBR_C)', '(AF & GBR_C)']
ILLEGAL = frozenset((0xD3, 0xDB, 0xDD, 0xE3, 0xE4, 0xEB, 0xEC, 0xED, 0xF4, 0xFC, 0xFD))
HANDED_OVER = ILLEGAL | {0x10, 0x76}

_TWO = frozenset([0x06, 0x0E, 0x16, 0x1E, 0x26, 0x2E, 0x36, 0x3E, 0x18, 0x20, 0x28, 0x30, 0x38, 0xCB,
                  0xE0, 0xF0, 0xE8, 0xF8, 0xC6, 0xCE, 0xD6, 0xDE, 0xE6, 0xEE, 0xF6, 0xFE])
_JP_CC = frozenset([0xC2, 0xCA, 0xD2, 0xDA])
_CALL_CC = frozenset([0xC4, 0xCC, 0xD4, 0xDC])
_THREE = frozenset([0x01, 0x11, 0x21, 0x31, 0x08, 0xC3, 0xCD, 0xEA, 0xFA]) | _JP_CC | _CALL_CC


def length(op):
    """How many bytes the instruction starting with op has."""
    return 3 if op in _THREE else 2 if op in _TWO else 1


def signed(b):
    return b - 256 if b > 127 else b


def flow(code, pc):
    """(kind, target): how the program goes on after the instruction at pc.

    kind: 'next' (falls through), 'jump', 'branch' (target or falls through), 'call' (target, then
    comes back after it), 'callcc', 'ret', 'retcc', 'computed' (jp hl), 'stop' (handed over)."""
    op = code[0]
    if op in HANDED_OVER:
        return 'stop', None
    if op in (0x18, 0x20, 0x28, 0x30, 0x38):
        return ('jump' if op == 0x18 else 'branch'), (pc + 2 + signed(code[1])) & 0xFFFF
    if op in (0xC3, 0xCD) or op in _JP_CC or op in _CALL_CC:
        kind = 'jump' if op == 0xC3 else 'call' if op == 0xCD else 'branch' if op in _JP_CC else 'callcc'
        return kind, code[1] | code[2] << 8
    if op & 0xC7 == 0xC7:
        return 'call', op & 0x38
    if op in (0xC9, 0xD9):
        return 'ret', None
    if op & 0xE7 == 0xC0:
        return 'retcc', None
    if op == 0xE9:
        return 'computed', None
    return 'next', None


class Fixed:
    """Operands of an instruction whose bytes and address are known. goto(target): the C statement
    that continues at a known address (gb_recomp.py decides: a label, or leaving the function)."""

    def __init__(self, code, pc, goto):
        self.code, self.pc, self.goto = code, pc, goto

    def byte(self, i):
        """(statement that fetches operand byte i, its value as C)"""
        return f'IMM({(self.pc + i) & 0xFFFF:#06x}, {self.code[i]:#04x});', f'{self.code[i]:#04x}'

    def end(self):
        return f'{(self.pc + len(self.code)) & 0xFFFF:#06x}'

    def jump_abs(self):
        return self.goto(self.code[1] | self.code[2] << 8)

    def _rel(self):
        return (self.pc + 2 + signed(self.code[1])) & 0xFFFF

    def jump_rel(self):
        return self.goto(self._rel())

    def rel_value(self):
        return f'{self._rel():#06x}'

    def jump_const(self, t):
        return self.goto(t)


class Dynamic:
    """Operands read while running (the function starts with PC after the opcode)."""

    def byte(self, i):
        return f'const uint8_t b{i} = RD(PC); PC++;', f'b{i}'

    def end(self):
        return 'PC'

    def jump_abs(self):
        return '{ PC = (uint16_t)(b1 | b2 << 8); return; }'

    def jump_rel(self):
        return '{ PC = (uint16_t)(PC + (int8_t)b1); return; }'

    def rel_value(self):
        return '(uint16_t)(PC + (int8_t)b1)'

    def jump_const(self, t):
        return f'{{ PC = {t:#06x}; return; }}'


def _alu(kind, v):
    """add adc sub sbc and xor or cp, with the value v"""
    return [f'AF = gbr_add(AF, {v}, 0);', f'AF = gbr_add(AF, {v}, gbr_carry(AF));',
            f'AF = gbr_sub(AF, {v}, 0);', f'AF = gbr_sub(AF, {v}, gbr_carry(AF));',
            f'AF = gbr_logic(HI(AF) & {v}, GBR_H);', f'AF = gbr_logic(HI(AF) ^ {v}, 0);',
            f'AF = gbr_logic(HI(AF) | {v}, 0);', f'AF = gbr_cp(AF, {v});'][kind]


def _push(hi, lo):
    return f'OAM(SP); SP--; WR(SP, {hi}); SP--; WR(SP, {lo});'


def _emit_cb(cb):
    kind, bit, reg = cb >> 6, (cb >> 3) & 7, cb & 7
    get, put = ('RD(HL)', 'WR(HL, v);') if reg == 6 else (R8[reg], SET8[reg] % 'v')
    if kind == 1:
        return f'{{ const uint8_t v = {get}; AF = gbr_bit(AF, v, {bit}); }}'
    if kind == 0:
        return f'{{ uint8_t v = {get}; v = gbr_shift(&AF, {bit}, v); {put} }}'
    op = f'v &= {0xFF & ~(1 << bit):#04x};' if kind == 2 else f'v |= {1 << bit:#04x};'
    return f'{{ uint8_t v = {get}; {op} {put} }}'


def emit(code, o):
    """The C statements of one instruction after its opcode was fetched. code: its bytes (only the
    opcode for Dynamic). None: not translated (HANDED_OVER)."""
    op = code[0]
    if op in HANDED_OVER:
        return None
    n = length(op)
    f1 = v1 = f2 = v2 = None
    if n > 1:
        f1, v1 = o.byte(1)
    if n > 2:
        f2, v2 = o.byte(2)
    x, y, z = op >> 6, (op >> 3) & 7, op & 7
    rr = R16[(op >> 4) & 3]

    if x == 1:                                             # ld r,r
        if y == z:
            return ';'
        return SET8[y] % (R8[z] if z != 6 else 'RD(HL)')
    if x == 2:                                             # alu a,r
        if z == 6:
            return f'{{ const uint8_t v = RD(HL); {_alu(y, "v")} }}'
        return _alu(y, R8[z])
    if op == 0xCB:
        if isinstance(o, Dynamic):
            cases = ' '.join(f'case {i:#04x}: {_emit_cb(i)} break;' for i in range(256))
            return f'{f1} switch ({v1}) {{ {cases} }}'
        return f'{f1} {_emit_cb(code[1])}'
    if x == 0:
        if z == 0:
            if op == 0x00:
                return ';'
            if op == 0x08:                                 # ld (nn),sp
                return (f'{f1} {f2} {{ const uint16_t a = (uint16_t)({v1} | {v2} << 8); '
                        'WR(a, LO(SP)); WR(a + 1, HI(SP)); }')
            if op == 0x18:                                 # jr
                return f'{f1} OAM({o.end()}); {o.jump_rel()}'
            return f'{f1} if ({COND[y - 4]}) {{ OAM({o.rel_value()}); {o.jump_rel()} }}'
        if z == 1:
            if op & 8:
                return f'IDLE(); HL = gbr_addhl(&AF, HL, {rr});'
            return f'{f1} {f2} {rr} = (uint16_t)({v1} | {v2} << 8);'
        if z == 2:
            addr = ['BC', 'DE', 'HL', 'HL'][(op >> 4) & 3]
            step = {0x20: ' HL++;', 0x30: ' HL--;'}.get(op & 0x30, '')
            if op & 8:
                return f'{{ const uint8_t v = RD({addr});{step} SETHI(AF, v); }}'
            return f'{{ const uint16_t a = {addr};{step} WR(a, HI(AF)); }}'
        if z == 3:
            return f'OAM({rr}); {rr}{"--" if op & 8 else "++"};'
        if z in (4, 5):
            fn = 'gbr_incf' if z == 4 else 'gbr_decf'
            if y == 6:
                return f'{{ uint8_t v = RD(HL); v = {fn}(&AF, v); WR(HL, v); }}'
            return f'{{ const uint8_t v = {fn}(&AF, {R8[y]}); {SET8[y] % "v"} }}'
        if z == 6:
            return f'{f1} {SET8[y] % v1}'
        return ['AF = (uint16_t)((AF & 0xFF00) << 1 | (AF & 0x8000 ? 0x0100 | GBR_C : 0));',             # rlca
                'AF = (uint16_t)(((AF >> 1) & 0x7F00) | (AF & 0x0100 ? 0x8000 | GBR_C : 0));',           # rrca
                'AF = (uint16_t)((AF & 0xFF00) << 1 | gbr_carry(AF) << 8 | (AF & 0x8000 ? GBR_C : 0));',  # rla
                'AF = (uint16_t)(((AF >> 1) & 0x7F00) | gbr_carry(AF) << 15 | (AF & 0x0100 ? GBR_C : 0));',  # rra
                'AF = gbr_daa(AF);',
                'AF = (uint16_t)((AF ^ 0xFF00) | GBR_N | GBR_H);',                                       # cpl
                'AF = (uint16_t)((AF & 0xFF80) | GBR_C);',                                               # scf
                'AF = (uint16_t)((AF & 0xFF90) ^ GBR_C);'][y]                                            # ccf
    # x == 3
    if z == 6:
        return f'{f1} {_alu(y, v1)}'
    if z == 7:                                             # rst
        return f'{_push(o.end() + " >> 8", o.end())} {o.jump_const(op & 0x38)}'
    ret = '{ uint16_t t = RD(SP); SP++; t = (uint16_t)(t | RD(SP) << 8); SP++; IDLE(); %sPC = t; return; }'
    if z == 0:
        if y < 4:
            return f'IDLE(); if ({COND[y]}) {ret % ""}'
        if op == 0xE0:
            return f'{f1} WR(0xFF00 + {v1}, HI(AF));'
        if op == 0xF0:
            return f'{f1} {{ const uint8_t v = RD(0xFF00 + {v1}); SETHI(AF, v); }}'
        if op == 0xE8:
            return f'{f1} IDLE(); IDLE(); SP = gbr_addsp(&AF, SP, {v1});'
        return f'{f1} IDLE(); HL = gbr_addsp(&AF, SP, {v1});'
    if z == 1:
        if not op & 8:                                     # pop
            rp = R16_STACK[(op >> 4) & 3]
            mask = ' & 0xFFF0' if rp == 'AF' else ''
            return f'{{ uint16_t t = RD(SP); SP++; t = (uint16_t)(t | RD(SP) << 8); SP++; {rp} = t{mask}; }}'
        if op == 0xC9:
            return ret % ''
        if op == 0xD9:
            return ret % '*c->ime = 1; '
        if op == 0xE9:
            return '{ PC = HL; return; }'
        return 'SP = HL; OAM(HL);'
    if z == 2:
        if y < 4:
            return f'{f1} {f2} if ({COND[y]}) {{ IDLE(); {o.jump_abs()} }}'
        if op == 0xE2:
            return 'WR(0xFF00 + LO(BC), HI(AF));'
        if op == 0xF2:
            return '{ const uint8_t v = RD(0xFF00 + LO(BC)); SETHI(AF, v); }'
        addr = f'(uint16_t)({v1} | {v2} << 8)'
        if op == 0xEA:
            return f'{f1} {f2} WR({addr}, HI(AF));'
        return f'{f1} {f2} {{ const uint8_t v = RD({addr}); SETHI(AF, v); }}'
    if z == 3:
        if op == 0xC3:
            return f'{f1} {f2} IDLE(); {o.jump_abs()}'
        return '*c->ime = 0;' if op == 0xF3 else 'h->ei(c);'
    if z == 4:
        return f'{f1} {f2} if ({COND[y]}) {{ {_push(o.end() + " >> 8", o.end())} {o.jump_abs()} }}'
    if not op & 8:                                         # push
        rp = R16_STACK[(op >> 4) & 3]
        return _push(f'HI({rp})', f'LO({rp})')
    return f'{f1} {f2} {_push(o.end() + " >> 8", o.end())} {o.jump_abs()}'
