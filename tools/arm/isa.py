# SPDX-License-Identifier: GPL-3.0-or-later
"""The ARM and Thumb instruction sets: what a word of code is.

Shared by every console with an ARM processor. This file knows ARMv4T, the version all of them
have; what later versions added comes from extension files that are asked first:

  v5te.py     ARMv5TE       v6k.py      ARMv6K, VFPv2
  v7a.py      ARMv7-A, VFPv3, NEON (neon.py)       thumb2.py   ARMv7's Thumb-2

  decode(word, thumb, arch)                        one word (ARM) or halfword (Thumb) -> Insn, or
                                                   None when it is no instruction on that version
  decode_at(read16, read32, address, thumb, arch)  the instruction at an address, whatever its
                                                   length: joins the two halves of a Thumb BL

`arch` is an open set of features (V4, V4T, V5TE, V6K, V7A below), so a new version is a few more names,
not a new table. An instruction has one `op` per meaning: Thumb's ADDS r0,#1 and ARM's ADDS
r0,r0,#1 are the same op with the same fields. No console, no memory map and no timing in here.

  python tools/arm/isa.py [--arch v4|v4t|v5te|v6k|v7a] [--thumb] <hex word> ...
"""
import argparse
import importlib
import os
import sys
from dataclasses import dataclass, replace
from typing import Optional

if __name__ == '__main__':   # (run as a script: let the extensions import `arm.isa`)
    sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

V4 = frozenset({'V4'})                      # ARM state only
V4T = V4 | {'THUMB'}
V5TE = V4T | {'V5', 'BLX', 'CLZ', 'DSP', 'LDRD', 'PLD', 'BKPT'}
V6K = V5TE | {'V6', 'SIMD', 'EXCL', 'HINTS', 'VFP2', 'UNALIGNED'}
V7A = V6K | {'V7', 'THUMB2', 'VFP3', 'NEON'}     # (no divide: that came with later processors, feature 'DIV')
ARCHES = {'v4': V4, 'v4t': V4T, 'v5te': V5TE, 'v6k': V6K, 'v7a': V7A}

ALWAYS = 14
SP, LR, PC = 13, 14, 15
CONDITIONS = ('eq', 'ne', 'cs', 'cc', 'mi', 'pl', 'vs', 'vc', 'hi', 'ls', 'ge', 'lt', 'gt', 'le', 'al')


@dataclass(frozen=True)
class Mem:
    """A memory access: bytes per item, sign extension, number of registers, how the address moves."""
    size: int
    store: bool = False
    signed: bool = False
    count: int = 1
    add: bool = True            # the offset is added (else taken off)
    index: bool = True          # the offset counts before the access (else after it)
    writeback: bool = False     # the base register keeps the moved address
    exclusive: bool = False
    user: bool = False          # LDRT and its kin; LDM/STM: the user-mode registers


@dataclass(frozen=True)
class Insn:
    """One decoded instruction."""
    op: str
    size: int = 4               # bytes
    cond: int = ALWAYS
    rd: Optional[int] = None    # the result; the (first) data register of a load or store
    rn: Optional[int] = None    # the first operand; the base of a load or store
    rm: Optional[int] = None    # the second operand
    rs: Optional[int] = None    # the register that says how far rm is shifted; a multiply's second factor
    ra: Optional[int] = None    # the register a multiply-accumulate adds
    rt2: Optional[int] = None   # the second data register; the upper half of a 64-bit product
    imm: Optional[int] = None
    shift: Optional[tuple] = None    # (kind, amount) for rm; amount None: rs says it
    reglist: Optional[int] = None
    sets_flags: bool = False
    mem: Optional[Mem] = None
    flow: Optional[str] = None  # jump, call, callx (call, switch state), return, computed, computed-call,
                                # table (computed, with a table the finder knows), exception
    target: Optional[int] = None     # jumps and calls: distance from what PC reads as (address + 8, Thumb + 4)
    carry: Optional[int] = None      # the carry a flag-setting logical takes from its immediate, or None
    ext: Optional[str] = None        # the extension file whose emit() knows the meaning; None: semantics.py
    regular: bool = True        # False: ARM calls this form unpredictable, or only an operating system may
                                # use it. No game's compiler writes it, so a code finder takes it for data
    word: int = 0
    lsb: Optional[int] = None   # (Thumb-2)
    width: Optional[int] = None
    it: Optional[tuple] = None

    @property
    def reads(self):
        """The registers it reads, as a bit mask."""
        m = _mask(self.rn, self.rm, self.rs, self.ra)
        if self.mem and self.mem.store and self.op not in ('SWP', 'SWPB'):
            m |= self.reglist if self.reglist is not None else _mask(None if self.mem.exclusive else self.rd, self.rt2)
        if self.op in ('MOVT', 'BFI', 'BFC'):
            m |= _mask(self.rd)
        if self.op in ('UMLAL', 'SMLAL', 'UMAAL', 'DUALMULL'):
            m |= _mask(self.rd, self.rt2)
        if self.op == 'BL_SUFFIX':
            m |= _mask(LR)
        return m

    @property
    def writes(self):
        """The registers it writes, as a bit mask."""
        m = 0
        if self.mem:
            if not self.mem.store:
                m = self.reglist if self.reglist is not None else _mask(self.rd, self.rt2)
            elif self.op in ('SWP', 'SWPB') or self.mem.exclusive:      # (what was there; whether it worked)
                m = _mask(self.rd)
            if self.mem.writeback:
                m |= _mask(self.rn)
        elif self.op not in COMPARES:
            m = _mask(self.rd, self.rt2)
        if self.op in ('BL', 'BLX', 'BL_PREFIX', 'BL_SUFFIX'):
            m |= _mask(LR)
        if self.flow and self.flow != 'exception':
            m |= _mask(PC)
        return m


def _mask(*registers):
    m = 0
    for r in registers:
        if r is not None:
            m |= 1 << r
    return m


DATA_OPS = ('AND', 'EOR', 'SUB', 'RSB', 'ADD', 'ADC', 'SBC', 'RSC', 'TST', 'TEQ', 'CMP', 'CMN', 'ORR', 'MOV', 'BIC', 'MVN',
            'ORN')      # (Thumb-2 only; the first sixteen stand in the order of their ARM encoding)
COMPARES = ('TST', 'TEQ', 'CMP', 'CMN')
LOGICAL = ('AND', 'EOR', 'TST', 'TEQ', 'ORR', 'MOV', 'BIC', 'MVN', 'ORN')   # C comes from the shifter, V stays
SHIFTS = ('lsl', 'lsr', 'asr', 'ror')


def signed(value, bits):
    return value - (1 << bits) if value >> (bits - 1) & 1 else value


def imm_shift(kind, amount):
    """The (kind, amount) of a shift by a fixed amount, from its two fields."""
    if amount == 0:
        return (None, ('lsr', 32), ('asr', 32), ('rrx', 1))[kind]
    return SHIFTS[kind], amount


def _jump_kind(rm):
    return 'return' if rm == LR else 'computed'


# ------------------------------------------------------------------------------------------ ARM

def _arm_data(w, cond):
    op, s = DATA_OPS[w >> 21 & 15], bool(w >> 20 & 1)
    rn, rd = w >> 16 & 15, w >> 12 & 15
    f = dict(cond=cond, word=w, sets_flags=s)
    regular = True
    if op in COMPARES:
        regular = rd == 0
        rd = None
    if op in ('MOV', 'MVN'):
        regular = rn == 0
        rn = None
    if w >> 25 & 1:
        turn = w >> 7 & 30
        value = w & 0xFF
        value = (value >> turn | value << (32 - turn)) & 0xFFFFFFFF
        f.update(imm=value, carry=value >> 31 if turn else None)
    else:
        f.update(rm=w & 15)
        if w >> 4 & 1:
            f.update(rs=w >> 8 & 15, shift=(SHIFTS[w >> 5 & 3], None))
            regular = regular and PC not in (rd, rn, w & 15, w >> 8 & 15)
        else:
            f.update(shift=imm_shift(w >> 5 & 3, w >> 7 & 31))
    if rd == PC:
        if s:
            # "and put the saved status register back": the way out of an exception
            return Insn(op, rd=rd, rn=rn, flow='computed', regular=False, **f)
        f['flow'] = _jump_kind(f.get('rm')) if op == 'MOV' and not f.get('shift') else 'computed'
    return Insn(op, rd=rd, rn=rn, regular=regular, **f)


def _arm_multiply(w, cond):
    hi, lo, rs, rm = w >> 16 & 15, w >> 12 & 15, w >> 8 & 15, w & 15
    kind, s = w >> 21 & 7, bool(w >> 20 & 1)
    f = dict(cond=cond, word=w, sets_flags=s, rm=rm, rs=rs)
    if kind < 2:
        ok = PC not in (hi, rm, rs) and (lo != PC if kind else lo == 0)
        return Insn('MLA' if kind else 'MUL', rd=hi, ra=lo if kind else None, regular=ok, **f)
    if kind < 4:
        return None
    op = ('UMULL', 'UMLAL', 'SMULL', 'SMLAL')[kind & 3]
    return Insn(op, rd=lo, rt2=hi, regular=PC not in (hi, lo, rm, rs) and hi != lo, **f)


def _arm_half(w, cond):
    """LDRH, STRH, LDRSB, LDRSH"""
    load, kind = w >> 20 & 1, w >> 5 & 3
    if not load and kind != 1:
        return None                     # (LDRD, STRD: ARMv5TE)
    index, add, fixed, w_bit = (bool(w >> b & 1) for b in (24, 23, 22, 21))
    rn, rd = w >> 16 & 15, w >> 12 & 15
    writeback = w_bit or not index
    rm = None if fixed else w & 15
    regular = rd != PC and (index or not w_bit) and (fixed or not w >> 8 & 15) and rm != PC
    if writeback and (rn == PC or rn == rd):
        regular = False
    size, sign = (1, True) if kind == 2 else (2, kind == 3)
    return Insn('LDR' if load else 'STR', cond=cond, word=w, rd=rd, rn=rn, rm=rm,
                imm=(w >> 4 & 0xF0 | w & 15) if fixed else None, regular=regular,
                mem=Mem(size, store=not load, signed=sign, add=add, index=index, writeback=writeback))


def _arm_word(w, cond):
    """LDR, STR, LDRB, STRB"""
    if w >> 25 & 1 and w >> 4 & 1:
        return None                     # (ARMv6's media instructions)
    index, add, byte, w_bit, load = (bool(w >> b & 1) for b in (24, 23, 22, 21, 20))
    rn, rd = w >> 16 & 15, w >> 12 & 15
    f = dict(cond=cond, word=w, rd=rd, rn=rn)
    writeback = w_bit or not index
    regular = not (byte and rd == PC) and not (writeback and (rn == PC or rn == rd))
    if w >> 25 & 1:
        f.update(rm=w & 15, shift=imm_shift(w >> 5 & 3, w >> 7 & 31))
        regular = regular and w & 15 != PC
    else:
        f.update(imm=w & 0xFFF)
    if load and rd == PC:
        f['flow'] = 'return' if rn == SP and writeback else 'computed'
    return Insn('LDR' if load else 'STR', regular=regular,
                mem=Mem(1 if byte else 4, store=not load, add=add, index=index, writeback=writeback,
                        user=w_bit and not index), **f)


def _arm_block(w, cond):
    """LDM, STM"""
    before, add, other_mode, writeback, load = (bool(w >> b & 1) for b in (24, 23, 22, 21, 20))
    rn, regs = w >> 16 & 15, w & 0xFFFF
    regular = rn != PC and regs != 0 and not other_mode
    if writeback and regs >> rn & 1 and (load or regs & ((1 << rn) - 1)):
        regular = False
    f = {}
    if load and regs >> PC & 1:
        f['flow'] = 'return' if rn == SP and writeback else 'computed'
    return Insn('LDM' if load else 'STM', cond=cond, word=w, rn=rn, reglist=regs, regular=regular,
                mem=Mem(4, store=not load, count=bin(regs).count('1'), add=add, index=before, writeback=writeback,
                        user=other_mode), **f)


def _decode_arm(w, arch):
    cond = w >> 28
    if cond == 15:
        return None
    top = w >> 25 & 7
    if top == 0 and w & 0x90 == 0x90:
        if w & 0x60:
            return _arm_half(w, cond)
        if w & 0x0F000000 == 0:
            return _arm_multiply(w, cond)
        if w & 0x0FB00F00 == 0x01000000:
            byte = w >> 22 & 1
            rn, rd, rm = w >> 16 & 15, w >> 12 & 15, w & 15
            return Insn('SWPB' if byte else 'SWP', cond=cond, word=w, rd=rd, rn=rn, rm=rm, mem=Mem(1 if byte else 4, store=True),
                        regular=PC not in (rn, rd, rm) and rn not in (rd, rm))
        return None
    if top <= 1:
        if w & 0x01900000 == 0x01000000:    # the compares without S: other things live there
            if w & 0x0FFFFFF0 == 0x012FFF10 and 'THUMB' in arch:
                rm = w & 15
                return Insn('BX', cond=cond, word=w, rm=rm, flow=_jump_kind(rm))
            if w & 0x0FBF0FFF == 0x010F0000:
                return Insn('MRS', cond=cond, word=w, rd=w >> 12 & 15, imm=w >> 22 & 1, regular=w >> 12 & 15 != PC)
            if w & 0x0FB0FFF0 == 0x0120F000 and w >> 16 & 15:
                return Insn('MSR', cond=cond, word=w, rm=w & 15, reglist=w >> 16 & 15, lsb=w >> 22 & 1, regular=w & 15 != PC)
            if w & 0x0FB0F000 == 0x0320F000 and w >> 16 & 15:
                turn = w >> 7 & 30
                value = w & 0xFF
                value = (value >> turn | value << (32 - turn)) & 0xFFFFFFFF
                return Insn('MSR', cond=cond, word=w, imm=value, reglist=w >> 16 & 15, lsb=w >> 22 & 1)
            return None
        return _arm_data(w, cond)
    if top <= 3:
        return _arm_word(w, cond)
    if top == 4:
        return _arm_block(w, cond)
    if top == 5:
        link = w >> 24 & 1
        return Insn('BL' if link else 'B', cond=cond, word=w, flow='call' if link else 'jump', target=signed(w & 0xFFFFFF, 24) * 4)
    if top == 7 and w >> 24 & 1:
        return Insn('SVC', cond=cond, word=w, imm=w & 0xFFFFFF)
    return Insn('COP', cond=cond, word=w, flow='exception', regular=False)   # a coprocessor nobody claimed


# ---------------------------------------------------------------------------------------- Thumb

def _thumb_alu(h):
    op, b, a = h >> 6 & 15, h >> 3 & 7, h & 7
    name = ('AND', 'EOR', 'LSL', 'LSR', 'ASR', 'ADC', 'SBC', 'ROR', 'TST', 'NEG', 'CMP', 'CMN', 'ORR', 'MUL', 'BIC', 'MVN')[op]
    f = dict(size=2, word=h, sets_flags=True)
    if name in ('LSL', 'LSR', 'ASR', 'ROR'):
        return Insn('MOV', rd=a, rm=a, rs=b, shift=(name.lower(), None), **f)
    if name == 'NEG':
        return Insn('RSB', rd=a, rn=b, imm=0, **f)
    if name == 'MUL':
        return Insn('MUL', rd=a, rm=b, rs=a, **f)
    if name in COMPARES:
        return Insn(name, rn=a, rm=b, **f)
    if name == 'MVN':
        return Insn('MVN', rd=a, rm=b, **f)
    return Insn(name, rd=a, rn=a, rm=b, **f)


def _thumb_high(h, arch):
    op, rm, rd = h >> 8 & 3, h >> 3 & 15, h & 7 | h >> 4 & 8
    f = dict(size=2, word=h)
    if op == 3:
        if h & 0x87:
            return None                 # (BLX: ARMv5; the low bits must be zero)
        return Insn('BX', rm=rm, flow=_jump_kind(rm), **f)
    # (both registers low: unpredictable before ARMv6; compilers use the other forms)
    regular = rd > 7 or rm > 7 or ('V6' in arch and op != 1)
    if op == 1:
        # (two low registers: ARM calls that form unpredictable, but clang writes it for atomic operations without
        # optimisation, from ARMv6 on, and processors compare all the same)
        return Insn('CMP', rn=rd, rm=rm, sets_flags=True, regular=(regular or 'V6' in arch) and rd != PC, **f)
    if rd == PC:
        f['flow'] = _jump_kind(rm) if op == 2 else 'computed'
    if op == 0:
        return Insn('ADD', rd=rd, rn=rd, rm=rm, regular=regular and not rd == rm == PC, **f)
    return Insn('MOV', rd=rd, rm=rm, regular=regular, **f)


def _thumb_mem(h, op, **f):
    size, sign, store = {'STR': (4, 0, 1), 'STRH': (2, 0, 1), 'STRB': (1, 0, 1), 'LDRSB': (1, 1, 0), 'LDR': (4, 0, 0),
                         'LDRH': (2, 0, 0), 'LDRB': (1, 0, 0), 'LDRSH': (2, 1, 0)}[op]
    return Insn('STR' if store else 'LDR', size=2, word=h, mem=Mem(size, store=bool(store), signed=bool(sign)), **f)


def _decode_thumb(h, arch):
    top = h >> 12
    a, b, c = h & 7, h >> 3 & 7, h >> 6 & 7
    f = dict(size=2, word=h)
    if top < 2:
        kind = h >> 11 & 3
        if kind < 3:
            return Insn('MOV', rd=a, rm=b, shift=imm_shift(kind, h >> 6 & 31), sets_flags=True, **f)
        op = 'SUB' if h >> 9 & 1 else 'ADD'
        return Insn(op, rd=a, rn=b, sets_flags=True, **({'imm': c} if h >> 10 & 1 else {'rm': c}), **f)
    if top < 4:
        r, imm = h >> 8 & 7, h & 0xFF
        op = ('MOV', 'CMP', 'ADD', 'SUB')[h >> 11 & 3]
        return Insn(op, rd=None if op == 'CMP' else r, rn=None if op == 'MOV' else r, imm=imm, sets_flags=True, **f)
    if top == 4:
        if h >> 11 & 1:
            return _thumb_mem(h, 'LDR', rd=h >> 8 & 7, rn=PC, imm=(h & 0xFF) * 4)
        return _thumb_high(h, arch) if h >> 10 & 1 else _thumb_alu(h)
    if top == 5:
        op = ('STR', 'STRH', 'STRB', 'LDRSB', 'LDR', 'LDRH', 'LDRB', 'LDRSH')[h >> 9 & 7]
        return _thumb_mem(h, op, rd=a, rn=b, rm=c)
    if top < 9:
        imm, load = h >> 6 & 31, h >> 11 & 1
        op, scale = {6: ('', 4), 7: ('B', 1), 8: ('H', 2)}[top]
        return _thumb_mem(h, ('LDR' if load else 'STR') + op, rd=a, rn=b, imm=imm * scale)
    if top == 9:
        return _thumb_mem(h, 'LDR' if h >> 11 & 1 else 'STR', rd=h >> 8 & 7, rn=SP, imm=(h & 0xFF) * 4)
    if top == 10:
        if h >> 11 & 1:
            return Insn('ADD', rd=h >> 8 & 7, rn=SP, imm=(h & 0xFF) * 4, **f)
        return Insn('ADR', rd=h >> 8 & 7, imm=(h & 0xFF) * 4, **f)
    if top == 11:
        if h & 0xFF00 == 0xB000:
            return Insn('SUB' if h >> 7 & 1 else 'ADD', rd=SP, rn=SP, imm=(h & 0x7F) * 4, **f)
        if h & 0x0600 == 0x0400:
            load = h >> 11 & 1
            regs = h & 0xFF | (h >> 8 & 1) << (PC if load else LR)
            if load and regs >> PC & 1:
                f['flow'] = 'return'
            return Insn('LDM' if load else 'STM', rn=SP, reglist=regs, regular=regs != 0,
                        mem=Mem(4, store=not load, count=bin(regs).count('1'), add=bool(load), index=not load, writeback=True), **f)
        return None
    if top == 12:
        load, rn, regs = h >> 11 & 1, h >> 8 & 7, h & 0xFF
        held = bool(regs >> rn & 1)
        return Insn('LDM' if load else 'STM', rn=rn, reglist=regs,
                    regular=regs != 0 and not (held and not load and regs & ((1 << rn) - 1)),
                    # (a base that is itself loaded keeps the loaded value: no writeback)
                    mem=Mem(4, store=not load, count=bin(regs).count('1'), index=False, writeback=not (load and held)), **f)
    if top == 13:
        cond = h >> 8 & 15
        if cond == 15:
            return Insn('SVC', imm=h & 0xFF, **f)
        if cond == 14:          # UDF, which programs stop themselves with. (Only for ARMv7 so far: see test_arm_isa)
            return Insn('UNDEF', flow='exception', regular=False, **f) if 'THUMB2' in arch else None
        return Insn('B', cond=cond, flow='jump', target=signed(h & 0xFF, 8) * 2, **f)
    kind = h >> 11 & 3
    if kind == 0:
        return Insn('B', flow='jump', target=signed(h & 0x7FF, 11) * 2, **f)
    if kind == 2:
        return Insn('BL_PREFIX', imm=signed(h & 0x7FF, 11) << 12, **f)
    if kind == 3:
        return Insn('BL_SUFFIX', imm=(h & 0x7FF) * 2, flow='computed-call', **f)
    return None


# ----------------------------------------------------------------------------------- everything

# (feature, module, its decode function): asked in this order, before this file's own tables
_EXTENSIONS = (('V7', 'v7a', 'decode_v7a'), ('V6', 'v6k', 'decode_v6k'), ('V5', 'v5te', 'decode_v5te'))
_loaded = {}


def extension(name):
    """The module of an extension (v5te, v6k, thumb2), loaded when an arch first needs it."""
    if name not in _loaded:
        _loaded[name] = importlib.import_module('arm.' + name)
    return _loaded[name]


def decode(word, thumb=False, arch=V4T):
    """One word (ARM) or halfword (Thumb) -> its description, or None. Two-piece Thumb-2 instructions
    need decode_at()."""
    if thumb and 'THUMB' not in arch:
        return None
    for feature, module, function in _EXTENSIONS:
        if feature in arch:
            insn = getattr(extension(module), function)(word, thumb)
            if insn is not None:
                return insn
    return _decode_thumb(word, arch) if thumb else _decode_arm(word, arch)


def decode_at(read16, read32, address, thumb, arch=V4T):
    """The instruction at an address, or None (nothing there, or no instruction). The two halves of a
    Thumb BL come out as one 'BL' (or 'BLX') of size 4."""
    if not thumb:
        word = read32(address)
        return None if word is None else decode(word, False, arch)
    first = read16(address)
    if first is None or 'THUMB' not in arch:
        return None
    if 'THUMB2' in arch:
        insn = extension('thumb2').decode(first, read16(address + 2) or 0, arch)
        if insn is not None or first >= 0xE800:     # (the first half of a two-piece instruction, whatever it is)
            return insn
    insn = decode(first, True, arch)
    if insn is None or insn.op != 'BL_PREFIX':
        return insn
    second = read16(address + 2)
    if second is None:
        return insn
    if second >> 11 == 31:
        return Insn('BL', size=4, flow='call', target=insn.imm + (second & 0x7FF) * 2, word=first << 16 | second)
    if second >> 11 == 29 and not second & 1 and 'BLX' in arch:
        return Insn('BLX', size=4, flow='callx', target=insn.imm + (second & 0x7FF) * 2, word=first << 16 | second)
    return insn


def reads_pc_as(address, thumb):
    """The value an instruction at `address` gets when it reads PC."""
    return address + (4 if thumb else 8) & 0xFFFFFFFF


def target_of(insn, address, thumb):
    """Where a jump or call with a fixed target goes -> (address, thumb), or None."""
    if insn.flow == 'call' and insn.ext == 'v5te':      # (v5te.py: BLX to Thumb; the distance is in imm)
        return reads_pc_as(address, False) + insn.imm & 0xFFFFFFFF, True
    distance = getattr(insn, 'target', None)
    if distance is None:
        return None
    to = reads_pc_as(address, thumb) + distance & 0xFFFFFFFF
    if insn.flow == 'callx':
        return (to & ~3, False) if thumb else (to, True)
    return to, thumb


def with_condition(insn, cond, sets_flags=None):
    """The same instruction under a condition that isn't in its own bits, for a walker that knows of
    one (Thumb-2's IT); it may also take the flag setting away."""
    return replace(insn, cond=cond, **({} if sets_flags is None else {'sets_flags': sets_flags}))


def conditional(insn):
    """Whether it may also do nothing: a condition of its own (or IT's), or Thumb-2's jump on a register being 0"""
    return insn.cond != ALWAYS or insn.op in ('CBZ', 'CBNZ')


def main():
    ap = argparse.ArgumentParser(description='What an ARM or Thumb instruction is.')
    ap.add_argument('words', nargs='+', help='instructions in hex')
    ap.add_argument('--thumb', action='store_true', help='Thumb halfwords instead of ARM words')
    ap.add_argument('--arch', choices=sorted(ARCHES), default='v4t')
    args = ap.parse_args()
    for text in args.words:
        insn = decode(int(text, 16), args.thumb, ARCHES[args.arch])
        if insn is None:
            print(f'{text}: no instruction')
            continue
        shown = {k: v for k, v in vars(insn).items() if v not in (None, False) and k not in ('op', 'word', 'regular')}
        print(f'{text}: {insn.op} ' + ' '.join(f'{k}={v}' for k, v in shown.items()) + ('' if insn.regular else '  (unpredictable form)'))


if __name__ == '__main__':
    main()
