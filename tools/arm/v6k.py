# SPDX-License-Identifier: GPL-3.0-or-later
"""What ARMv6K and the VFPv2 floating-point unit add to ARMv5TE (the ARM11): how to recognise the
instructions and what C they become. An extension of isa.py, on the pattern of v5te.py.

  decode_v6k(word, thumb=False)    the instruction as an Insn, or None when an older version has it
  emit(insn, pc)                   the C statements it becomes (when its condition holds)

The arithmetic is in runtime/arm/arm_v6_media.h, arm_vfp.h (exact, in whole numbers) and
arm_vfp_host.h (the PC's own floating point where it gives the same bits). Besides semantics.py's
macros the C uses:

  ARM_Q  ARM_GE                       the sticky overflow flag and the four byte-lane flags, as variables
  ARM_S(n)  ARM_D(n)  ARM_SET_D(n, v) floating-point registers as bit patterns
  ARM_FPSCR  ARM_SET_FPSCR(v)         the second also sets the host's rounding
  ARM_VFP_VECTOR(word)                a floating-point instruction while FPSCR asks for short vectors
  ARM_EXCL_MARK(address, bytes)  ARM_EXCL_TAKE(address, bytes)  ARM_EXCL_CLEAR()
                                      LDREX's reservation; TAKE: is it still mine? (and it is gone)
  ARM_HINT(n)                         1 yield, 2 wait for an event, 3 for an interrupt, 4 send an event
  ARM_CP15_READ(key)  ARM_CP15_WRITE(key, v)     key: CRn << 8 | CRm << 4 | opc2

  python tools/arm/v6k.py [--thumb] <hex word> ...
"""
import argparse
import os
import sys
from dataclasses import dataclass
from typing import Optional

if __name__ == '__main__':
    sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from arm.isa import CONDITIONS, Insn, Mem  # noqa: E402

PC = 15


@dataclass(frozen=True)
class VInsn(Insn):
    """A floating-point instruction: rd, rn... stay the ARM registers it touches; its own are here.
    A single is s0-s31, a double d0-d15 (d1 is s2 and s3)."""
    vd: Optional[int] = None
    vn: Optional[int] = None
    vm: Optional[int] = None
    double: bool = False


def _f(word, low, width):
    return word >> low & ((1 << width) - 1)


def _undefined(w, cond=14, size=4):
    return Insn('UNDEF', size=size, cond=cond, word=w, ext='v6k', flow='exception', regular=False)


# ------------------------------------------------------------------------------------- media

_PARALLEL = {1: 's', 2: 'q', 3: 'sh', 5: 'u', 6: 'uq', 7: 'uh'}
_LANES = {0: 'add16', 1: 'addsubx', 2: 'subaddx', 3: 'sub16', 4: 'add8', 7: 'sub8'}
_EXTEND = {0x8: 'SXTB16', 0xA: 'SXTB', 0xB: 'SXTH', 0xC: 'UXTB16', 0xE: 'UXTB', 0xF: 'UXTH'}


def _media(w, cond):
    kind, op2 = _f(w, 20, 5), _f(w, 5, 3)
    rn, rd, rs, rm = _f(w, 16, 4), _f(w, 12, 4), _f(w, 8, 4), _f(w, 0, 4)
    f = dict(cond=cond, word=w, ext='v6k')
    ok = PC not in (rd, rm)
    if kind < 8:
        if kind & 3 == 0 or op2 in (5, 6) or rs != 15 or rd == PC:
            return _undefined(w, cond)
        return Insn('PARALLEL', rd=rd, rn=rn, rm=rm, imm=(kind & 7) << 4 | op2, regular=ok and rn != PC, **f)
    if kind < 16:
        if rd == PC:
            return _undefined(w, cond)
        amount, right = _f(w, 7, 5), w >> 6 & 1
        shift = ('asr', amount or 32) if right else ('lsl', amount) if amount else None
        if kind == 8 and not op2 & 1:
            return Insn('PKHTB' if right else 'PKHBT', rd=rd, rn=rn, rm=rm, shift=shift, regular=ok and rn != PC, **f)
        if kind & 2 and not op2 & 1:
            return Insn('USAT' if kind & 4 else 'SSAT', rd=rd, rm=rm, shift=shift, imm=_f(w, 16, 5) + (0 if kind & 4 else 1), regular=ok, **f)
        if op2 == 3:
            if _f(w, 8, 2) or kind not in _EXTEND:
                return _undefined(w, cond)
            return Insn(_EXTEND[kind], rd=rd, rn=None if rn == PC else rn, rm=rm, imm=_f(w, 10, 2) * 8, regular=ok, **f)
        if rs != 15:
            return _undefined(w, cond)
        if (kind, op2) == (8, 5):
            return Insn('SEL', rd=rd, rn=rn, rm=rm, regular=ok and rn != PC, **f)
        if op2 == 1 and kind in (0xA, 0xE):
            return Insn('SSAT16' if kind == 0xA else 'USAT16', rd=rd, rm=rm, imm=rn + (1 if kind == 0xA else 0), regular=ok, **f)
        op = {(0xB, 1): 'REV', (0xB, 5): 'REV16', (0xF, 5): 'REVSH'}.get((kind, op2))
        if op and rn == 15:
            return Insn(op, rd=rd, rm=rm, regular=ok, **f)
        return _undefined(w, cond)
    # multiplies: the result in bits 19-16, the accumulator in 15-12
    to, add = rn, rd
    if to == PC:
        return _undefined(w, cond)
    ok = PC not in (rm, rs)
    g = dict(rm=rm, rs=rs, imm=op2, regular=ok, **f)
    if kind == 0x10 and op2 < 4:
        return Insn('DUALMUL', rd=to, ra=None if add == PC else add, **g)
    if kind == 0x14 and op2 < 4 and add != PC:
        return Insn('DUALMULL', rd=add, rt2=to, **{**g, 'regular': ok and to != add})
    if kind == 0x15 and (op2 < 2 or op2 > 5 and add != PC):
        return Insn('TOPMUL', rd=to, ra=None if add == PC else add, **g)
    if kind == 0x18 and op2 == 0:
        return Insn('USAD8', rd=to, ra=None if add == PC else add, **g)
    return _undefined(w, cond)


def _exclusive(w, cond):
    kind, rn, rd, rt, load = _f(w, 21, 2), _f(w, 16, 4), _f(w, 12, 4), _f(w, 0, 4), w >> 20 & 1
    size = (4, 8, 1, 2)[kind]
    if rn == PC or rd == PC or _f(w, 8, 4) != 15:
        return _undefined(w, cond)
    f = dict(cond=cond, word=w, ext='v6k', rn=rn, mem=Mem(size, store=not load, exclusive=True))
    if load:
        if rt != 15 or kind == 1 and (rd & 1 or rd == 14):
            return _undefined(w, cond)
        return Insn('LDREX', rd=rd, rt2=rd + 1 if kind == 1 else None, **f)
    if rt == PC or rd in (rn, rt) or kind == 1 and (rt & 1 or rt == 14 or rd == rt + 1):
        return _undefined(w, cond)
    return Insn('STREX', rd=rd, rm=rt, rt2=rt + 1 if kind == 1 else None, **f)


# --------------------------------------------------------------------------------------- VFP

_ARITH = ('VMLA', 'VMLS', 'VNMLS', 'VNMLA', 'VMUL', 'VNMUL', 'VADD', 'VSUB', 'VDIV')


def _vfp_data(w, cond, doubles=16):
    double = bool(w >> 8 & 1)
    fd, fn, fm = _f(w, 12, 4), _f(w, 16, 4), _f(w, 0, 4)
    ed, en, em = _f(w, 22, 1), _f(w, 7, 1), _f(w, 5, 1)
    f = dict(cond=cond, word=w, ext='v6k', double=double)
    number = (lambda field, extra: field | extra << 4) if double else (lambda field, extra: field << 1 | extra)
    vd, vn, vm = number(fd, ed), number(fn, en), number(fm, em)
    sd, sm = fd << 1 | ed, fm << 1 | em
    op = _f(w, 23, 1) << 3 | _f(w, 20, 2) << 1 | _f(w, 6, 1)
    if op != 15:
        if op > 8 or double and max(vd, vn, vm) >= doubles:
            return _undefined(w, cond)
        return VInsn(_ARITH[op], vd=vd, vn=vn, vm=vm, **f)
    other = fn << 1 | en
    if other < 4:
        if double and max(vd, vm) >= doubles:
            return _undefined(w, cond)
        return VInsn(('VMOV', 'VABS', 'VNEG', 'VSQRT')[other], vd=vd, vm=vm, **f)
    d_ok, m_ok = not double or vd < doubles, not double or vm < doubles
    if other in (8, 9) and d_ok and m_ok:
        return VInsn('VCMPE' if other & 1 else 'VCMP', vd=vd, vm=vm, **f)
    if other in (10, 11) and d_ok and not fm and not em:
        return VInsn('VCMPE' if other & 1 else 'VCMP', vd=vd, **f)
    if other == 15:
        if double and m_ok:
            return VInsn('VCVT_SD', vd=sd, vm=vm, **f)          # to a single
        if not double and (fd | ed << 4) < doubles:
            return VInsn('VCVT_DS', vd=fd | ed << 4, vm=sm, **f)          # to a double
    if other in (16, 17) and d_ok:
        return VInsn('VCVT_FROM_S' if other & 1 else 'VCVT_FROM_U', vd=vd, vm=sm, **f)
    if other in (24, 25, 26, 27) and m_ok:
        return VInsn('VCVT_TO_S' if other & 2 else 'VCVT_TO_U', vd=sd, vm=vm, imm=other & 1, **f)   # imm 1: towards zero
    return _undefined(w, cond)


def _vfp_memory(w, cond, doubles=16):
    before, up, extra, writeback, load = (w >> b & 1 for b in (24, 23, 22, 21, 20))
    double, rn, words = bool(w >> 8 & 1), _f(w, 16, 4), _f(w, 0, 8)
    f = dict(cond=cond, word=w, ext='v6k', double=double)
    if not before and not up and not writeback:                 # two ARM registers at once
        rt, rt2, m = _f(w, 12, 4), rn, _f(w, 0, 4) << 1 | w >> 5 & 1
        if not extra or PC in (rt, rt2) or load and rt == rt2 or w & 0xD0 != 0x10 or not double and m == 31:
            return _undefined(w, cond)
        if double:
            m = 2 * (m >> 1 | (m & 1) << 4)
            if m >= 2 * doubles:
                return _undefined(w, cond)
        if load:
            return VInsn('VMOV_TO_2', rd=rt, rt2=rt2, vm=m, **f)
        return VInsn('VMOV_FROM_2', rm=rt, rs=rt2, vd=m, **f)
    first, count = _f(w, 12, 4) << 1 | (0 if double else extra), words
    if double:
        first |= extra << 5
        if first >= 2 * doubles:
            return _undefined(w, cond)
        count &= ~1             # an odd number (FLDMX): the odd word counts only for the address
    if before and not writeback:
        return VInsn('VLDR' if load else 'VSTR', rn=rn, vd=first, imm=words * 4 if up else -words * 4,
                     mem=Mem(8 if double else 4, store=not load), **f)
    if before == up or not count or first + count > (2 * doubles if double else 32) or writeback and rn == PC:
        return _undefined(w, cond)
    return VInsn('VLDM' if load else 'VSTM', rn=rn, vd=first, imm=words * 4,
                 mem=Mem(4, store=not load, count=count, add=bool(up), index=bool(before), writeback=bool(writeback)), **f)


def _vfp_transfer(w, cond, doubles=16):
    op, rt, rn, extra = _f(w, 21, 3), _f(w, 12, 4), _f(w, 16, 4), _f(w, 7, 1)
    to_arm, double = w >> 20 & 1, w >> 8 & 1
    f = dict(cond=cond, word=w, ext='v6k')
    if w & 0x6F:
        return _undefined(w, cond)
    if op == 7 and not double:
        if extra:
            return _undefined(w, cond)
        if rn == 1 and to_arm and rt == PC:
            return VInsn('VMRS_FLAGS', **f)
        if rt == PC or rn != 1 and not (rn == 0 and to_arm):
            return _undefined(w, cond)
        if rn == 0:
            return VInsn('VMRS_ID', rd=rt, **f)
        return VInsn('VMRS', rd=rt, **f) if to_arm else VInsn('VMSR', rm=rt, **f)
    if rt == PC or double and (op > 1 or extra and doubles == 16) or not double and op:
        return _undefined(w, cond)
    n = (rn | extra << 4) << 1 | op if double else rn << 1 | extra
    return VInsn('VMOV_TO_1', rd=rt, vm=n, **f) if to_arm else VInsn('VMOV_FROM_1', rm=rt, vd=n, **f)


def decode_vfp(w, cond, doubles=16):
    """An instruction of coprocessors 10 and 11. doubles: how many double registers there are (VFPv3 may have 32)"""
    top = _f(w, 25, 3)
    if top == 6:
        return _vfp_memory(w, cond, doubles)
    if top == 7 and not w >> 24 & 1:
        return _vfp_transfer(w, cond, doubles) if w & 0x10 else _vfp_data(w, cond, doubles)
    return None


# -------------------------------------------------------------------------------- everything

def _decode_arm(w):
    cond = w >> 28
    if cond == 15:
        if w == 0xF57FF01F:
            return Insn('CLREX', word=w, ext='v6k')
        if w & 0xFFF1FE20 == 0xF1000000:
            return Insn('CPS', word=w, ext='v6k')
        if w in (0xF1010000, 0xF1010200):
            return Insn('SETEND', word=w, imm=w >> 9 & 1, ext='v6k', regular=not w >> 9 & 1)
        return None
    top = _f(w, 25, 3)
    if top == 0:
        if w & 0x0F8000F0 == 0x01800090:
            return _exclusive(w, cond)
        if w & 0x0FF000F0 == 0x00400090:
            hi, lo, rs, rm = _f(w, 16, 4), _f(w, 12, 4), _f(w, 8, 4), _f(w, 0, 4)
            if PC in (hi, lo, rs, rm) or hi == lo:
                return _undefined(w, cond)
            return Insn('UMAAL', cond=cond, word=w, ext='v6k', rd=lo, rt2=hi, rm=rm, rs=rs)
        return None
    if top == 1:
        if w & 0x0FFFFF00 == 0x0320F000:
            return Insn('HINT', cond=cond, word=w, ext='v6k', imm=w & 0xFF, regular=w & 0xFF < 5)
        return None
    if top == 3:
        return _media(w, cond) if w & 0x10 else None
    if top == 6:
        return decode_vfp(w, cond) if w & 0xE00 == 0xA00 else None
    if top == 7 and not w >> 24 & 1:
        if w & 0xE00 == 0xA00:
            return decode_vfp(w, cond)
        if w & 0xF10 == 0xF10:
            opc1, crn, rt, opc2, crm, read = _f(w, 21, 3), _f(w, 16, 4), _f(w, 12, 4), _f(w, 5, 3), _f(w, 0, 4), w >> 20 & 1
            key = crn << 8 | crm << 4 | opc2
            f = dict(cond=cond, word=w, ext='v6k', imm=key)
            if opc1 or rt == PC:
                return _undefined(w, cond)
            if read and key in (0xD02, 0xD03):
                return Insn('MRC15', rd=rt, **f)
            if not read and key in (0xD02, 0x7A4, 0x7A5, 0x754):     # its own word; the barriers
                return Insn('MCR15', rm=rt, **f)
            return _undefined(w, cond)
    return None


_THUMB = {0xB200: 'SXTH', 0xB240: 'SXTB', 0xB280: 'UXTH', 0xB2C0: 'UXTB', 0xBA00: 'REV', 0xBA40: 'REV16', 0xBAC0: 'REVSH'}


def _decode_thumb(h):
    op = _THUMB.get(h & 0xFFC0)
    f = dict(size=2, word=h, ext='v6k')
    if op:
        return Insn(op, rd=h & 7, rm=h >> 3 & 7, imm=0 if 'XT' in op else None, **f)
    if h in (0xB650, 0xB658):
        return Insn('SETEND', imm=h >> 3 & 1, regular=h == 0xB650, **f)
    if h & 0xFFE8 == 0xB660:
        return Insn('CPS', **f)
    return None


def decode_v6k(word, thumb=False):
    """The instruction as an Insn, or None when it isn't one of ARMv6K's additions."""
    return _decode_thumb(word) if thumb else _decode_arm(word)


def _shifted(insn):
    v = f'ARM_R({insn.rm})'
    if not insn.shift:
        return v
    kind, amount = insn.shift
    return f'{v} << {amount}' if kind == 'lsl' else f'(uint32_t)((int32_t){v} >> {min(amount, 31)})'


def _emit_media(i):
    M = 'arm::media::'
    d, m = f'ARM_R({i.rd})', f'ARM_R({i.rm})' if i.rm is not None else None
    n = f'ARM_R({i.rn})' if i.rn is not None else None
    op = i.op
    if op == 'PARALLEL':
        return f'{d} = {M}ParallelAddSub((arm::media::Parallel){i.imm >> 4}, (arm::media::Lanes){i.imm & 7}, {n}, {m}, ARM_GE);'
    if op == 'PKHBT':
        return f'{d} = ({n} & 0xFFFFu) | ({_shifted(i)} & 0xFFFF0000u);' if not i.shift else f'{d} = ({n} & 0xFFFFu) | (({_shifted(i)}) & 0xFFFF0000u);'
    if op == 'PKHTB':
        return f'{d} = ({n} & 0xFFFF0000u) | ({_shifted(i)} & 0xFFFFu);'
    if op in ('SSAT', 'USAT'):
        return f'{d} = {M}{op.capitalize()}({_shifted(i)}, {i.imm}, ARM_Q);'
    if op in ('SSAT16', 'USAT16'):
        return f'{d} = {M}{op.capitalize()}({m}, {i.imm}, ARM_Q);'
    if op == 'SEL':
        return f'{d} = {M}Select({n}, {m}, ARM_GE);'
    if op in ('REV', 'REV16', 'REVSH'):
        return f'{d} = {M}{op.capitalize()}({m});'
    v = f'{M}RotateRight({m}, {i.imm})' if i.imm else m
    if op in ('SXTB16', 'UXTB16'):
        wide = f'{M}{op.capitalize()}({v})'
        return f'{d} = {M}AddHalves({n}, {wide});' if n else f'{d} = {wide};'
    wide = {'SXTB': f'{M}Sxtb({v})', 'SXTH': f'{M}Sxth({v})', 'UXTB': f'({v} & 0xFFu)', 'UXTH': f'({v} & 0xFFFFu)'}[op]
    return f'{d} = {n} + {wide};' if n else f'{d} = {wide};'


def _emit_multiply(i):
    M, op2 = 'arm::media::', i.imm
    m, s, a = f'ARM_R({i.rm})', f'ARM_R({i.rs})', f'ARM_R({i.ra})' if i.ra is not None else '0u'
    b = lambda bit: 'true' if op2 & bit else 'false'
    if i.op == 'DUALMUL':
        return f'ARM_R({i.rd}) = {M}DualMultiply({m}, {s}, {a}, {b(1)}, {b(2)}, ARM_Q);'
    if i.op == 'TOPMUL':
        return f'ARM_R({i.rd}) = {M}TopMultiply({m}, {s}, {a}, {b(1)}, {b(4)});'
    if i.op == 'USAD8':
        return f'ARM_R({i.rd}) = {M}ByteDifferences({m}, {s})' + (f' + {a};' if i.ra is not None else ';')
    if i.op == 'UMAAL':
        value = f'{M}Umaal({m}, {s}, ARM_R({i.rt2}), ARM_R({i.rd}))'
    else:
        value = f'{M}DualMultiplyLong({m}, {s}, (uint64_t)ARM_R({i.rt2}) << 32 | ARM_R({i.rd}), {b(1)}, {b(2)})'
    return f'{{ const uint64_t v = {value}; ARM_R({i.rd}) = (uint32_t)v; ARM_R({i.rt2}) = (uint32_t)(v >> 32); }}'


def _emit_exclusive(i, pc):
    size, a = i.mem.size, f'const uint32_t a = ARM_R({i.rn}); '
    check = f'if (a & {size - 1}u) {{ ARM_UNDEF(0x{i.word:08x}u, 0x{pc:08x}u); }} else ' if size > 1 else ''
    if i.op == 'LDREX':
        load = {1: 'ARM_LD8(a, 0)', 2: 'ARM_LD16(a, 0)'}.get(size, 'ARM_LD32(a, 0)')
        more = f' ARM_R({i.rt2}) = ARM_LD32(a + 4u, 1);' if size == 8 else ''
        return f'{{ {a}{check}{{ ARM_EXCL_MARK(a, {size}); ARM_R({i.rd}) = {load};{more} }} }}'
    store = {1: f'ARM_ST8(a, (uint8_t)ARM_R({i.rm}), 0);', 2: f'ARM_ST16(a, (uint16_t)ARM_R({i.rm}), 0);'}.get(size, f'ARM_ST32(a, ARM_R({i.rm}), 0);')
    more = f' ARM_ST32(a + 4u, ARM_R({i.rt2}), 1);' if size == 8 else ''
    return (f'{{ {a}{check}{{ const uint32_t mine = ARM_EXCL_TAKE(a, {size}); if (mine) {{ {store}{more} }} '
            f'ARM_R({i.rd}) = mine ? 0u : 1u; }} }}')


def _get(n, double):
    return f'ARM_D({n})' if double else f'ARM_S({n})'


def _set(n, double, value):
    return f'ARM_SET_D({n}, {value});' if double else f'ARM_S({n}) = {value};'


def _emit_vfp(i, vectors=True):
    V, op, dbl = 'arm::vfp::host::', i.op, i.double
    if op in _ARITH or op in ('VMOV', 'VABS', 'VNEG', 'VSQRT'):
        d, m = _get(i.vd, dbl), _get(i.vm, dbl)
        n = _get(i.vn, dbl) if i.vn is not None else None
        product = f'{V}Mul({n}, {m}, ARM_FPSCR)'
        neg = 'arm::vfp::Neg'
        value = {'VMLA': lambda: f'{V}Add({d}, {product}, ARM_FPSCR)', 'VMLS': lambda: f'{V}Add({d}, {neg}({product}), ARM_FPSCR)',
                 'VNMLS': lambda: f'{V}Add({neg}({d}), {product}, ARM_FPSCR)', 'VNMLA': lambda: f'{V}Add({neg}({d}), {neg}({product}), ARM_FPSCR)',
                 'VMUL': lambda: product, 'VNMUL': lambda: f'{neg}({product})', 'VADD': lambda: f'{V}Add({n}, {m}, ARM_FPSCR)',
                 'VSUB': lambda: f'{V}Sub({n}, {m}, ARM_FPSCR)', 'VDIV': lambda: f'{V}Div({n}, {m}, ARM_FPSCR)', 'VMOV': lambda: m,
                 'VABS': lambda: f'arm::vfp::Abs({m})', 'VNEG': lambda: f'{neg}({m})', 'VSQRT': lambda: f'{V}Sqrt({m}, ARM_FPSCR)'}[op]()
        plain = _set(i.vd, dbl, value)
        # A destination outside the first bank makes it a vector while FPSCR's length isn't 0
        if vectors and i.vd >= (4 if dbl else 8):
            return [f'if (ARM_FPSCR & 0x70000u) {{ ARM_VFP_VECTOR(0x{i.word:08x}u); }} else {{ {plain} }}']
        return [plain]
    if op in ('VCMP', 'VCMPE'):
        m = _get(i.vm, dbl) if i.vm is not None else ('(uint64_t)0' if dbl else '0u')
        return [f'{V}Compare({_get(i.vd, dbl)}, {m}, {"true" if op == "VCMPE" else "false"}, ARM_FPSCR);']
    if op == 'VCVT_SD':
        return [f'ARM_S({i.vd}) = {V}DoubleToSingle(ARM_D({i.vm}), ARM_FPSCR);']
    if op == 'VCVT_DS':
        return [f'ARM_SET_D({i.vd}, {V}SingleToDouble(ARM_S({i.vm}), ARM_FPSCR));']
    if op in ('VCVT_FROM_S', 'VCVT_FROM_U'):
        name = f'FromInt<{"uint64_t" if dbl else "uint32_t"}>'
        return [_set(i.vd, dbl, f'{V}{name}(ARM_S({i.vm}), {"true" if op[-1] == "S" else "false"}, ARM_FPSCR)')]
    if op in ('VCVT_TO_S', 'VCVT_TO_U'):
        return [f'ARM_S({i.vd}) = {V}ToInt({_get(i.vm, dbl)}, {"true" if op[-1] == "S" else "false"}, {"true" if i.imm else "false"}, ARM_FPSCR);']
    if op == 'VMOV_TO_1':
        return [f'ARM_R({i.rd}) = ARM_S({i.vm});']
    if op == 'VMOV_FROM_1':
        return [f'ARM_S({i.vd}) = ARM_R({i.rm});']
    if op == 'VMOV_TO_2':
        return [f'ARM_R({i.rd}) = ARM_S({i.vm}); ARM_R({i.rt2}) = ARM_S({i.vm + 1});']
    if op == 'VMOV_FROM_2':
        return [f'ARM_S({i.vd}) = ARM_R({i.rm}); ARM_S({i.vd + 1}) = ARM_R({i.rs});']
    if op == 'VMRS':
        return [f'ARM_R({i.rd}) = ARM_FPSCR;']
    if op == 'VMRS_ID':
        return [f'ARM_R({i.rd}) = 0x410120B4u;   /* the MPCore\'s VFP11 */']
    if op == 'VMSR':
        return [f'ARM_SET_FPSCR(ARM_R({i.rm}));']
    if op == 'VMRS_FLAGS':
        return ['{ const uint32_t f = ARM_FPSCR; ARM_N = (uint8_t)(f >> 31); ARM_Z = (uint8_t)(f >> 30 & 1u); '
                'ARM_C = (uint8_t)(f >> 29 & 1u); ARM_V = (uint8_t)(f >> 28 & 1u); }']
    raise ValueError(f'no C for {op}')


def _emit_vfp_memory(i, pc):
    base = f'0x{pc + 8 & ~3:08x}u' if i.rn == PC else f'ARM_R({i.rn})'
    if i.op in ('VLDR', 'VSTR'):
        count, a = 2 if i.double else 1, f'{base} + {i.imm}u' if i.imm > 0 else f'{base} - {-i.imm}u' if i.imm else base
        after = ''
    else:
        count, a = i.mem.count, f'{base} - {i.imm}u' if i.mem.index else base
        after = f' ARM_R({i.rn}) = {"a" if i.mem.index else f"a + {i.imm}u"};' if i.mem.writeback else ''
    out = [f'{{ const uint32_t a = {a};{after}']
    for k in range(count):
        at = f'a + {4 * k}u' if k else 'a'
        if i.mem.store:
            out.append(f'  ARM_ST32({at}, ARM_S({i.vd + k}), {int(k > 0)});')
        else:
            out.append(f'  ARM_S({i.vd + k}) = ARM_LD32({at}, {int(k > 0)});')
    return out + ['}']


def emit(insn, pc):
    """The C statements (a list of lines) for an instruction at address pc."""
    op = insn.op
    if op == 'UNDEF':
        return [f'ARM_UNDEF(0x{insn.word:0{insn.size * 2}x}u, 0x{pc:08x}u);']
    if op in ('DUALMUL', 'DUALMULL', 'TOPMUL', 'USAD8', 'UMAAL'):
        return [_emit_multiply(insn)]
    if op in ('LDREX', 'STREX'):
        return [_emit_exclusive(insn, pc)]
    if op == 'CLREX':
        return ['ARM_EXCL_CLEAR();']
    if op == 'CPS':
        return ['/* cps: does nothing in user mode */']
    if op == 'SETEND':
        # (no program is known to ask for big-endian data; if one does, stop where it can be seen)
        return [f'ARM_UNDEF(0x{insn.word:0{insn.size * 2}x}u, 0x{pc:08x}u);' if insn.imm else '/* setend le: already so */']
    if op == 'HINT':
        return [f'ARM_HINT({insn.imm});' if 1 <= insn.imm <= 4 else '/* nop */']
    if op == 'MRC15':
        return [f'ARM_R({insn.rd}) = ARM_CP15_READ(0x{insn.imm:x});']
    if op == 'MCR15':
        return [f'ARM_CP15_WRITE(0x{insn.imm:x}, ARM_R({insn.rm}));']
    if op in ('VLDR', 'VSTR', 'VLDM', 'VSTM'):
        return _emit_vfp_memory(insn, pc)
    return _emit_vfp(insn) if isinstance(insn, VInsn) else [_emit_media(insn)]


def text(insn, address=0, thumb=False):
    """A short description for comments; not something an assembler takes."""
    cond = '' if insn.cond == 14 else CONDITIONS[insn.cond]
    parts = []
    for name in ('vd', 'vn', 'vm'):
        n = getattr(insn, name, None)
        if n is not None:
            parts.append(f'{name}={n}')
    parts += [f'r{n}' for n in (insn.rd, insn.rt2, insn.rn, insn.rm, insn.rs, insn.ra) if n is not None]
    if insn.op == 'PARALLEL':
        return f'{_PARALLEL[insn.imm >> 4]}{_LANES[insn.imm & 7]}{cond} ' + ', '.join(parts)
    if insn.imm is not None:
        parts.append(f'#{insn.imm}')
    size = ('.f64' if insn.double else '.f32') if isinstance(insn, VInsn) else ''
    return f'{insn.op.lower()}{size}{cond} ' + ', '.join(parts)


def main():
    ap = argparse.ArgumentParser(description='What an ARMv6K or VFPv2 instruction is, and the C it becomes.')
    ap.add_argument('words', nargs='+', help='instructions in hex')
    ap.add_argument('--thumb', action='store_true', help='Thumb halfwords instead of ARM words')
    args = ap.parse_args()
    for t in args.words:
        insn = decode_v6k(int(t, 16), args.thumb)
        if insn is None:
            print(f"{t}: not one of ARMv6K's additions")
            continue
        print(f'{t}: {text(insn)}' + ('' if insn.regular else '  (undefined or unpredictable)'))
        for line in emit(insn, 0x100000):
            print('    ' + line)


if __name__ == '__main__':
    main()
