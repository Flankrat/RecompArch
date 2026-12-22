# SPDX-License-Identifier: GPL-3.0-or-later
"""The PSP's processor (Sony Allegrex) for the MIPS recompiler: what it has beyond MIPS I.

The shared front end (tools/mips/isa.py, semantics.py, flow.py) knows MIPS I; this file adds one
processor to it, as r5900.py and gte.py add theirs (lanes\\cores-design\\shared\\MIPS.md):
  - ROWS: (name, mask, match, form, needs) for every instruction that isn't in MIPS I. A word is
    looked up here FIRST: rotr and rotrv are MIPS I's srl and srlv with a bit set that MIPS I
    ignores, and the Allegrex does look at it.
  - lookup(word): the instruction's name, or None (then it is MIPS I or nothing).
  - emit(word, prefixes): its C, as a list of statements for a scope of their own.

The Allegrex is a little-endian 32-bit MIPS: MIPS II, parts of MIPS32r2, five instructions of its own
(max, min, bitrev, wsbw, and mfic / mtic for switching interrupts), a float unit for single precision
only and the vector unit (vfpu.py). It has no load delay: a load's result is there for the next
instruction. How oddly encoded words decode was checked on a PSP by PPSSPP's authors
(Core/MIPS/MIPSCodeUtils.h AllegrexBitOp, docs/cpu-equivalence.md item 1; commit 161d8cf).

Instructions without C of their own yet (the float unit, ll / sc, cache, interrupts) become
MIPS_INTERP(word): the base emulator's interpreter does that one instruction, and the count of those
(interpreted_only) shows what is left to write.
"""
from . import vfpu

_OP = 0xFC000000
_SPECIAL = 0xFC00003F       # opcode and function


def _rows():
    rows = [
        # MIPS II
        ('beql', _OP, 0x14 << 26, 'branch_likely', 'MIPS2'), ('bnel', _OP, 0x15 << 26, 'branch_likely', 'MIPS2'),
        ('blezl', _OP, 0x16 << 26, 'branch_likely', 'MIPS2'), ('bgtzl', _OP, 0x17 << 26, 'branch_likely', 'MIPS2'),
        ('bltzl', 0xFC1F0000, 0x04020000, 'branch_likely', 'MIPS2'), ('bgezl', 0xFC1F0000, 0x04030000, 'branch_likely', 'MIPS2'),
        ('bltzall', 0xFC1F0000, 0x04120000, 'branch_likely', 'MIPS2'), ('bgezall', 0xFC1F0000, 0x04130000, 'branch_likely', 'MIPS2'),
        ('ll', _OP, 0x30 << 26, 'load', 'MIPS2'), ('sc', _OP, 0x38 << 26, 'store', 'MIPS2'),
        ('sync', _SPECIAL, 0x0F, 'none', 'MIPS2'), ('cache', _OP, 0x2F << 26, 'cache', 'MIPS2'),
        # parts of MIPS32
        ('movz', _SPECIAL, 0x0A, 'rd_rs_rt', 'MIPS32'), ('movn', _SPECIAL, 0x0B, 'rd_rs_rt', 'MIPS32'),
        ('clz', _SPECIAL, 0x16, 'rd_rs', 'MIPS32'), ('clo', _SPECIAL, 0x17, 'rd_rs', 'MIPS32'),
        ('madd', _SPECIAL, 0x1C, 'hilo_rs_rt', 'MIPS32'), ('maddu', _SPECIAL, 0x1D, 'hilo_rs_rt', 'MIPS32'),
        ('msub', _SPECIAL, 0x2E, 'hilo_rs_rt', 'MIPS32'), ('msubu', _SPECIAL, 0x2F, 'hilo_rs_rt', 'MIPS32'),
        # only the lowest bit of the field MIPS I leaves unused counts
        ('rotr', _SPECIAL | 0x00200000, 0x00200002, 'rd_rt_sa', 'MIPS32'), ('rotrv', _SPECIAL | 0x40, 0x46, 'rd_rt_rs', 'MIPS32'),
        ('ext', _SPECIAL, 0x7C000000, 'field', 'MIPS32'), ('ins', _SPECIAL, 0x7C000004, 'field', 'MIPS32'),
        ('nop3', _SPECIAL, 0x7C000018, 'none', 'ALLEGREX'),      # does nothing, whatever else is in the word
        ('wsbh', _SPECIAL | 0x440, 0x7C000020, 'rd_rt', 'MIPS32'), ('wsbw', _SPECIAL | 0x440, 0x7C000060, 'rd_rt', 'ALLEGREX'),
        ('seb', _SPECIAL | 0x700, 0x7C000420, 'rd_rt', 'MIPS32'), ('seh', _SPECIAL | 0x700, 0x7C000620, 'rd_rt', 'MIPS32'),
        ('bitrev', _SPECIAL | 0x500, 0x7C000520, 'rd_rt', 'ALLEGREX'),
        # Sony's own
        ('max', _SPECIAL, 0x2C, 'rd_rs_rt', 'ALLEGREX'), ('min', _SPECIAL, 0x2D, 'rd_rs_rt', 'ALLEGREX'),
        ('halt', _SPECIAL, 0x70000000, 'trap', 'ALLEGREX'),
        ('mfic', _SPECIAL, 0x70000024, 'rt', 'ALLEGREX'), ('mtic', _SPECIAL, 0x70000026, 'rt', 'ALLEGREX'),
        # the float unit: single precision only
        ('lwc1', _OP, 0x31 << 26, 'load', 'FPU_S'), ('swc1', _OP, 0x39 << 26, 'store', 'FPU_S'),
        ('mfc1', 0xFFE00000, 0x44000000, 'rt_fs', 'FPU_S'), ('cfc1', 0xFFE00000, 0x44400000, 'rt_fs', 'FPU_S'),
        ('mtc1', 0xFFE00000, 0x44800000, 'rt_fs', 'FPU_S'), ('ctc1', 0xFFE00000, 0x44C00000, 'rt_fs', 'FPU_S'),
        ('bc1f', 0xFFFF0000, 0x45000000, 'branch', 'FPU_S'), ('bc1t', 0xFFFF0000, 0x45010000, 'branch', 'FPU_S'),
        ('bc1fl', 0xFFFF0000, 0x45020000, 'branch_likely', 'FPU_S'), ('bc1tl', 0xFFFF0000, 0x45030000, 'branch_likely', 'FPU_S'),
        ('cvt.s.w', 0xFFE0003F, 0x46800020, 'fd_fs', 'FPU_S'),
    ]
    for i, name in enumerate(('add.s', 'sub.s', 'mul.s', 'div.s')):
        rows.append((name, 0xFFE0003F, 0x46000000 | i, 'fd_fs_ft', 'FPU_S'))
    for i, name in ((4, 'sqrt.s'), (5, 'abs.s'), (6, 'mov.s'), (7, 'neg.s'), (12, 'round.w.s'), (13, 'trunc.w.s'),
                    (14, 'ceil.w.s'), (15, 'floor.w.s'), (36, 'cvt.w.s')):
        rows.append((name, 0xFFE0003F, 0x46000000 | i, 'fd_fs', 'FPU_S'))
    for i, cond in enumerate(('f', 'un', 'eq', 'ueq', 'olt', 'ult', 'ole', 'ule', 'sf', 'ngle', 'seq', 'ngl', 'lt', 'nge', 'le', 'ngt')):
        rows.append((f'c.{cond}.s', 0xFFE0003F, 0x46000030 | i, 'fs_ft', 'FPU_S'))
    return tuple(rows) + tuple(row + ('VFPU',) for row in vfpu.ROWS)


ROWS = _rows()
_BY_TOP = {}
for _row in ROWS:
    _BY_TOP.setdefault(_row[2] >> 26, []).append(_row)
_VECTOR = {row[0] for row in vfpu.ROWS}


def lookup(word):
    """The name of an instruction the Allegrex has beyond MIPS I, or None."""
    for name, mask, match, _form, _needs in _BY_TOP.get(word >> 26, ()):
        if word & mask == match:
            return name
    return None


def is_branch(name):
    return name.startswith(('b', 'bv')) and name != 'bitrev'


# Names emit() hands to the interpreter: everything known that has no C yet
_NOTHING = {'sync', 'nop3'}
_WRITTEN = {'movz', 'movn', 'clz', 'clo', 'madd', 'maddu', 'msub', 'msubu', 'rotr', 'rotrv', 'ext', 'ins', 'wsbh', 'wsbw', 'seb', 'seh',
            'bitrev', 'max', 'min'} | _NOTHING


def interpreted_only():
    """The instructions (branches aside: those are the shared front end's) that still go to the interpreter."""
    return sorted(row[0] for row in ROWS if row[0] not in _WRITTEN and row[0] not in _VECTOR and not is_branch(row[0]))


def emit(word, prefixes):
    """C statements for one instruction of ROWS that isn't a branch. prefixes: the block's vfpu.Prefixes."""
    name = lookup(word)
    if name is None or is_branch(name):
        raise ValueError(f'{word:08X} is not an Allegrex instruction this can write')
    if name in _VECTOR:
        return vfpu.emit(word, prefixes)
    if name in _NOTHING:
        return []
    if name not in _WRITTEN:
        return [f'MIPS_INTERP({vfpu.hexu(word)});']
    rs, rt, rd, sa = (word >> 21) & 31, (word >> 16) & 31, (word >> 11) & 31, (word >> 6) & 31

    def r(n):
        return f'R32({n})' if n else '0u'

    if name in ('madd', 'maddu', 'msub', 'msubu'):
        sign = '+' if name.startswith('madd') else '-'
        return [f'const uint64_t sum = ((uint64_t)MIPS_HI << 32 | MIPS_LO) {sign} al_mul({r(rs)}, {r(rt)}, {int(not name.endswith("u"))});',
                'MIPS_LO = (uint32_t)sum;', 'MIPS_HI = (uint32_t)(sum >> 32);']
    if name in ('ext', 'ins'):      # the size field: bits - 1 for ext, the last bit's number for ins
        if rt == 0:
            return []
        if name == 'ext':
            return [f'W32({rt}, {r(rs)} >> {sa} & {vfpu.hexu(0xFFFFFFFF >> (31 - rd))});']
        field = (0xFFFFFFFF >> (31 - rd)) >> sa
        return [f'W32({rt}, ({r(rt)} & {vfpu.hexu(~(field << sa))}) | ({r(rs)} & {vfpu.hexu(field)}) << {sa});']
    if rd == 0:
        return []
    if name in ('movz', 'movn'):
        return [f'if ({r(rt)} {"==" if name == "movz" else "!="} 0u) W32({rd}, {r(rs)});']
    if name in ('max', 'min'):
        a, b = f'(int32_t){r(rs)}', f'(int32_t){r(rt)}'
        return [f'W32({rd}, {a} {">" if name == "max" else "<"} {b} ? {r(rs)} : {r(rt)});']
    return [f'W32({rd}, ' + {
        'clz': f'al_clz({r(rs)})', 'clo': f'al_clz(~{r(rs)})',
        'rotr': f'al_rotr({r(rt)}, {sa})', 'rotrv': f'al_rotr({r(rt)}, {r(rs)})',
        'wsbh': f'al_wsbh({r(rt)})', 'wsbw': f'al_wsbw({r(rt)})', 'bitrev': f'al_bitrev({r(rt)})',
        'seb': f'(uint32_t)(int32_t)(int8_t){r(rt)}', 'seh': f'(uint32_t)(int32_t)(int16_t){r(rt)}'}[name] + ');']
