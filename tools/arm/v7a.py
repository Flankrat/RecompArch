# SPDX-License-Identifier: GPL-3.0-or-later
"""What ARMv7-A adds to ARMv6K (the PlayStation Vita's Cortex-A9): how to recognise the instructions
in ARM state and what C they become. An extension of isa.py, on the pattern of v6k.py.

  decode_v7a(word, thumb=False)    the instruction as an Insn, or None when an older version has it
  emit(insn, pc, ctx)              the C statements it becomes (when its condition holds)

Thumb-2 (thumb2.py) is mostly another spelling of ARM instructions: it rewrites them to the ARM
word and asks the same tables, so every meaning is written once. The few without an ARM spelling
(IT, CBZ, TBB, LDRD into any two registers, LDREX with an offset) are only given their C here.

Floating point: VFPv3 is VFPv2 plus 16 more doubles, constants, fixed-point and half-precision
conversions, minus short vectors. v6k.py decodes and writes what both have. NEON is in neon.py.

The C uses v6k.py's macros and the inline functions of runtime/arm/arm_v7.h.

  python tools/arm/v7a.py <hex word> ...
"""
import argparse
import os
import sys
from dataclasses import replace

if __name__ == '__main__':
    sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from arm import neon, v6k  # noqa: E402
from arm.isa import Insn, reads_pc_as  # noqa: E402
from arm.v6k import VInsn  # noqa: E402

PC = 15


def _undefined(w, cond=14):
    return Insn('UNDEF', cond=cond, word=w, ext='v7a', flow='exception', regular=False)


def _float(w, cond):
    """Everything of coprocessors 10 and 11"""
    f = dict(cond=cond, word=w, ext='v7a', double=bool(w >> 8 & 1))
    double, vd4, extra = f['double'], w >> 12 & 15, w >> 22 & 1
    vd = vd4 | extra << 4 if double else vd4 << 1 | extra
    if w & 0x0F000010 == 0x0E000010:
        moved = neon.decode_core(w, cond)
        if moved is not None:
            return moved
    if w & 0x0FB000F0 == 0x0EB00000:            # a constant
        code = w >> 12 & 0xF0 | w & 15
        sign, top, low = code >> 7, code >> 6 & 1, code & 63
        if double:
            value = sign << 63 | (0x3FC if top else 0x400) << 52 | low << 48
        else:
            value = sign << 31 | (0x7C if top else 0x80) << 23 | low << 19
        return VInsn('VCONST', vd=vd, imm=value, **f)
    if w & 0x0FBE0E50 == 0x0EB20A40:            # half precision: imm bit 0: the upper half, bit 1: to a half
        if double:
            return _undefined(w, cond)
        return VInsn('VCVT_HALF', vd=vd, vm=(w & 15) << 1 | w >> 5 & 1, imm=w >> 7 & 1 | (w >> 16 & 1) << 1, **f)
    if w & 0x0FBA0E50 == 0x0EBA0A40:            # fixed point: lsb digits behind the point, in width bits
        size = 32 if w >> 7 & 1 else 16
        digits = size - ((w & 15) << 1 | w >> 5 & 1)
        if digits < 0:
            return _undefined(w, cond)
        op = 'VCVT_TO_FIXED' if w >> 18 & 1 else 'VCVT_FROM_FIXED'
        return VInsn(op, vd=vd, lsb=digits, width=size, imm=w >> 16 & 1, **f)       # imm 1: unsigned
    insn = v6k.decode_vfp(w, cond, doubles=32)
    return insn if insn is None else replace(insn, ext='v7a')


def _hint(w):
    """PLDW and PLI (PLD is v5TE's)"""
    kind = w >> 20 & 0xFF
    if kind & 0xF7 in (0x51, 0x45) or kind & 0xF7 in (0x71, 0x65) and not w & 0x10:
        if w >> 12 & 15 == 15:
            return Insn('PRELOAD', word=w, ext='v7a')
    return None


def _decode_arm(w):
    cond = w >> 28
    if cond == 15:
        if w & 0xFFFFFF00 == 0xF57FF000 and w >> 4 & 15 in (4, 5, 6):
            return Insn('BARRIER', word=w, ext='v7a', imm=w >> 4 & 15)
        if w >> 25 & 7 == 1 or w >> 24 & 15 == 4 and not w >> 20 & 1:
            return neon.decode(w) or _undefined(w)
        return _hint(w)
    f = dict(cond=cond, word=w)
    rd, rm = w >> 12 & 15, w & 15
    kind = w >> 20 & 0xFF
    if kind in (0x30, 0x34):
        value = w >> 4 & 0xF000 | w & 0xFFF
        if kind == 0x30:
            return Insn('MOV', rd=rd, imm=value, regular=rd != PC, **f)
        return Insn('MOVT', rd=rd, imm=value, ext='v7a', regular=rd != PC, **f)
    if kind == 0x06 and w >> 4 & 15 == 9:
        rd, ra, rs = w >> 16 & 15, rd, w >> 8 & 15
        return Insn('MLS', rd=rd, ra=ra, rm=rm, rs=rs, ext='v7a', regular=PC not in (rd, ra, rm, rs), **f)
    if w & 0x0FFF0FF0 == 0x06FF0F30:
        return Insn('RBIT', rd=rd, rm=rm, ext='v7a', regular=PC not in (rd, rm), **f)
    low, top = w >> 7 & 31, w >> 16 & 31
    if w & 0x0FE00070 == 0x07C00010:
        if top < low:
            return _undefined(w, cond)
        return Insn('BFC' if rm == PC else 'BFI', rd=rd, rn=None if rm == PC else rm, lsb=low, width=top - low + 1, ext='v7a',
                    regular=rd != PC, **f)
    if w & 0x0FA00070 == 0x07A00050:
        if low + top > 31:
            return _undefined(w, cond)
        return Insn('UBFX' if w >> 22 & 1 else 'SBFX', rd=rd, rn=rm, lsb=low, width=top + 1, ext='v7a', regular=PC not in (rd, rm), **f)
    if w & 0x0C000E00 == 0x0C000A00 and not w & 0x0F000000 == 0x0F000000:
        return _float(w, cond)
    return None


def decode_v7a(word, thumb=False):
    """The instruction as an Insn, or None when it isn't one of ARMv7-A's additions. (Thumb's one-piece
    additions are thumb2.py's.)"""
    return None if thumb else _decode_arm(word)


# ----------------------------------------------------------------------------------------- C

def _emit_exclusive(i, pc):
    lines = v6k.emit(replace(i, ext='v6k', imm=None), pc)
    if not i.imm:
        return lines
    old = f'a = ARM_R({i.rn});'
    assert lines[0].count(old) == 1
    return [lines[0].replace(old, f'a = ARM_R({i.rn}) + {i.imm}u;')] + lines[1:]


def _emit_pair(i, pc, ctx):
    """LDRD, STRD as Thumb-2 has them: any two registers, a constant offset"""
    m = i.mem
    offset = i.imm if m.add else -i.imm
    if i.rn == PC:
        base = moved = ctx.address((reads_pc_as(pc, True) & ~3) + offset)
    else:
        base = f'ARM_R({i.rn})'
        moved = f'{base} {"+" if m.add else "-"} {i.imm}u' if i.imm else base
    first = moved if m.index else base
    keep = f' ARM_R({i.rn}) = n;' if m.writeback else ''
    n = f'n = {moved}, ' if m.writeback else ''
    if m.store:
        return [f'{{ const uint32_t {n}a = {first}, lo = ARM_R({i.rd}), hi = ARM_R({i.rt2}); ARM_ST32(a, lo, 0); ARM_ST32(a + 4u, hi, 1);{keep} }}']
    return [f'{{ const uint32_t {n}a = {first}, lo = ARM_LD32(a, 0), hi = ARM_LD32(a + 4u, 1);{keep} ARM_R({i.rd}) = lo; ARM_R({i.rt2}) = hi; }}']


def _emit_float(i, pc, ctx):
    op, V, dbl = i.op, 'arm::v7::', i.double
    get, put = v6k._get, v6k._set
    if op == 'VCONST':
        return [put(i.vd, dbl, f'0x{i.imm:x}{"ull" if dbl else "u"}')]
    if op == 'VCVT_HALF':
        turn = 16 * (i.imm & 1)
        if i.imm & 2:
            return [f'ARM_S({i.vd}) = (ARM_S({i.vd}) & 0x{0xFFFF0000 >> turn:x}u) | (uint32_t){V}ToHalf(ARM_S({i.vm}), ARM_FPSCR) << {turn};']
        return [f'ARM_S({i.vd}) = {V}FromHalf((uint16_t)(ARM_S({i.vm}) >> {turn}), ARM_FPSCR);']
    if op in ('VCVT_TO_FIXED', 'VCVT_FROM_FIXED'):
        name = 'ToFixed' if op == 'VCVT_TO_FIXED' else 'FromFixed'
        return [put(i.vd, dbl, f'{V}{name}({get(i.vd, dbl)}, {i.lsb}, {i.width}, {"false" if i.imm else "true"}, ARM_FPSCR)')]
    if op == 'VMSR':
        return [f'ARM_SET_FPSCR_V7(ARM_R({i.rm}));']
    if op == 'VMRS_ID':
        return [f"ARM_R({i.rd}) = 0x41033094u;   /* the Cortex-A9's */"]
    if op in ('VLDR', 'VSTR', 'VLDM', 'VSTM'):
        lines = v6k.emit(replace(i, ext='v6k'), pc)
        if i.rn == PC:      # (v6k.py takes it for ARM state and writes the address as a number)
            lines = [line.replace(f'0x{pc + 8 & ~3:08x}u', ctx.address(reads_pc_as(pc, ctx.thumb) & ~3)) for line in lines]
        return lines
    return v6k._emit_vfp(i, vectors=False)


def emit(insn, pc, ctx):
    """The C statements (a list of lines) for an instruction at address pc."""
    i, op = insn, insn.op
    d = f'ARM_R({i.rd})'
    n = f'ARM_R({i.rn})'
    if op == 'UNDEF':
        return [f'ARM_UNDEF(0x{i.word:0{i.size * 2}x}u, {ctx.address(pc)});']
    if op in ('IT', 'BARRIER', 'PRELOAD'):
        # (the guest's threads take turns on one host thread at a time, so its barriers have nothing to do)
        return []
    if op == 'MOVT':
        return [f'{d} = ({d} & 0xFFFFu) | 0x{i.imm << 16:x}u;']
    if op in ('BFI', 'BFC'):
        mask = (1 << i.width) - 1 << i.lsb
        value = f' | (({n} << {i.lsb}) & 0x{mask:x}u)' if op == 'BFI' else ''
        return [f'{d} = ({d} & 0x{~mask & 0xFFFFFFFF:x}u){value};']
    if op == 'UBFX':
        return [f'{d} = {n} >> {i.lsb} & 0x{(1 << i.width) - 1:x}u;']
    if op == 'SBFX':
        return [f'{d} = (uint32_t)((int32_t)({n} << {32 - i.lsb - i.width}) >> {32 - i.width});']
    if op == 'MLS':
        return [f'{d} = ARM_R({i.ra}) - ARM_R({i.rm}) * ARM_R({i.rs});']
    if op == 'RBIT':
        return [f'{d} = arm_rbit(ARM_R({i.rm}));']
    if op in ('CBZ', 'CBNZ'):
        return [ctx.goto(ctx.address(reads_pc_as(pc, True) + i.target), '1')]
    if op in ('TBB', 'TBH'):
        base = ctx.address(reads_pc_as(pc, True))
        start = base if i.rn == PC else n
        item = f'ARM_LD8({start} + ARM_R({i.rm}), 0)' if op == 'TBB' else f'ARM_LD16U({start} + ARM_R({i.rm}) * 2u, 0)'
        return [f'{{ const uint32_t t = {base} + 2u * {item}; {ctx.goto("t", "1")} }}']
    if op in ('LDRD', 'STRD'):
        return _emit_pair(i, pc, ctx)
    if op in ('LDREX', 'STREX'):
        return _emit_exclusive(i, pc)
    if isinstance(i, neon.NInsn):
        return neon.emit(i, pc, ctx)
    if isinstance(i, VInsn):
        return _emit_float(i, pc, ctx)
    raise ValueError(f'no C for {op}')


def main():
    from arm import isa, semantics
    ap = argparse.ArgumentParser(description='What an ARMv7-A instruction is, and the C it becomes.')
    ap.add_argument('words', nargs='+', help='instructions in hex')
    args = ap.parse_args()
    for t in args.words:
        insn = decode_v7a(int(t, 16))
        if insn is None:
            print(f"{t}: not one of ARMv7-A's additions")
            continue
        print(f'{t}: {insn.op}' + ('' if insn.regular else '  (undefined or unpredictable)'))
        for line in semantics.emit(insn, 0x100000, semantics.Context(isa.V7A)):
            print('    ' + line)


if __name__ == '__main__':
    main()
