#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The Nintendo 64's main processor, the VR4300: what it has beyond the MIPS I rows of isa.py.

Section numbers are those of NEC's "VR4300, VR4305, VR4310 User's Manual", U10504EJ7V0UM00 (August
2000). Chapter 3 lists the instructions by class, chapter 16 has each one's bits (16.7: the map of
all of them), chapter 17 the same for floating point (17.6 the map).

  VR4300                 the isa.Variant (big-endian, 64 bits, no visible load delay)
  written_by_compiler(i) whether the word could come from an assembler: fields the instruction
                         doesn't use are zero. The processor ignores them, a code finder shouldn't.

  only_64_bit(row)       whether user and supervisor mode have it only when Status allows 64 bits there (UX, SX)

What the instructions do is in vr4300_model.py, as a program that runs them, and as C in runtime/n64/vr4300_ops.h,
which n64_emit.py uses (the variant's own `emit` is None: emit.py is for the consoles that share it).

  python vr4300.py 8fbf0010 42000018 [--pc 80001000]     what the words mean
"""
import argparse
import os
import sys

if __package__ in (None, ''):
    sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    from mips import isa
else:
    from . import isa

from_isa = (isa.op, isa.special, isa.regimm, isa.cop_rs, isa.Row)
op, special, regimm, cop_rs, Row = from_isa

# two operand forms MIPS I has no use for (added to the shared list, which has no such names)
isa.FORMS.setdefault('s,imm', ('s', '', ''))        # tgei and its like
isa.FORMS.setdefault('storeif', ('st', 't', ''))    # sc, scd: t is the value, then the answer

M2, M3, C0, FP = ['MIPS2'], ['MIPS3'], ['COP0_R4000'], ['COP1']

# ---- 3.2.1, table 3-3: loads and stores of the extended set ------------------------------------
MEMORY = [
    op('ldl', 0x1A, 'loadpart', needs=M3, mem=(8, False, False)),
    op('ldr', 0x1B, 'loadpart', needs=M3, mem=(8, False, False)),
    op('lwu', 0x27, 'load', needs=M3, mem=(4, False, False)),
    op('sdl', 0x2C, 'store', needs=M3, mem=(8, False, True)),
    op('sdr', 0x2D, 'store', needs=M3, mem=(8, False, True)),
    op('ll', 0x30, 'load', needs=M2, mem=(4, True, False)),
    op('lld', 0x34, 'load', needs=M3, mem=(8, False, False)),
    op('ld', 0x37, 'load', needs=M3, mem=(8, False, False)),
    op('sc', 0x38, 'storeif', needs=M2, mem=(4, False, True)),
    op('scd', 0x3C, 'storeif', needs=M3, mem=(8, False, True)),
    op('sd', 0x3F, 'store', needs=M3, mem=(8, False, True)),
]

# ---- 3.2.2, tables 3-5, 3-7, 3-9, 3-11: 64-bit calculations --------------------------------------
WIDE = [
    op('daddi', 0x18, 't,s,imm', needs=M3, traps=True), op('daddiu', 0x19, 't,s,imm', needs=M3),
    special('dadd', 0x2C, 'd,s,t', needs=M3, traps=True), special('daddu', 0x2D, 'd,s,t', needs=M3),
    special('dsub', 0x2E, 'd,s,t', needs=M3, traps=True), special('dsubu', 0x2F, 'd,s,t', needs=M3),
    special('dsllv', 0x14, 'd,t,s', needs=M3), special('dsrlv', 0x16, 'd,t,s', needs=M3),
    special('dsrav', 0x17, 'd,t,s', needs=M3),
    special('dsll', 0x38, 'd,t,sa', needs=M3), special('dsrl', 0x3A, 'd,t,sa', needs=M3),
    special('dsra', 0x3B, 'd,t,sa', needs=M3), special('dsll32', 0x3C, 'd,t,sa', needs=M3),
    special('dsrl32', 0x3E, 'd,t,sa', needs=M3), special('dsra32', 0x3F, 'd,t,sa', needs=M3),
    special('dmult', 0x1C, 's,t', needs=M3, hilo='w'), special('dmultu', 0x1D, 's,t', needs=M3, hilo='w'),
    special('ddiv', 0x1E, 's,t', needs=M3, hilo='w'), special('ddivu', 0x1F, 's,t', needs=M3, hilo='w'),
]

# ---- 3.2.3, table 3-16: branches whose delay slot runs only when they are taken --------------------
LIKELY = [
    op('beql', 0x14, 's,t,rel', needs=M2, flow='branch', likely=True),
    op('bnel', 0x15, 's,t,rel', needs=M2, flow='branch', likely=True),
    op('blezl', 0x16, 's,rel', needs=M2, flow='branch', likely=True),
    op('bgtzl', 0x17, 's,rel', needs=M2, flow='branch', likely=True),
    regimm('bltzl', 0x02, 's,rel', needs=M2, flow='branch', likely=True),
    regimm('bgezl', 0x03, 's,rel', needs=M2, flow='branch', likely=True),
    regimm('bltzall', 0x12, 's,rel,link', needs=M2, flow='branch', likely=True),
    regimm('bgezall', 0x13, 's,rel,link', needs=M2, flow='branch', likely=True),
]

# ---- 3.2.4, tables 3-17 and 3-18: SYNC and the conditional traps -------------------------------------
SPECIAL = [special('sync', 0x0F, 'none', needs=M2)]
for _name, _funct, _rt in (('tge', 0x30, 0x08), ('tgeu', 0x31, 0x09), ('tlt', 0x32, 0x0A),
                           ('tltu', 0x33, 0x0B), ('teq', 0x34, 0x0C), ('tne', 0x36, 0x0E)):
    SPECIAL.append(special(_name, _funct, 's,t', needs=M2, traps=True))
    SPECIAL.append(regimm(_name[:3] + 'i' + _name[3:], _rt, 's,imm', needs=M2, traps=True))

# ---- 3.2.6, table 3-21; 5.4 (registers), 16.5: the system coprocessor ----------------------------
# A write to it may change what is mapped or let an interrupt in, so the console looks again after
# it (`sync`). ERET has no delay slot; its flow is a kind of its own, which only finders that know
# it accept. 11.3: bits 17..16 of CACHE say which cache; only the instruction cache's operations
# can make other code appear.
SYSTEM = [
    cop_rs('mfc0', 0, 0x00, 'mfc', needs=C0), cop_rs('dmfc0', 0, 0x01, 'mfc', needs=C0 + M3),
    cop_rs('mtc0', 0, 0x04, 'mtc', needs=C0, flow='sync'),
    cop_rs('dmtc0', 0, 0x05, 'mtc', needs=C0 + M3, flow='sync'),
    Row('tlbr', 0xFE00003F, 0x42000001, 'none', needs=C0, cop=0, flow='sync'),     # (it brings another ASID)
    Row('tlbwi', 0xFE00003F, 0x42000002, 'none', needs=C0, cop=0, flow='sync'),
    Row('tlbwr', 0xFE00003F, 0x42000006, 'none', needs=C0, cop=0, flow='sync'),
    Row('tlbp', 0xFE00003F, 0x42000008, 'none', needs=C0, cop=0),
    Row('eret', 0xFE00003F, 0x42000018, 'none', needs=C0, cop=0, flow='eret'),
    # 16.7: the group's other codes are invalid and raise nothing, but for 010000, which is a reserved instruction (no row).
    # Together these six are all codes but that one; a row above that fixes more bits comes first.
    *(Row('cop0.none', 0xFE000000 | mask, 0x42000000 | match, 'none', needs=C0, cop=0) for mask, match in (
        (0x20, 0x20), (0x30, 0x00), (0x38, 0x18), (0x3C, 0x14), (0x3E, 0x12), (0x3F, 0x11))),
    op('cache', 0x2F, 's,imm', needs=C0, cop=0),
    Row('cache', 0xFC030000, 0xBC000000, 's,imm', needs=C0, cop=0, flow='sync'),
]
COP0_NAMES = {   # 5.4 and 6.3, table 6-1
    0: 'Index', 1: 'Random', 2: 'EntryLo0', 3: 'EntryLo1', 4: 'Context', 5: 'PageMask', 6: 'Wired',
    8: 'BadVAddr', 9: 'Count', 10: 'EntryHi', 11: 'Compare', 12: 'Status', 13: 'Cause', 14: 'EPC',
    15: 'PRId', 16: 'Config', 17: 'LLAddr', 18: 'WatchLo', 19: 'WatchHi', 20: 'XContext',
    26: 'PErr', 27: 'CacheErr', 28: 'TagLo', 29: 'TagHi', 30: 'ErrorEPC'}

# ---- 3.2.5, tables 3-19 and 3-20; 17.3, 17.5: floating point -------------------------------------------
FORMATS = {'s': 0x10, 'd': 0x11, 'w': 0x14, 'l': 0x15}
CONDITIONS = ('f', 'un', 'eq', 'ueq', 'olt', 'ult', 'ole', 'ule',
              'sf', 'ngle', 'seq', 'ngl', 'lt', 'nge', 'le', 'ngt')


def fp(name, fmt, funct, **kw):
    return Row(f'{name}.{fmt}', 0xFFE0003F, 0x44000000 | FORMATS[fmt] << 21 | funct, 'cop', needs=FP,
               cop=1, **kw)


FLOAT = [
    op('lwc1', 0x31, 'copload', needs=FP, mem=(4, False, False), cop=1),
    op('ldc1', 0x35, 'copload', needs=FP + M2, mem=(8, False, False), cop=1),
    op('swc1', 0x39, 'copstore', needs=FP, mem=(4, False, True), cop=1),
    op('sdc1', 0x3D, 'copstore', needs=FP + M2, mem=(8, False, True), cop=1),
    cop_rs('mfc1', 1, 0x00, 'mfc', needs=FP), cop_rs('dmfc1', 1, 0x01, 'mfc', needs=FP + M3),
    cop_rs('cfc1', 1, 0x02, 'mfc', needs=FP), cop_rs('mtc1', 1, 0x04, 'mtc', needs=FP),
    cop_rs('dmtc1', 1, 0x05, 'mtc', needs=FP + M3), cop_rs('ctc1', 1, 0x06, 'mtc', needs=FP),
    # any other word of this group: the unimplemented operation exception (17.6)
    Row('fp.unimplemented', 0xFE000000, 0x46000000, 'cop', needs=FP, cop=1, traps=True),
]
for _n, _name in enumerate(('bc1f', 'bc1t', 'bc1fl', 'bc1tl')):
    FLOAT.append(Row(_name, 0xFFE30000, 0x45000000 | _n << 16, 'cop', needs=FP + (M2 if _n > 1 else []),
                     cop=1, flow='branch', likely=_n > 1))
for _fmt in 'sd':
    for _n, _name in enumerate(('add', 'sub', 'mul', 'div', 'sqrt', 'abs', 'mov', 'neg',
                                'round.l', 'trunc.l', 'ceil.l', 'floor.l',
                                'round.w', 'trunc.w', 'ceil.w', 'floor.w')):
        FLOAT.append(fp(_name, _fmt, _n, traps=_name != 'mov'))
    for _n, _name in enumerate(CONDITIONS):
        FLOAT.append(fp('c.' + _name, _fmt, 0x30 + _n, traps=True))
for _to, _funct, _from in (('s', 0x20, 'dwl'), ('d', 0x21, 'swl'), ('w', 0x24, 'sd'), ('l', 0x25, 'sd')):
    for _fmt in _from:
        FLOAT.append(fp('cvt.' + _to, _fmt, _funct, traps=True))

ROWS = MEMORY + WIDE + LIKELY + SPECIAL + SYSTEM + FLOAT
FEATURES = ['MIPS1', 'MIPS2', 'MIPS3', 'COP0_R4000', 'COP1']
VR4300 = isa.Variant('VR4300', FEATURES, isa.ROWS + ROWS, little=False, bits=64)


def only_64_bit(row):
    """Chapters 16 and 17: outside kernel mode with 32-bit addresses these are reserved instructions. Those that make a
    64-bit whole number are among them, those that read one (CVT.S.L, CVT.D.L) are not."""
    return 'MIPS3' in row.needs or '.l.' in row.name


# ---- what an assembler leaves zero ----------------------------------------------------------------
S, T, D, A = 31 << 21, 31 << 16, 31 << 11, 31 << 6
_UNUSED = {   # by operand form, for the forms that don't use every bit (16.1, 17.1)
    'd,s,t': A, 'd,t,sa': S, 'd,t,s': A, 't,uimm': S, 's,t': D | A, 'd': S | T | A, 's': T | D | A,
    'jr': T | D | A, 'jalr': T | A, 'mfc': 0x7FF, 'mtc': 0x7FF}


def _unused_bits(row):
    name, form = row.name, row.form
    if name in ('blez', 'bgtz', 'blezl', 'bgtzl'):
        return T
    if name in ('tge', 'tgeu', 'tlt', 'tltu', 'teq', 'tne', 'syscall', 'break'):
        return 0            # a number for the handler
    if form == 'none':
        return ~row.mask & 0x03FFFFFF
    if name.startswith('bc1'):
        return 7 << 18
    if name.startswith('c.'):
        return A
    if row.cop == 1 and form == 'cop' and name[:-2] not in ('add', 'sub', 'mul', 'div'):
        return T
    return _UNUSED.get(form, 0)


_cache = {}


def written_by_compiler(insn):
    """Whether an assembler would write this word for the instruction (see above)."""
    row = insn.row
    if row.name == 'cop0.none':     # programs ask with these codes whether an emulator is there; the others are more likely
        return 0x20 <= insn.word & 0x3F <= 0x2C     # to be data (42C80000 is the number 100.0)
    bits = _cache.get(row)
    if bits is None:
        bits = _cache[row] = _unused_bits(row)
    return not insn.word & bits and row.name != 'fp.unimplemented'


def main(argv=None):
    p = argparse.ArgumentParser(description='Says what VR4300 instruction words mean.')
    p.add_argument('words', nargs='+', help='instruction words, hexadecimal')
    p.add_argument('--pc', default='80001000', help='address of the first one, hexadecimal')
    a = p.parse_args(argv)
    pc = int(a.pc, 16)
    for n, w in enumerate(a.words):
        i = isa.decode(int(w, 16), VR4300, pc + 4 * n)
        if i is None:
            print(f'{pc + 4 * n:08x}  {w:>8}  no instruction')
            continue
        to = f' -> {i.target:08x}' if i.target is not None else ''
        odd = '' if written_by_compiler(i) else '  (unused fields not zero)'
        print(f'{i.pc:08x}  {i.word:08x}  {i.op}{to}{odd}')


if __name__ == '__main__':
    main()
