# SPDX-License-Identifier: GPL-3.0-or-later
"""Thumb-2: what ARMv7-A adds to the Thumb instruction set, as an extension of the shared ARM front end.

Thumb code is a stream of 16-bit pieces. ARMv7 (PlayStation Vita) adds instructions made of TWO
pieces, which give Thumb nearly everything the 32-bit ARM instructions can do, and a few new
16-bit ones. This file only DECODES them: bytes in, a description (Insn) out. Most have the same
meaning as an ARM instruction, so they carry the same `op` name and share its meaning; new
meanings (BFI, UBFX, MOVW, TBB, CBZ, IT...) have names of their own.

    decode(hw1, hw2, arch=V7A) -> Insn or None
        None means "not mine": a 16-bit instruction older Thumb already had, something undefined, an
        encoding the ARM manual calls UNPREDICTABLE, or one only an operating system may use.
    is_wide(hw1) -> bool      whether hw1 is the first half of a two-piece instruction

One wrong length puts every later instruction out of step, so is_wide() is the most important line.

IT blocks: `IT` makes the next one to four instructions conditional, though their own bits don't say
so. The condition is part of where the code is. ItState carries it along:

    it = ItState()
    for each instruction:
        cond = it.cond                  # 14 (always) outside a block
        it = it.after(insn)

Floating point and NEON (`ext` = 'vfp', 'neon', 'cp15', 'cp') are recognised, so lengths stay right
and the code finder can walk past them, but not taken apart here.

Written from the published ARM Architecture Reference Manual (ARMv7-A), checked against LLVM's
disassembler (tools/tests/test_arm_thumb2.py). No code comes from an emulator.

    python tools/arm/thumb2.py F04F 30FF      decodes one instruction
"""
import argparse
from dataclasses import dataclass

V7A = frozenset({'THUMB2', 'HINTS', 'V6THUMB'})
DIV = 'DIV'     # SDIV/UDIV: not on the Cortex-A9 (the Vita), there on later ARMv7 processors

ALWAYS = 14
SP, LR, PC = 13, 14, 15
_BAD = (SP, PC)
SHIFTS = ('lsl', 'lsr', 'asr', 'ror', 'rrx')


@dataclass(frozen=True)
class Mem:
    """A memory access: bytes per item, sign extension, count of registers, how the address moves."""
    size: int
    store: bool = False
    signed: bool = False
    count: int = 1
    add: bool = True            # the offset is added (else subtracted)
    index: bool = True          # offset applied before the access (else after)
    writeback: bool = False
    exclusive: bool = False
    user: bool = False          # LDRT and kin: as unprivileged code; plain in user mode


@dataclass(frozen=True)
class Insn:
    """One decoded instruction. Field names follow the shared front end's Insn."""
    op: str
    size: int                   # bytes: 2 or 4
    rd: int = None
    rn: int = None
    rm: int = None
    rs: int = None              # a register-given shift amount
    ra: int = None              # the register an MLA-type instruction adds
    rt2: int = None             # second data register (LDRD, STRD, the high half of a long multiply)
    imm: int = None
    shift: tuple = None         # (kind, amount) applied to rm
    reglist: int = None
    lsb: int = None
    width: int = None
    cond: int = ALWAYS          # only B<cond> has one of its own; IT conditions come from ItState
    sets_flags: bool = False
    mem: Mem = None
    flow: str = None            # jump, call, callx (call, switch to ARM), computed, table
    target: int = None          # distance from the instruction's address + 4 (callx: that, rounded down to 4)
    carry: int = None           # the carry a flag-setting logical takes from its immediate, or None
    ext: str = None             # 'vfp', 'neon', 'cp15', 'cp': recognised, not decoded here
    it: tuple = None            # IT: the conditions of the instructions it covers
    word: int = 0

    @property
    def reads(self):
        """Mask of the registers the instruction reads."""
        return _reads(self)

    @property
    def writes(self):
        """Mask of the registers the instruction writes."""
        return _writes(self)


def is_wide(hw1):
    """The first piece says how long the instruction is: 0b11101, 0b11110 and 0b11111 start two."""
    return hw1 >= 0xE800


def expand_imm(imm12):
    """The 12-bit immediate code of the data instructions -> (value, carry or None). None as value:
    a code the manual calls UNPREDICTABLE (a pattern of zero bytes)."""
    top, byte = imm12 >> 10, imm12 & 0xFF
    if top == 0:
        kind = imm12 >> 8 & 3
        if kind and not byte:
            return None, None
        return byte * (1, 0x10001, 0x1000100, 0x1010101)[kind], None
    turn = imm12 >> 7
    value = 0x80 | imm12 & 0x7F
    value = (value >> turn | value << (32 - turn)) & 0xFFFFFFFF
    return value, value >> 31


def _shift(kind, amount):
    if kind == 0:
        return ('lsl', amount) if amount else None
    if kind == 3 and amount == 0:
        return ('rrx', 1)
    return (SHIFTS[kind], amount or 32)


def _sx(value, bits):
    return value - (1 << bits) if value >> (bits - 1) & 1 else value


class ItState:
    """Where we are inside an IT block (immutable)."""
    __slots__ = ('left',)

    def __init__(self, left=()):
        self.left = left

    @property
    def cond(self):
        return self.left[0] if self.left else ALWAYS

    @property
    def last(self):
        """True for the block's last instruction, the only one that may be a branch."""
        return len(self.left) == 1

    def after(self, insn):
        if insn is not None and insn.op == 'IT':
            return ItState(insn.it)
        return ItState(self.left[1:])


# ---------------------------------------------------------------- 16-bit additions
_HINTS = ('NOP', 'YIELD', 'WFE', 'WFI', 'SEV')      # hints without a meaning yet do nothing: NOP too


def _decode16(h, arch):
    if h >> 8 == 0xBF:
        cond, mask = h >> 4 & 15, h & 15
        if mask:
            if 'THUMB2' not in arch:
                return None
            count = 5 - (mask & -mask).bit_length()
            conds = [cond] + [cond & 14 | mask >> (4 - i) & 1 for i in range(1, count)]
            return None if 15 in conds else Insn('IT', 2, it=tuple(conds), word=h)
        return Insn(_HINTS[cond] if cond <= 4 else 'NOP', 2, word=h) if 'HINTS' in arch else None
    if h & 0xF500 == 0xB100 and 'THUMB2' in arch:
        return Insn('CBNZ' if h >> 11 & 1 else 'CBZ', 2, rn=h & 7, flow='jump',
                    target=(h >> 9 & 1) << 6 | (h >> 3 & 31) << 1, word=h)
    if 'V6THUMB' in arch:
        if h >> 8 == 0xB2:
            return Insn(('SXTH', 'SXTB', 'UXTH', 'UXTB')[h >> 6 & 3], 2, rd=h & 7, rm=h >> 3 & 7, imm=0, word=h)
        if h >> 8 == 0xBA and h >> 6 & 3 != 2:
            return Insn(('REV', 'REV16', None, 'REVSH')[h >> 6 & 3], 2, rd=h & 7, rm=h >> 3 & 7, word=h)
    return None


# ---------------------------------------------------------------- data processing
_DP = {0: 'AND', 1: 'BIC', 2: 'ORR', 3: 'ORN', 4: 'EOR', 8: 'ADD', 10: 'ADC', 11: 'SBC', 13: 'SUB', 14: 'RSB'}
_TESTS = {'AND': 'TST', 'EOR': 'TEQ', 'ADD': 'CMN', 'SUB': 'CMP'}


def _data(word, code, s, rn, rd, **operand):
    """Data instructions, with an immediate or a shifted register as the last operand."""
    op = _DP.get(code)
    if op is None:
        return None
    rm, shift = operand.get('rm'), operand.get('shift')
    if rm == PC:
        return None
    if op == 'ORR' and rn == PC and rm is not None and not shift and not s:     # a plain register copy
        return None if rd == PC or (rd == SP and rm == SP) else Insn('MOV', 4, rd=rd, rm=rm, word=word)
    if rm == SP:
        return None
    if rd == PC:
        if not s or op not in _TESTS or rn == PC or (rn == SP and op in ('AND', 'EOR')):
            return None
        return Insn(_TESTS[op], 4, rn=rn, sets_flags=True, word=word, **operand)
    if rn == PC:
        if op not in ('ORR', 'ORN') or rd == SP:
            return None
        return Insn('MOV' if op == 'ORR' else 'MVN', 4, rd=rd, sets_flags=s, word=word, **operand)
    if op in ('ADD', 'SUB'):
        if rd == SP and (rn != SP or (shift and (shift[0] != 'lsl' or shift[1] > 3))):
            return None
    elif rd == SP or rn == SP:
        return None
    return Insn(op, 4, rd=rd, rn=rn, sets_flags=s, word=word, **operand)


def _data_imm(w):
    value, carry = expand_imm((w >> 26 & 1) << 11 | (w >> 12 & 7) << 8 | w & 0xFF)
    if value is None:
        return None
    code = w >> 21 & 15
    return _data(w, code, bool(w >> 20 & 1), w >> 16 & 15, w >> 8 & 15, imm=value, carry=carry if code < 8 else None)


def _data_reg(w):
    code, rn, rd, rm = w >> 21 & 15, w >> 16 & 15, w >> 8 & 15, w & 15
    amount = (w >> 12 & 7) << 2 | w >> 6 & 3
    if w >> 15 & 1:
        return None
    if code == 6:
        if w >> 20 & 1 or w >> 4 & 1 or rn in _BAD or rd in _BAD or rm in _BAD:
            return None
        return Insn('PKHTB' if w >> 5 & 1 else 'PKHBT', 4, rd=rd, rn=rn, rm=rm, shift=_shift(w >> 4 & 2, amount), word=w)
    return _data(w, code, bool(w >> 20 & 1), rn, rd, rm=rm, shift=_shift(w >> 4 & 3, amount))


def _plain_imm(w):
    op, rn, rd = w >> 20 & 31, w >> 16 & 15, w >> 8 & 15
    imm12 = (w >> 26 & 1) << 11 | (w >> 12 & 7) << 8 | w & 0xFF
    if op in (0, 10):
        if rd == PC or (rd == SP and rn != SP):
            return None
        if rn == PC:
            return Insn('ADR', 4, rd=rd, imm=-imm12 if op else imm12, word=w)
        return Insn('SUB' if op else 'ADD', 4, rd=rd, rn=rn, imm=imm12, word=w)
    if rd in _BAD:
        return None
    if op in (4, 12):
        return Insn('MOVW' if op == 4 else 'MOVT', 4, rd=rd, imm=rn << 12 | imm12, word=w)
    if w >> 26 & 1 or w >> 5 & 1:
        return None
    lsb, low = (w >> 12 & 7) << 2 | w >> 6 & 3, w & 31
    if op in (16, 18, 24, 26):
        if rn in _BAD:
            return None
        unsigned = op >= 24
        top = low + (0 if unsigned else 1)
        if op & 2 and not lsb:
            return None if low & 16 else Insn(('SSAT16', 'USAT16')[unsigned], 4, rd=rd, rm=rn, imm=top, word=w)
        return Insn(('SSAT', 'USAT')[unsigned], 4, rd=rd, rm=rn, imm=top, shift=_shift(op & 2, lsb), word=w)
    if op in (20, 28):
        if rn in _BAD or lsb + low > 31:
            return None
        return Insn('SBFX' if op == 20 else 'UBFX', 4, rd=rd, rn=rn, lsb=lsb, width=low + 1, word=w)
    if op == 22:
        if rn == SP or low < lsb:
            return None
        return Insn('BFC' if rn == PC else 'BFI', 4, rd=rd, rn=None if rn == PC else rn, lsb=lsb, width=low - lsb + 1, word=w)
    return None


# ---------------------------------------------------------------- branches and system
def _branch(w):
    s, j1, j2, kind = w >> 26 & 1, w >> 13 & 1, w >> 11 & 1, w >> 12 & 5
    if kind == 0:
        cond = w >> 22 & 15
        if cond >= 14:
            return _system(w)
        offset = s << 20 | j2 << 19 | j1 << 18 | (w >> 16 & 63) << 12 | (w & 0x7FF) << 1
        return Insn('B', 4, cond=cond, flow='jump', target=_sx(offset, 21), word=w)
    offset = s << 24 | (~(j1 ^ s) & 1) << 23 | (~(j2 ^ s) & 1) << 22 | (w >> 16 & 0x3FF) << 12 | (w & 0x7FF) << 1
    if kind == 4 and w & 1:
        return None
    op, flow = {1: ('B', 'jump'), 5: ('BL', 'call'), 4: ('BLX', 'callx')}[kind]
    return Insn(op, 4, flow=flow, target=_sx(offset, 25), word=w)


def _system(w):
    if w & 0xFFFFFFF0 == 0xF3AF80F0:
        return Insn('DBG', 4, imm=w & 15, word=w)
    if w & 0xFFFFFF00 == 0xF3AF8000:
        return Insn(_HINTS[w & 0xFF] if w & 0xFF <= 4 else 'NOP', 4, word=w)
    if w == 0xF3BF8F2F:
        return Insn('CLREX', 4, word=w)
    if w & 0xFFFFFF00 == 0xF3BF8F00 and w >> 4 & 15 in (4, 5, 6):
        return Insn({4: 'DSB', 5: 'DMB', 6: 'ISB'}[w >> 4 & 15], 4, imm=w & 15, word=w)
    if w & 0xFFFFF0FF == 0xF3EF8000 and w >> 8 & 15 not in _BAD:
        return Insn('MRS', 4, rd=w >> 8 & 15, word=w)
    if w & 0xFFF0F3FF == 0xF3808000 and w >> 10 & 3 and w >> 16 & 15 not in _BAD:
        return Insn('MSR', 4, rn=w >> 16 & 15, imm=w >> 10 & 3, sets_flags=bool(w >> 11 & 1), word=w)
    if w & 0xFFF0F000 == 0xF7F0A000:
        return Insn('UDF', 4, imm=(w >> 16 & 15) << 12 | w & 0xFFF, word=w)
    return None


# ---------------------------------------------------------------- loads and stores
def _multiple(w):
    mode, back, load, rn, regs = w >> 23 & 3, w >> 21 & 1, w >> 20 & 1, w >> 16 & 15, w & 0xFFFF
    count = bin(regs).count('1')
    if mode in (0, 3) or rn == PC or count < 2 or regs >> SP & 1 or (back and regs >> rn & 1):
        return None
    if (regs >> PC & 1) and (not load or regs >> LR & 1):
        return None
    down = mode == 2
    return Insn('LDM' if load else 'STM', 4, rn=rn, reglist=regs, flow='computed' if regs >> PC & 1 else None, word=w,
                mem=Mem(4, store=not load, count=count, add=not down, index=down, writeback=bool(back)))


def _dual(w):
    p, u, back, load = w >> 24 & 1, w >> 23 & 1, w >> 21 & 1, w >> 20 & 1
    rn, rt, rt2, op, rm = w >> 16 & 15, w >> 12 & 15, w >> 8 & 15, w >> 4 & 15, w & 15
    if p or back:
        if rt in _BAD or rt2 in _BAD or (load and rt == rt2):
            return None
        if (back and (rn == PC or rn in (rt, rt2))) or (rn == PC and not load):
            return None
        return Insn('LDRD' if load else 'STRD', 4, rd=rt, rt2=rt2, rn=rn, imm=(w & 0xFF) << 2, word=w,
                    mem=Mem(4, store=not load, count=2, add=bool(u), index=bool(p), writeback=bool(back)))
    if not u:
        if rn == PC or rt in _BAD:
            return None
        if load:
            return Insn('LDREX', 4, rd=rt, rn=rn, imm=(w & 0xFF) << 2, mem=Mem(4, exclusive=True), word=w) if rt2 == PC else None
        if rt2 in _BAD or rt2 in (rn, rt):
            return None
        return Insn('STREX', 4, rd=rt2, rm=rt, rn=rn, imm=(w & 0xFF) << 2, mem=Mem(4, store=True, exclusive=True), word=w)
    if load and op in (0, 1):
        if rt != 15 or rt2 != 0 or rn == SP or rm in _BAD:
            return None
        return Insn('TBH' if op else 'TBB', 4, rn=rn, rm=rm, flow='table', mem=Mem(1 + op), word=w)
    if op not in (4, 5, 7) or rn == PC or rt in _BAD:
        return None
    size, name = {4: (1, 'B'), 5: (2, 'H'), 7: (4, 'D')}[op]
    pair = op == 7
    if (pair and (rt2 in _BAD or (load and rt2 == rt))) or (not pair and rt2 != 15):
        return None
    if load:
        return Insn('LDREX' + name, 4, rd=rt, rt2=rt2 if pair else None, rn=rn, word=w,
                    mem=Mem(size, exclusive=True, count=1 + pair)) if rm == 15 else None
    if rm in _BAD or rm in (rn, rt) or (pair and rm == rt2):
        return None
    return Insn('STREX' + name, 4, rd=rm, rm=rt, rt2=rt2 if pair else None, rn=rn, word=w,
                mem=Mem(size, store=True, exclusive=True, count=1 + pair))


def _single(w):
    signed, long, code, load = w >> 24 & 1, w >> 23 & 1, w >> 21 & 3, w >> 20 & 1
    rn, rt, imm12 = w >> 16 & 15, w >> 12 & 15, w & 0xFFF
    if code == 3 or (signed and (not load or code == 2)):
        return None
    name = ('LDR' if load else 'STR') + ('S' if signed else '') + ('B', 'H', '')[code]
    hint = {(0, 0): 'PLD', (0, 1): 'PLDW', (1, 0): 'PLI'}.get((signed, code)) if load and rt == PC else None
    if load and rt == PC and code < 2 and not hint:
        return None

    def made(imm=None, rm=None, shift=None, **mem):
        if hint:
            if hint == 'PLDW' and rn == PC:
                return None
            return Insn(hint, 4, rn=rn, rm=rm, shift=shift, imm=imm, word=w, mem=Mem(0, add=mem.get('add', True)))
        if (rt == PC and not load) or (rt == SP and code < 2):
            return None
        return Insn(name, 4, rd=rt, rn=rn, rm=rm, shift=shift, imm=imm, flow='computed' if load and rt == PC else None,
                    mem=Mem(1 << code, store=not load, signed=bool(signed), **mem), word=w)

    if rn == PC:
        return made(imm=imm12, add=bool(long)) if load else None
    if long:
        return made(imm=imm12)
    if w >> 11 & 1:
        p, u, back = w >> 10 & 1, w >> 9 & 1, w >> 8 & 1
        if not p and not back:
            return None
        if hint and (not p or u or back):
            return None
        if p and u and not back:
            return made(imm=w & 0xFF, user=True) if rt not in _BAD else None
        if back and rn == rt:
            return None
        return made(imm=w & 0xFF, add=bool(u), index=bool(p), writeback=bool(back))
    if w >> 6 & 31 or w & 15 in _BAD:
        return None
    return made(rm=w & 15, shift=_shift(0, w >> 4 & 3))


# ---------------------------------------------------------------- register forms and multiplies
_EXTENDS = (('SXTAH', 'SXTH'), ('UXTAH', 'UXTH'), ('SXTAB16', 'SXTB16'), ('UXTAB16', 'UXTB16'), ('SXTAB', 'SXTB'), ('UXTAB', 'UXTB'))
_PARALLEL = {0: 'ADD8', 1: 'ADD16', 2: 'ASX', 4: 'SUB8', 5: 'SUB16', 6: 'SAX'}
_PREFIX = {0: 'S', 1: 'Q', 2: 'SH', 4: 'U', 5: 'UQ', 6: 'UH'}
_MISC = {0: 'QADD', 1: 'QDADD', 2: 'QSUB', 3: 'QDSUB', 4: 'REV', 5: 'REV16', 6: 'RBIT', 7: 'REVSH', 8: 'SEL', 12: 'CLZ'}


def _registers(w):
    rn, rd, rm = w >> 16 & 15, w >> 8 & 15, w & 15
    if w >> 12 & 15 != 15 or rd in _BAD or rm in _BAD:
        return None
    high, op = w >> 20 & 15, w >> 4 & 15
    if high < 8:
        if op == 0:
            if rn in _BAD:
                return None
            return Insn(SHIFTS[high >> 1].upper(), 4, rd=rd, rm=rn, rs=rm, sets_flags=bool(high & 1), word=w)
        if op & 12 != 8 or high >= 6 or rn == SP:
            return None
        adding, plain = _EXTENDS[high]
        if rn == PC:
            return Insn(plain, 4, rd=rd, rm=rm, imm=(op & 3) * 8, word=w)
        return Insn(adding, 4, rd=rd, rn=rn, rm=rm, imm=(op & 3) * 8, word=w)
    if rn in _BAD:
        return None
    if op < 8:
        if high - 8 not in _PARALLEL or op not in _PREFIX:
            return None
        return Insn(_PREFIX[op] + _PARALLEL[high - 8], 4, rd=rd, rn=rn, rm=rm, word=w)
    if op >= 12 or high >= 12:
        return None
    name = _MISC.get((high - 8) << 2 | op & 3)
    if name is None:
        return None
    if name in ('REV', 'REV16', 'RBIT', 'REVSH', 'CLZ'):
        return Insn(name, 4, rd=rd, rm=rm, word=w) if rn == rm else None
    if name[0] == 'Q':      # QADD Rd, Rm, Rn: the operands stand the other way round
        return Insn(name, 4, rd=rd, rn=rm, rm=rn, word=w)
    return Insn(name, 4, rd=rd, rn=rn, rm=rm, word=w)


# op field -> (name without an added register, name with one, what the low two bits add to the name)
_MUL = {0: ('MUL', 'MLA', ('',)), 1: ('SMUL', 'SMLA', ('BB', 'BT', 'TB', 'TT')), 2: ('SMUAD', 'SMLAD', ('', 'X')),
        3: ('SMULW', 'SMLAW', ('B', 'T')), 4: ('SMUSD', 'SMLSD', ('', 'X')), 5: ('SMMUL', 'SMMLA', ('', 'R')),
        6: (None, 'SMMLS', ('', 'R')), 7: ('USAD8', 'USADA8', ('',))}


def _multiply(w):
    rn, ra, rd, rm, op, low = w >> 16 & 15, w >> 12 & 15, w >> 8 & 15, w & 15, w >> 20 & 7, w >> 4 & 3
    if w >> 6 & 3 or rn in _BAD or rd in _BAD or rm in _BAD or ra == SP:
        return None
    if op == 0 and low == 1:
        return Insn('MLS', 4, rd=rd, rn=rn, rm=rm, ra=ra, word=w) if ra != PC else None
    plain, adding, tails = _MUL[op]
    if low >= len(tails):
        return None
    if ra == PC:
        return Insn(plain + tails[low], 4, rd=rd, rn=rn, rm=rm, word=w) if plain else None
    return Insn(adding + tails[low], 4, rd=rd, rn=rn, rm=rm, ra=ra, word=w)


_LONG = {(0, 0): 'SMULL', (2, 0): 'UMULL', (4, 0): 'SMLAL', (6, 0): 'UMLAL', (6, 6): 'UMAAL',
         (4, 8): 'SMLALBB', (4, 9): 'SMLALBT', (4, 10): 'SMLALTB', (4, 11): 'SMLALTT',
         (4, 12): 'SMLALD', (4, 13): 'SMLALDX', (5, 12): 'SMLSLD', (5, 13): 'SMLSLDX'}


def _long_multiply(w, arch):
    rn, lo, hi, rm, op, low = w >> 16 & 15, w >> 12 & 15, w >> 8 & 15, w & 15, w >> 20 & 7, w >> 4 & 15
    if rn in _BAD or hi in _BAD or rm in _BAD:
        return None
    if op in (1, 3):
        if low != 15 or lo != 15 or DIV not in arch:
            return None
        return Insn('SDIV' if op == 1 else 'UDIV', 4, rd=hi, rn=rn, rm=rm, word=w)
    name = _LONG.get((op, low))
    if name is None or lo in _BAD or lo == hi:
        return None
    return Insn(name, 4, rd=lo, rt2=hi, rn=rn, rm=rm, word=w)


# ---------------------------------------------------------------- the whole
def decode(hw1, hw2=0, arch=V7A):
    """See the top of this file. hw2 is ignored for a 16-bit instruction."""
    if not is_wide(hw1):
        return _decode16(hw1, arch)
    if 'THUMB2' not in arch:
        return None
    w = hw1 << 16 | hw2
    if hw1 & 0xEC00 == 0xEC00:       # coprocessor space: NEON data, VFP, CP15
        if hw1 & 0xEF00 == 0xEF00:
            return Insn('NEON', 4, ext='neon', word=w)
        coproc = hw2 >> 8 & 15
        if coproc in (10, 11):
            return Insn('VFP', 4, ext='vfp', word=w)
        return Insn('CP', 4, ext='cp15' if coproc == 15 else 'cp', word=w)
    if hw1 & 0xFF10 == 0xF900:
        return Insn('NEON', 4, ext='neon', word=w)
    if hw1 >> 11 == 0b11101:
        if hw1 >> 9 & 1:
            return _data_reg(w)
        return _dual(w) if hw1 >> 6 & 1 else _multiple(w)
    if hw1 >> 11 == 0b11110:
        if hw2 >> 15:
            return _branch(w)
        return _plain_imm(w) if hw1 >> 9 & 1 else _data_imm(w)
    if hw1 >> 9 == 0xF800 >> 9:
        return _single(w)
    if hw1 >> 8 == 0xFA:
        return _registers(w)
    return _long_multiply(w, arch) if hw1 >> 7 & 1 else _multiply(w)


# Instructions that also read the register they write
_KEEPS = ('MOVT', 'BFI', 'BFC')
_ACCUMULATE = ('SMLAL', 'SMLSLD', 'UMLAL', 'UMAAL')


def _bit(reg):
    return 0 if reg is None else 1 << reg


def _reads(i):
    mask = _bit(i.rn) | _bit(i.rm) | _bit(i.rs) | _bit(i.ra)
    if i.op in _KEEPS or (i.mem and i.mem.store and not i.mem.exclusive):
        mask |= _bit(i.rd)
    if i.op.startswith(_ACCUMULATE):
        mask |= _bit(i.rd) | _bit(i.rt2)
    if i.mem and i.mem.store:
        mask |= _bit(i.rt2) | (i.reglist or 0)
    if i.flow == 'table' or i.op == 'ADR':
        mask |= 1 << PC
    return mask


def _writes(i):
    mask = 0
    if i.mem is None or not i.mem.store:
        mask = _bit(i.rd) | _bit(i.rt2) | (i.reglist or 0)
    elif i.mem.exclusive:
        mask = _bit(i.rd)
    if i.mem and i.mem.writeback:
        mask |= _bit(i.rn)
    if i.flow in ('call', 'callx'):
        mask |= 1 << LR
    if i.flow:
        mask |= 1 << PC
    return mask


def main():
    ap = argparse.ArgumentParser(description='Decode one Thumb-2 instruction, given as one or two 16-bit hex pieces.')
    ap.add_argument('piece', nargs='+', type=lambda t: int(t, 16), help='e.g. F04F 30FF')
    args = ap.parse_args()
    print(decode(args.piece[0], args.piece[1] if len(args.piece) > 1 else 0))


if __name__ == '__main__':
    main()
