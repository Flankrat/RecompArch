# SPDX-License-Identifier: GPL-3.0-or-later
"""The instructions ARMv5TE added to ARMv4T: how to recognise them and what C they become.

The Nintendo DS's main processor (ARM946E-S) runs ARMv5TE code; the Game Boy Advance and the
DS's second processor run ARMv4T. Everything the two share belongs to the shared ARM front end;
this file holds only what is new:

  decode_v5te(word, thumb=False)   the instruction as a V5Insn, or None when ARMv4T has it
                                   already (or it is no instruction)
  emit(insn, pc)                   the C statements it becomes

The C calls runtime/arm/arm_v5te.h for the arithmetic and reaches registers and memory only
through the shared front end's macros, which each console defines:

  ARM_R(n)                    register n, readable and writable
  ARM_SET_Q()                 the sticky overflow flag (CPSR bit 27) becomes 1
  ARM_LD32(addr, seq)         the aligned word that holds addr; seq: 1 when it follows the last access
  ARM_ST32(addr, value, seq)
  ARM_GOTO(addr, thumb)       go on at addr, as Thumb code when thumb is 1
  ARM_UNDEF(word, pc)         the processor's "undefined instruction" exception

One change is not in new instructions and so not in here: loading r15 from memory (LDR, LDM, POP).
On ARMv4T the processor stays in the state it is in and drops the address's low bits; on ARMv5TE bit 0
of the loaded word chooses, 1 for Thumb and 0 for ARM, as BX does. Compilers return from functions
that way, so code for the DS's main processor goes wrong without it, and code for the second one goes
wrong with it. decode_v5te answers None for these; the shared front end emits them and has to be told
which processor it compiles for.

A condition (`cond`, 0-14) is the caller's business, as for every ARM instruction: the
statements here are what happens when it holds.

  python tools/arm/v5te.py <hex word> ...            what an instruction is and becomes
  python tools/arm/v5te.py --thumb <hex halfword> ...
"""
import argparse
from dataclasses import dataclass
from typing import Optional

ALWAYS = 14


@dataclass(frozen=True)
class V5Insn:
    """One decoded instruction. The field names are the shared front end's Insn's."""
    op: str                       # one name per meaning, the same for ARM and Thumb spellings
    feature: str                  # which addition it belongs to: BLX, CLZ, DSP, LDRD, PLD, BKPT, COP2
    word: int
    size: int                     # bytes: 4 (ARM) or 2 (Thumb)
    cond: int = ALWAYS
    rd: Optional[int] = None
    rn: Optional[int] = None
    rm: Optional[int] = None
    rs: Optional[int] = None
    imm: Optional[int] = None     # an offset: signed for branches, 0 or more for LDRD/STRD
    x: int = 0                    # which half of rm (1: the upper)
    y: int = 0                    # which half of rs
    pre: bool = True              # LDRD/STRD: the offset counts before the access...
    up: bool = True               # ...is added (else taken off)...
    writeback: bool = False       # ...and the base register keeps the new address
    flow: Optional[str] = None    # None, 'call' (address known), 'computed-call', 'exception'
    ext: str = 'v5te'             # tells the shared front end whose emit() to call
    regular: bool = True          # False: ARM calls this form unpredictable; no compiler writes
                                  # it, so a code finder should take it for data

    @property
    def reads(self):
        """The registers it reads, as a bit mask."""
        mask = _mask(self.rm, self.rs)
        if self.op in ('SMLA', 'SMLAW', 'QADD', 'QSUB', 'QDADD', 'QDSUB', 'LDRD', 'STRD', 'PLD'):
            mask |= _mask(self.rn)
        if self.op == 'SMLAL16':
            mask |= _mask(self.rd, self.rn)
        if self.op == 'STRD':
            mask |= _mask(self.rd, self.rd + 1)
        if self.op == 'BLX_PAIR':
            mask |= _mask(14)
        return mask

    @property
    def writes(self):
        """The registers it writes, as a bit mask (15: it always jumps)."""
        if self.op in ('BLX', 'BLX_REG', 'BLX_PAIR'):
            return _mask(14, 15)
        if self.op == 'SMLAL16':
            return _mask(self.rd, self.rn)
        mask = 0
        if self.op == 'LDRD':
            mask = _mask(self.rd, self.rd + 1)
        elif self.op not in ('STRD', 'PLD', 'BKPT', 'COP2'):
            mask = _mask(self.rd)
        if self.writeback:
            mask |= _mask(self.rn)
        return mask

    @property
    def writes_q(self):
        return self.op in ('SMLA', 'SMLAW', 'QADD', 'QSUB', 'QDADD', 'QDSUB')


def _mask(*regs):
    m = 0
    for r in regs:
        if r is not None:
            m |= 1 << r
    return m


def _signed(value, bits):
    return value - (1 << bits) if value >> (bits - 1) else value


def _r(word, shift):
    return word >> shift & 15


def _saturating(word, cond):
    rd, rn, rm = _r(word, 12), _r(word, 16), _r(word, 0)
    op = ('QADD', 'QSUB', 'QDADD', 'QDSUB')[word >> 21 & 3]
    return V5Insn(op, 'DSP', word, 4, cond, rd=rd, rn=rn, rm=rm,
                  regular=15 not in (rd, rn, rm) and not word & 0xF00)


def _multiply(word, cond):
    # The multiplies keep their result where others keep the first operand (bits 16-19). For
    # SMLAL16 rd is the upper half of the 64-bit number and rn the lower.
    rd, rn, rs, rm = _r(word, 16), _r(word, 12), _r(word, 8), _r(word, 0)
    x, y = word >> 5 & 1, word >> 6 & 1
    kind = word >> 21 & 3
    regs = [rd, rn, rs, rm]
    if kind == 0:
        op = 'SMLA'
    elif kind == 1:
        op, x = ('SMULW' if x else 'SMLAW'), 0
    elif kind == 2:
        op = 'SMLAL16'
    else:
        op = 'SMUL'
    regular = 15 not in regs
    if op in ('SMUL', 'SMULW'):
        regular = 15 not in (rd, rs, rm) and rn == 0
        rn = None
    if op == 'SMLAL16' and rd == rn:
        regular = False
    return V5Insn(op, 'DSP', word, 4, cond, rd=rd, rn=rn, rm=rm, rs=rs, x=x, y=y, regular=regular)


def _double(word, cond):
    rd, rn = _r(word, 12), _r(word, 16)
    pre, up, imm_form, w = (bool(word >> b & 1) for b in (24, 23, 22, 21))
    rm = imm = None
    if imm_form:
        imm = word >> 4 & 0xF0 | word & 0xF
    else:
        rm = _r(word, 0)
    op = 'STRD' if word & 0x20 else 'LDRD'
    if rd & 1:
        # Two registers starting at an odd one: undefined in ARM's manual
        return V5Insn('UNDEF', 'LDRD', word, 4, cond, flow='exception', regular=False)
    writeback = w or not pre
    regular = rd != 14 and (pre or not w) and rm != 15 and (imm_form or not word & 0xF00)
    if writeback and (rn == 15 or rn in (rd, rd + 1)):
        regular = False
    if op == 'LDRD' and rm is not None and rm in (rd, rd + 1):
        regular = False
    return V5Insn(op, 'LDRD', word, 4, cond, rd=rd, rn=rn, rm=rm, imm=imm, pre=pre, up=up,
                  writeback=writeback, regular=regular)


def _decode_arm(word):
    cond = word >> 28
    if cond == 15:
        # ARMv4T had "never" here; ARMv5 put new instructions in its place
        if word & 0x0E000000 == 0x0A000000:
            offset = _signed(word & 0xFFFFFF, 24) * 4 + (word >> 23 & 2)
            return V5Insn('BLX', 'BLX', word, 4, imm=offset, flow='call')
        if word & 0x0D70F000 == 0x0550F000 and not (word & 0x02000000 and word & 0x10):
            return V5Insn('PLD', 'PLD', word, 4, rn=_r(word, 16),
                          rm=_r(word, 0) if word & 0x02000000 else None)
        if word & 0x0F000000 == 0x0E000000 or word & 0x0E000000 == 0x0C000000:
            # CDP2, LDC2, STC2, MCR2, MRC2: the DS has no coprocessor that answers them
            return V5Insn('COP2', 'COP2', word, 4, flow='exception', regular=False)
        return None
    if word & 0x0FF000F0 == 0x01200030:
        rm = _r(word, 0)
        return V5Insn('BLX_REG', 'BLX', word, 4, cond, rm=rm, flow='computed-call',
                      regular=rm != 15 and word & 0xFFF00 == 0xFFF00)
    if word & 0x0FF000F0 == 0x01600010:
        rd, rm = _r(word, 12), _r(word, 0)
        return V5Insn('CLZ', 'CLZ', word, 4, cond, rd=rd, rm=rm,
                      regular=15 not in (rd, rm) and word & 0xF0F00 == 0xF0F00)
    if word & 0x0F9000F0 == 0x01000050:
        return _saturating(word, cond)
    if word & 0x0F900090 == 0x01000080:
        return _multiply(word, cond)
    if word & 0x0FF000F0 == 0x01200070:
        return V5Insn('BKPT', 'BKPT', word, 4, cond, imm=word >> 4 & 0xFFF0 | word & 15,
                      flow='exception', regular=cond == ALWAYS)
    if word & 0x0E1000D0 == 0x000000D0:
        return _double(word, cond)
    if word & 0x0FE00000 == 0x0C400000:
        # MCRR, MRRC: two registers to or from a coprocessor; again none on the DS
        return V5Insn('COP2', 'COP2', word, 4, cond, flow='exception', regular=False)
    return None


def _decode_thumb(half):
    if half & 0xFF80 == 0x4780:
        rm = half >> 3 & 15
        return V5Insn('BLX_REG', 'BLX', half, 2, rm=rm, flow='computed-call',
                      regular=rm != 15 and not half & 7)
    if half & 0xF800 == 0xE800:
        # The second half of a call into ARM code; the first half is ARMv4T's, and left the
        # upper part of the address in r14. An odd offset is undefined.
        if half & 1:
            return V5Insn('UNDEF', 'BLX', half, 2, flow='exception', regular=False)
        return V5Insn('BLX_PAIR', 'BLX', half, 2, imm=(half & 0x7FF) * 2, flow='computed-call')
    if half & 0xFF00 == 0xBE00:
        return V5Insn('BKPT', 'BKPT', half, 2, imm=half & 0xFF, flow='exception')
    return None


def decode_v5te(word, thumb=False):
    """The instruction as a V5Insn, or None when it isn't one of ARMv5TE's additions."""
    return _decode_thumb(word) if thumb else _decode_arm(word)


def emit(insn, pc):
    """The C statements (a list of lines) for an instruction at address pc."""
    after = pc + insn.size

    def r(n):
        # r15 reads as the address two instructions on
        return f'0x{(pc + 2 * insn.size) & 0xFFFFFFFF:08x}u' if n == 15 else f'ARM_R({n})'

    op = insn.op
    if op == 'CLZ':
        return [f'ARM_R({insn.rd}) = arm_clz({r(insn.rm)});']
    if op in ('QADD', 'QSUB', 'QDADD', 'QDSUB'):
        return [f'{{ int q = 0; ARM_R({insn.rd}) = arm_{op.lower()}({r(insn.rm)}, {r(insn.rn)}, &q); '
                f'if (q) ARM_SET_Q(); }}']
    if op == 'SMUL':
        return [f'ARM_R({insn.rd}) = arm_smulxy({r(insn.rm)}, {r(insn.rs)}, {insn.x}, {insn.y});']
    if op == 'SMULW':
        return [f'ARM_R({insn.rd}) = arm_smulwy({r(insn.rm)}, {r(insn.rs)}, {insn.y});']
    if op in ('SMLA', 'SMLAW'):
        product = (f'arm_smulxy({r(insn.rm)}, {r(insn.rs)}, {insn.x}, {insn.y})' if op == 'SMLA' else
                   f'arm_smulwy({r(insn.rm)}, {r(insn.rs)}, {insn.y})')
        return [f'{{ int q = 0; ARM_R({insn.rd}) = arm_add_note({product}, {r(insn.rn)}, &q); '
                f'if (q) ARM_SET_Q(); }}']
    if op == 'SMLAL16':
        return [f'{{ const uint64_t v = arm_smlalxy({r(insn.rn)}, {r(insn.rd)}, {r(insn.rm)}, {r(insn.rs)}, '
                f'{insn.x}, {insn.y}); ARM_R({insn.rn}) = (uint32_t)v; ARM_R({insn.rd}) = (uint32_t)(v >> 32); }}']
    if op in ('LDRD', 'STRD'):
        return _emit_double(insn, r)
    if op == 'PLD':
        return ['/* pld: a hint to the cache */']
    if op == 'BLX':
        return [f'ARM_R(14) = 0x{after & 0xFFFFFFFF:08x}u;',
                f'ARM_GOTO(0x{(pc + 8 + insn.imm) & 0xFFFFFFFF:08x}u, 1);']
    if op == 'BLX_REG':
        # (the target is read first: r14 may hold it)
        link = after | (1 if insn.size == 2 else 0)
        return [f'{{ const uint32_t t = {r(insn.rm)}; ARM_R(14) = 0x{link & 0xFFFFFFFF:08x}u; '
                f'ARM_GOTO(t & (t & 1u ? ~1u : ~3u), t & 1u); }}']
    if op == 'BLX_PAIR':
        return [f'{{ const uint32_t t = (ARM_R(14) + {insn.imm}u) & ~3u; '
                f'ARM_R(14) = 0x{(after | 1) & 0xFFFFFFFF:08x}u; ARM_GOTO(t, 0); }}']
    if op in ('BKPT', 'COP2', 'UNDEF'):
        # BKPT too: with no debugger on it a DS never gets past one, and melonDS
        # (src/ARM_InstrTable.h, commit 068ef39: A_UNK) raises the same exception for it
        return [f'ARM_UNDEF(0x{insn.word:0{insn.size * 2}x}u, 0x{pc & 0xFFFFFFFF:08x}u);']
    raise ValueError(f'no C for {op}')


def _emit_double(insn, r):
    base = r(insn.rn)
    offset = f'{insn.imm}u' if insn.rm is None else r(insn.rm)
    moved = f'{base} {"+" if insn.up else "-"} {offset}'
    # Both addresses are worked out before any register changes. The base is written before the
    # loaded values, so when it is one of them the loaded value stays (as in melonDS's
    # A_LDRD, src/ARMInterpreter_LoadStore.cpp, commit 068ef39).
    out = [f'{{ const uint32_t n = {moved};',
           f'  const uint32_t a = {"n" if insn.pre else base};']
    # (Base r15 with writeback is unpredictable: the write is left out)
    keep = f' ARM_R({insn.rn}) = n;' if insn.writeback and insn.rn != 15 else ''
    if insn.op == 'LDRD':
        out.append('  const uint32_t lo = ARM_LD32(a, 0); const uint32_t hi = ARM_LD32(a + 4u, 1);')
        out.append(f' {keep} ARM_R({insn.rd}) = lo; ARM_R({insn.rd + 1}) = hi; }}')
    else:
        out.append(f'  const uint32_t lo = {r(insn.rd)}, hi = {r(insn.rd + 1)};')
        out.append(f' {keep} ARM_ST32(a, lo, 0); ARM_ST32(a + 4u, hi, 1); }}')
    return out


def main():
    ap = argparse.ArgumentParser(description='What an ARMv5TE instruction is, and the C it becomes.')
    ap.add_argument('words', nargs='+', help='instructions in hex')
    ap.add_argument('--thumb', action='store_true', help='Thumb halfwords instead of ARM words')
    ap.add_argument('--pc', default='02000000', help='the first one\'s address in hex (default 02000000)')
    args = ap.parse_args()
    pc = int(args.pc, 16)
    for text in args.words:
        insn = decode_v5te(int(text, 16), args.thumb)
        if insn is None:
            print(f'{pc:08x} {text}: not one of ARMv5TE\'s additions')
        else:
            print(f'{pc:08x} {text}: {insn.op}' + ('' if insn.regular else ' (unpredictable form)'))
            for line in emit(insn, pc):
                print('    ' + line)
        pc += 2 if args.thumb else 4


if __name__ == '__main__':
    main()
