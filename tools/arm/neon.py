# SPDX-License-Identifier: GPL-3.0-or-later
"""NEON, ARMv7-A's vector instructions: how to recognise them (in their ARM spelling; thumb2.py turns
Thumb's into it) and what C++ they become. Part of v7a.py, which calls these:

  decode(word)               vector arithmetic (1111 001...), loads and stores (1111 0100...)
  decode_core(word, cond)    moves between ARM registers and parts of vectors
  emit(insn, pc, ctx)        the C++ statements

There are some 200 operations times element types, all of the same few shapes, so an instruction is
kept as the C++ it becomes: `code`, a piece of text built from the functions of
runtime/arm/arm_neon_ops.h, on s (the register file) and f (FPSCR). op is a name for listings.

Written from the published ARM Architecture Reference Manual, checked against qemu-arm and LLVM.
"""
from dataclasses import dataclass
from typing import Optional

from arm.isa import Insn, Mem

PC, SP = 15, 13


@dataclass(frozen=True)
class NInsn(Insn):
    code: Optional[str] = None      # one C++ statement on s and f
    vectors: tuple = ()             # loads and stores: (byte of the register file, offset in memory) of every element
    elements: Optional[tuple] = None    # loads to all lanes: (first byte, copies) for each item


def _insn(op, w, code, **f):
    return NInsn(op, word=w, ext='v7a', code=code, **f)


def _type(size, unsigned):
    return f'{"u" if unsigned else ""}int{8 << size}_t'


class _Fields:
    """The parts most forms share"""

    def __init__(self, w):
        self.w = w
        self.u, self.q, self.size = w >> 24 & 1, w >> 6 & 1, w >> 20 & 3
        self.d = w >> 12 & 15 | (w >> 22 & 1) << 4
        self.n = w >> 16 & 15 | (w >> 7 & 1) << 4
        self.m = w & 15 | (w >> 5 & 1) << 4

    def lanes(self, size, q=None):
        return (16 if (self.q if q is None else q) else 8) >> size

    def odd(self, *registers):
        """Whether a quad register is written with an odd double's number"""
        return any(r & 1 for r in registers)


def get(t, lanes, reg):
    return f'Get<{t}, {lanes}>(s, {reg})'


def put(reg, value):
    return f'Put(s, {reg}, {value});'


# ------------------------------------------------------------------- three registers of one length

# opcode * 2 + bit 4 -> (C++ operation, how its operands are combined, sizes allowed, signedness matters)
_SAME = {0: ('HAdd', 3), 1: ('QAdd', 4), 2: ('RHAdd', 3), 4: ('HSub', 3), 5: ('QSub', 4), 6: ('Gt', 3), 7: ('Ge', 3),
         8: ('ShiftBy<false, false>', 4), 9: ('ShiftBy<false, true>', 4), 10: ('ShiftBy<true, false>', 4), 11: ('ShiftBy<true, true>', 4),
         12: ('Max', 3), 13: ('Min', 3), 14: ('Abd', 3), 15: ('Abd', 3), 20: ('Max', 3), 21: ('Min', 3)}
_LOGIC = ('And', 'Bic', 'Orr', 'Orn', 'Eor', 'BSL', 'BIT', 'BIF')
_FLOAT = {(26, 0, 0): 'FAdd', (26, 0, 1): 'FSub', (26, 1, 0): 'PAIRS FAdd', (26, 1, 1): 'FAbd', (27, 0, 0): 'PLUS FAdd', (27, 0, 1): 'PLUS FSub',
          (27, 1, 0): 'FMul', (28, 0, 0): 'FEq', (28, 1, 0): 'FGe', (28, 1, 1): 'FGt', (29, 1, 0): 'FAbsGe', (29, 1, 1): 'FAbsGt',
          (30, 0, 0): 'FMax', (30, 0, 1): 'FMin', (30, 1, 0): 'PAIRS FMax', (30, 1, 1): 'PAIRS FMin', (31, 0, 0): 'RecipStep', (31, 0, 1): 'RootStep'}


def _three_same(w):
    x = _Fields(w)
    kind, size = (w >> 8 & 15) << 1 | w >> 4 & 1, x.size
    if x.q and x.odd(x.d, x.n, x.m):
        return None

    def made(op, value):
        return _insn(op, w, put(x.d, value))

    if kind >= 26:
        op = _FLOAT.get((kind, x.u, size >> 1))
        if op is None or size & 1:
            return None
        d, n, m = (get('uint32_t', x.lanes(2), r) for r in (x.d, x.n, x.m))
        if op.startswith('PAIRS'):
            return None if x.q else made(op, f'Pairs<{op[6:]}>({n}, {m}, f)')
        if op.startswith('PLUS'):
            return made(op, f'FPlus<{op[5:]}>({d}, {n}, {m}, f)')
        return made(op, f'Each<{op}>({n}, {m}, f)')
    if kind == 3:
        op = _LOGIC[x.u << 2 | size]
        d, n, m = (get('uint32_t', x.lanes(2), r) for r in (x.d, x.n, x.m))
        if op == 'BSL':
            return made(op, f'Select({d}, {n}, {m})')
        if op == 'BIT':
            return made(op, f'Select({m}, {n}, {d})')
        if op == 'BIF':
            return made(op, f'Select({m}, {d}, {n})')
        return made(op, f'Each<{op}>({n}, {m}, f)')
    if kind in _SAME:
        op, sizes = _SAME[kind]
        if size >= sizes or kind in (20, 21) and x.q:
            return None
        t = _type(size, x.u)
        d, n, m = (get(t, x.lanes(size), r) for r in (x.d, x.n, x.m))
        if kind in (20, 21):
            return made('P' + op, f'Pairs<{op}>({n}, {m}, f)')
        if op.startswith('Shift'):              # (the value is the last operand here)
            return made(op, f'Each<{op}>({m}, {n}, f)')
        if kind == 15:
            return made('Aba', f'Plus<Abd>({d}, {n}, {m}, f)')
        return made(op, f'Each<{op}>({n}, {m}, f)')
    t = _type(size, True)
    d, n, m = (get(t, x.lanes(size), r) for r in (x.d, x.n, x.m))
    if kind == 16:
        op = 'Sub' if x.u else 'Add'
        return made(op, f'Each<{op}>({n}, {m}, f)')
    if size == 3:
        return None
    if kind == 17:
        op = 'Eq' if x.u else 'Tst'
        return made(op, f'Each<{op}>({n}, {m}, f)')
    if kind == 18:
        op = 'Minus' if x.u else 'Plus'
        return made(op, f'{op}<Mul>({d}, {n}, {m}, f)')
    if kind == 19:
        if x.u and size:
            return None
        op = 'MulP' if x.u else 'Mul'
        return made(op, f'Each<{op}>({n}, {m}, f)')
    if kind == 22 and size in (1, 2):
        t = _type(size, False)
        op = f'DMulH<{"true" if x.u else "false"}>'
        return made(op, f'Each<{op}>({get(t, x.lanes(size), x.n)}, {get(t, x.lanes(size), x.m)}, f)')
    if kind == 23 and not x.u and not x.q:
        return made('PAdd', f'Pairs<Add>({n}, {m}, f)')
    return None


# ---------------------------------------------------------------------- results of another length

def _long(w, x, op, t, size, n, m):
    """The long multiplications and their sums, for both kinds of last operand"""
    lanes = 8 >> size
    wide = _type(size + 1, t[0] == 'u')
    d = get(wide, lanes, x.d)
    if op in ('MUL', 'MLA', 'MLS'):
        product = f'Each<Mul>(Long({n}), Long({m}), f)'
        joined = {'MLA': 'Add', 'MLS': 'Sub'}
    else:
        product = f'LongDMul({n}, {m}, f)'
        joined = {'QDMLA': 'QAdd', 'QDMLS': 'QSub'}
    return _insn(op + 'L', w, put(x.d, f'Each<{joined[op]}>({d}, {product}, f)' if op in joined else product))


def _three_lengths(w):
    x = _Fields(w)
    kind, size = w >> 8 & 15, x.size
    t, wide = _type(size, x.u), _type(size + 1, x.u) if size < 3 else None
    lanes = 8 >> size
    n, m = get(t, lanes, x.n), get(t, lanes, x.m)
    if kind in (4, 6):                          # to half the length
        if x.odd(x.n, x.m):
            return None
        op = 'Sub' if kind == 6 else 'Add'
        wide = _type(size + 1, True)
        n, m = get(wide, lanes, x.n), get(wide, lanes, x.m)
        return _insn(op + 'High', w, put(x.d, f'HighHalf<{"true" if x.u else "false"}>(Each<{op}>({n}, {m}, f))'))
    if x.odd(x.d):
        return None
    if kind in (0, 2):
        op = 'Sub' if kind else 'Add'
        return _insn(op + 'Long', w, put(x.d, f'Each<{op}>(Long({n}), Long({m}), f)'))
    if kind in (1, 3):
        if x.odd(x.n):
            return None
        op = 'Sub' if kind == 3 else 'Add'
        return _insn(op + 'Wide', w, put(x.d, f'Each<{op}>({get(wide, lanes, x.n)}, Long({m}), f)'))
    if kind in (5, 7):
        apart = f'Each<Abd>(Long({n}), Long({m}), f)'
        return _insn('AbdLong', w, put(x.d, apart if kind == 7 else f'Each<Add>({get(wide, lanes, x.d)}, {apart}, f)'))
    op = {8: 'MLA', 10: 'MLS', 12: 'MUL', 9: 'QDMLA', 11: 'QDMLS', 13: 'QDMUL'}.get(kind)
    if kind == 14:
        return None if x.u or size else _insn('MulPLong', w, put(x.d, f'LongMulP({get("uint8_t", 8, x.n)}, {get("uint8_t", 8, x.m)})'))
    if op is None or op[0] == 'Q' and (x.u or not size):
        return None
    return _long(w, x, op, t, size, n, m)


def _by_element(w):
    x = _Fields(w)
    kind, size, q = w >> 8 & 15, x.size, x.u
    if not size:
        return None
    m, high = w & 15, w >> 5 & 1
    lane = (m & 7) * 4 + (high << 1 | m >> 3) if size == 1 else m * 2 + high       # counted from the start of the file
    if kind in (0, 1, 4, 5, 8, 9, 12, 13):
        if q and x.odd(x.d, x.n):
            return None
        lanes = x.lanes(size, q)
        t = _type(size, kind < 12)
        d, n, m = get(t, lanes, x.d), get(t, lanes, x.n), f'All<{t}, {lanes}>(Lane<{t}>(s, {lane}))'
        if kind & 1 and kind < 12:
            if size != 2:
                return None
            value = {1: f'FPlus<FAdd>({d}, {n}, {m}, f)', 5: f'FPlus<FSub>({d}, {n}, {m}, f)', 9: f'Each<FMul>({n}, {m}, f)'}[kind]
        elif kind < 12:
            value = {0: f'Plus<Mul>({d}, {n}, {m}, f)', 4: f'Minus<Mul>({d}, {n}, {m}, f)', 8: f'Each<Mul>({n}, {m}, f)'}[kind]
        else:
            value = f'Each<DMulH<{"true" if kind & 1 else "false"}>>({n}, {m}, f)'
        return _insn('ByElement', w, put(x.d, value))
    op = {2: 'MLA', 6: 'MLS', 10: 'MUL', 3: 'QDMLA', 7: 'QDMLS', 11: 'QDMUL'}.get(kind)
    if op is None or op[0] == 'Q' and x.u or x.odd(x.d):
        return None
    t = _type(size, x.u)
    lanes = 8 >> size
    return _long(w, x, op, t, size, get(t, lanes, x.n), f'All<{t}, {lanes}>(Lane<{t}>(s, {lane}))')


# --------------------------------------------------------------------------------------- constants

def _shift(w):
    x = _Fields(w)
    kind, field = w >> 8 & 15, w >> 16 & 63
    long = w >> 7 & 1
    size = 3 if long else 2 if field >= 32 else 1 if field >= 16 else 0
    bits = 8 << size
    right = 64 - field if long else 2 * bits - field
    left = field if long else field - bits
    t, un = _type(size, x.u), _type(size, True)
    lanes = x.lanes(size)
    if kind < 8:
        if x.q and x.odd(x.d, x.m):
            return None
        a = get(t, lanes, x.m)
        if kind < 4:
            value = f'Right<{"true" if kind & 2 else "false"}>({a}, {right})'
            if kind & 1:
                value = f'Each<Add>({get(t, lanes, x.d)}, {value}, f)'
            return _insn('ShiftRight', w, put(x.d, value))
        if kind == 4:
            return _insn('Insert', w, put(x.d, f'Insert({get(un, lanes, x.d)}, {get(un, lanes, x.m)}, {right}, false)')) if x.u else None
        if kind == 5:
            if x.u:
                return _insn('Insert', w, put(x.d, f'Insert({get(un, lanes, x.d)}, {get(un, lanes, x.m)}, {left}, true)'))
            return _insn('ShiftLeft', w, put(x.d, f'Left({get(un, lanes, x.m)}, {left})'))
        if kind == 6 and not x.u:
            return None
        source = _type(size, False) if kind == 6 else t
        return _insn('ShiftLeftSaturated', w, put(x.d, f'LeftSaturated<{un if kind == 6 else t}>({get(source, lanes, x.m)}, {left}, f)'))
    if kind >= 14:                              # floating point <-> fixed point
        if long or field < 32 or x.q and x.odd(x.d, x.m):
            return None
        way = 'To' if kind & 1 else 'From'
        return _insn(way + 'Fixed', w, put(x.d, f'{way}FixedV<{"false" if x.u else "true"}>({get("uint32_t", x.lanes(2), x.m)}, {64 - field})'))
    if long or size == 3:
        return None
    lanes = 8 >> size
    if kind in (8, 9):
        if x.odd(x.m):
            return None
        rounded = 'true' if x.q else 'false'
        signed_in = kind == 8 or not x.u
        source = _type(size + 1, not signed_in) if kind == 9 or x.u else _type(size + 1, True)
        moved = f'Right<{rounded}>({get(source, lanes, x.m)}, {right})'
        if kind == 8 and not x.u:
            return _insn('ShiftNarrow', w, put(x.d, f'Narrow<{un}>({moved})'))
        to = un if kind == 8 or x.u else _type(size, False)
        return _insn('ShiftNarrowSaturated', w, put(x.d, f'Saturated<{to}>({moved}, f)'))
    if kind == 10 and not x.q and not x.odd(x.d):
        return _insn('ShiftLong', w, put(x.d, f'Left(Long({get(t, lanes, x.m)}), {left})'))
    return None


def _constant(w):
    x = _Fields(w)
    mode, inverted = w >> 8 & 15, w >> 5 & 1
    byte = x.u << 7 | (w >> 16 & 7) << 4 | w & 15
    if x.q and x.odd(x.d):
        return None
    if mode < 8:
        v = byte << 8 * (mode >> 1)
        v |= v << 32
    elif mode < 12:
        v = (byte << 8 * (mode >> 1 & 1)) * 0x0001000100010001
    elif mode < 14:
        v = (byte << 8 | 0xFF) if mode == 12 else (byte << 16 | 0xFFFF)
        v |= v << 32
    elif mode == 14:
        v = sum(0xFF << 8 * k for k in range(8) if byte >> k & 1) if inverted else byte * 0x0101010101010101
    elif inverted:
        return None
    else:
        v = (byte >> 7) << 31 | (0x1F if byte >> 6 & 1 else 0x20) << 25 | (byte & 63) << 19
        v |= v << 32
    both = mode < 12 and mode & 1               # joined with what is there: VORR, VBIC
    if inverted and mode < 14 and not both:
        v ^= (1 << 64) - 1
    lanes = 2 if x.q else 1
    value = f'All<uint64_t, {lanes}>(0x{v:x}ull)'
    if both:
        value = f'Each<{"Bic" if inverted else "Orr"}>({get("uint64_t", lanes, x.d)}, {value}, f)'
    return _insn('Constant', w, put(x.d, value))


# ----------------------------------------------------------------------------------- two registers

def _two(w):
    x = _Fields(w)
    group, kind, size = w >> 16 & 3, w >> 7 & 15, w >> 18 & 3
    both_quads = x.q and x.odd(x.d, x.m)
    signed_t, t = _type(size, False), _type(size, True)
    lanes = x.lanes(size)

    def one(op, type_=t, n=None):
        n = n or lanes
        return _insn(op, w, put(x.d, f'Each1<{op}>({get(type_, n, x.m)}, f)'))

    if group == 0:
        if both_quads:
            return None
        if kind < 3:
            if size + kind >= 3:
                return None
            return _insn('Reverse', w, put(x.d, f'Reverse<{8 >> kind >> size}>({get(t, lanes, x.m)})'))
        if kind in (4, 5, 12, 13):
            if size == 3:
                return None
            source, wide = _type(size, kind & 1), _type(size + 1, kind & 1)
            value = f'PairsLong({get(source, lanes, x.m)})'
            if kind > 8:
                value = f'Each<Add>({get(wide, lanes // 2, x.d)}, {value}, f)'
            return _insn('PairsLong', w, put(x.d, value))
        if kind in (8, 9):
            return None if size == 3 else one(*(('Cls', signed_t) if kind == 8 else ('Clz', t)))
        if kind in (10, 11):
            return None if size else one('Cnt' if kind == 10 else 'Not')
        if kind in (14, 15):
            return None if size == 3 else one('QAbs' if kind == 14 else 'QNeg', signed_t)
        return None
    if group == 1:
        op = kind & 7
        if both_quads or size == 3 or op == 5 or kind & 8 and size != 2:
            return None
        if kind & 8:
            name = {0: 'With0<FGt, false>', 1: 'With0<FGe, false>', 2: 'With0<FEq, false>', 3: 'With0<FGe, true>', 4: 'With0<FGt, true>',
                    6: 'FAbs1', 7: 'FNeg1'}[op]
            return one(name)
        return one(('Gt0', 'Ge0', 'Eq0', 'Le0', 'Lt0', None, 'AbsI', 'NegI')[op], signed_t)
    if group == 2:
        if kind < 4:
            if both_quads or size == 3 or kind == 0 and size or kind > 1 and size == 2 and not x.q:
                return None
            if kind == 0:
                size = 3
            name = ('Swap', 'Transpose', 'Unzip', 'Zip')[kind]
            return _insn(name, w, f'{name}<{_type(size, True)}, {x.lanes(size)}>(s, {x.d}, {x.m});', regular=x.d != x.m)
        if kind in (4, 5):
            if size == 3 or x.odd(x.m):
                return None
            lanes = 8 >> size
            if kind == 4 and not x.q:
                return _insn('Narrow', w, put(x.d, f'Narrow<{t}>({get(_type(size + 1, True), lanes, x.m)})'))
            unsigned_in, unsigned_out = kind == 5 and x.q, kind == 4 or x.q
            source = get(_type(size + 1, unsigned_in), lanes, x.m)
            return _insn('NarrowSaturated', w, put(x.d, f'Saturated<{_type(size, unsigned_out)}>({source}, f)'))
        if kind == 6 and not x.q and size < 3 and not x.odd(x.d):
            return _insn('ShiftLong', w, put(x.d, f'Left(Long({get(t, 8 >> size, x.m)}), {8 << size})'))
        if kind == 12 and not x.q and size == 1 and not x.odd(x.m):
            return _insn('ToHalves', w, put(x.d, f'ToHalves({get("uint32_t", 4, x.m)}, f)'))
        if kind == 14 and not x.q and size == 1 and not x.odd(x.d):
            return _insn('FromHalves', w, put(x.d, f'FromHalves({get("uint16_t", 4, x.m)}, f)'))
        return None
    if size != 2 or both_quads or kind < 8:
        return None
    lanes = x.lanes(2)
    if kind < 12:
        return one(('RecipU', 'RootU', 'RecipF', 'RootF')[kind - 8], n=lanes)
    if kind < 14:
        return one(f'FromInt1<{"false" if kind & 1 else "true"}>', n=lanes)
    return _insn('ToInt', w, put(x.d, f'ToFixedV<{"false" if kind & 1 else "true"}>({get("uint32_t", lanes, x.m)}, 0)'))


def _data(w):
    x = _Fields(w)
    if not w >> 23 & 1:
        return _three_same(w)
    if w >> 4 & 1:
        return _constant(w) if not w & 0x380080 else _shift(w)
    if x.size < 3:
        return _by_element(w) if x.q else _three_lengths(w)
    if not x.u:                                 # VEXT
        start, lanes = w >> 8 & 15, 16 if x.q else 8
        if start >= lanes or x.q and x.odd(x.d, x.n, x.m):
            return None
        return _insn('Extract', w, put(x.d, f'Extract({get("uint8_t", lanes, x.n)}, {get("uint8_t", lanes, x.m)}, {start})'))
    if not w >> 11 & 1:
        return _two(w)
    if not w >> 10 & 1:                         # VTBL, VTBX
        count = (w >> 8 & 3) + 1
        if x.n + count > 32:
            return None
        return _insn('Table', w, f'Table(s, {x.d}, {x.n}, {count}, {x.m}, {"true" if x.q else "false"});')
    if w >> 7 & 31 == 24 and w >> 16 & 7:       # VDUP from an element
        which = w >> 16 & 15
        size = 0 if which & 1 else 1 if which & 2 else 2
        if x.q and x.odd(x.d):
            return None
        t = _type(size, True)
        lane = x.m * (8 >> size) + (which >> size + 1)
        return _insn('Dup', w, put(x.d, f'All<{t}, {x.lanes(size)}>(Lane<{t}>(s, {lane}))'))
    return None


# -------------------------------------------------------------------------------- loads and stores

def _memory(w):
    """VLD1-4, VST1-4: which byte of the registers each element is and where it lies in memory"""
    x = _Fields(w)
    rn, rm, load = w >> 16 & 15, w & 15, w >> 21 & 1
    kind = w >> 8 & 15
    if rn == PC:
        return None
    size, copies = 0, None
    if not w >> 23 & 1:                         # whole registers
        shape = {7: (1, 1, 1), 10: (1, 2, 1), 6: (1, 3, 1), 2: (1, 4, 1), 8: (2, 1, 1), 9: (2, 1, 2), 3: (2, 2, 2), 4: (3, 1, 1), 5: (3, 1, 2),
                 0: (4, 1, 1), 1: (4, 1, 2)}.get(kind)
        if shape is None:
            return None
        items, sets, apart = shape
        size, align = w >> 6 & 3, w >> 4 & 3
        if items > 1 and size == 3 or kind in (7, 6) and align & 2 or kind == 10 and align == 3 or kind in (8, 9) and align == 3 \
                or items == 3 and align & 2:
            return None
        if items == 1:
            apart = 0
        elif kind == 3:
            pass
        last = x.d + (sets - 1 if items == 1 else (items - 1) * apart + (sets - 1 if kind == 3 else 0))
        if last > 31:
            return None
        lanes, places, offset = 8 >> size, [], 0
        for k in range(sets):
            for e in range(lanes):
                for i in range(items):
                    places.append((8 * (x.d + k + i * apart) + (e << size), offset))
                    offset += 1 << size
        total = offset
        aligned = {0: 0, 1: 8, 2: 16, 3: 32}[align]
    else:
        size, items = kind >> 2, (kind & 3) + 1
        if size == 3:                           # to all lanes
            if not load:
                return None
            size, twice, a = w >> 6 & 3, w >> 5 & 1, w >> 4 & 1
            real = 2 if size == 3 else size
            if size == 3 and (items != 4 or not a) or items == 1 and not size and a or items == 3 and a:
                return None
            apart = twice + 1 if items > 1 else 1
            last = x.d + ((items - 1) * apart if items > 1 else twice)
            if last > 31:
                return None
            places = [(8 * (x.d + i * apart), i << real) for i in range(items)]
            copies = (16 if items == 1 and twice else 8) >> real
            aligned = 0 if not a else {1: 1 << real, 2: 2 << real, 4: 16 if size == 3 else min(4 << real, 8)}[items]
            size, total = real, items << real
        else:                                   # one lane
            field = w >> 4 & 15
            lane = field >> size + 1
            apart = 1 if not size or not field >> size & 1 else 2
            low = field & (1 << size) - 1 if size else 0
            if size == 0:
                low, apart, lane = field & 1, 1, field >> 1
            elif size == 1:
                low = field & 1
            else:
                low = field & 3
            if items == 1:
                if size == 0 and low or size and field >> size & 1 or size == 2 and low not in (0, 3):
                    return None
                aligned = (1 << size) if low else 0
            elif items == 2:
                if size == 2 and low & 2:
                    return None
                aligned = (2 << size) if low else 0
            elif items == 3:
                if low:
                    return None
                aligned = 0
            else:
                if size == 2 and low == 3:
                    return None
                aligned = 0 if not low else (4 << size) if size < 2 else 4 << low
            if x.d + (items - 1) * apart > 31:
                return None
            places = [(8 * (x.d + i * apart) + (lane << size), i << size) for i in range(items)]
            total = items << size
    moved = {} if rm == PC else {'imm': total} if rm == SP else {'rm': rm}
    return NInsn(f'{"VLD" if load else "VST"}{items}', word=w, ext='v7a', rn=rn, vectors=tuple(places),
                 elements=None if copies is None else (copies,), width=size, lsb=aligned, **moved,
                 mem=Mem(1 << size, store=not load, count=0, index=False, writeback=rm != PC))


def decode(w):
    """A word 1111 001x or 1111 0100 ...0 -> its NInsn, or None"""
    return _data(w) if w >> 25 & 7 == 1 else _memory(w)


def decode_core(w, cond):
    """Between ARM registers and parts of vectors: what VFP alone doesn't have, else None"""
    if w >> 8 & 15 != 11:
        return None
    rt, d = w >> 12 & 15, w >> 16 & 15 | (w >> 7 & 1) << 4
    f = dict(word=w, cond=cond, ext='v7a', regular=rt != PC)
    if w & 0x0F90005F == 0x0E800010:            # VDUP from a register
        quad, size = w >> 21 & 1, {0: 2, 1: 1, 2: 0}.get(w >> 21 & 2 | w >> 5 & 1)
        if size is None or quad and d & 1:
            return None
        t = _type(size, True)
        return NInsn('Dup', rm=rt, code=put(d, f'All<{t}, {(16 if quad else 8) >> size}>(({t})ARM_R({rt}))'), **f)
    op = (w >> 21 & 3) << 2 | w >> 5 & 3
    if w & 0xF or not (op & 8 or op & 1):       # (32-bit parts are VFP's)
        return None
    size, lane = (0, d * 8 + (op & 7)) if op & 8 else (1, d * 4 + (op >> 1 & 3))
    if w >> 20 & 1:
        t = _type(size, w >> 23 & 1)
        cast = '' if w >> 23 & 1 else '(uint32_t)(int32_t)'
        return NInsn('FromLane', rd=rt, code=f'ARM_R({rt}) = {cast}Lane<{t}>(s, {lane});', **f)
    if w >> 23 & 1:
        return None
    t = _type(size, True)
    return NInsn('ToLane', rm=rt, code=f'PutLane<{t}>(s, {lane}, ({t})ARM_R({rt}));', **f)


# ----------------------------------------------------------------------------------------- C++

def _emit_memory(i):
    size = i.width
    t = _type(size, True)
    a = f'ARM_R({i.rn})'
    out = [f'{{ const uint32_t a = {a};' + (f' if (a & {i.lsb - 1}u) ARM_UNALIGNED(a);' if i.lsb else '')]
    after = f' + {i.imm}u' if i.imm is not None else f' + ARM_R({i.rm})' if i.rm is not None else None
    if after:
        out.append(f'  const uint32_t n = a{after};')
    at = lambda offset: f'a + {offset}u' if offset else 'a'
    load = {0: 'ARM_LD8({0}, {1})', 1: 'ARM_LD16U({0}, {1})', 2: 'ARM_LD32U({0}, {1})'}
    store = {0: 'ARM_ST8({0}, {2}, {1});', 1: 'ARM_ST16U({0}, {2}, {1});', 2: 'ARM_ST32U({0}, {2}, {1});'}
    if i.elements:
        copies = i.elements[0]
        for k, (_, offset) in enumerate(i.vectors):         # (all are read before a register changes: a fault changes nothing)
            out.append(f'  const {t} v{k} = ({t}){load[size].format(at(offset), int(k > 0))};')
        for k, (to, _) in enumerate(i.vectors):
            out.append(f'  arm::neon::Put(ARM_VREGS, {to // 8}, arm::neon::All<{t}, {copies}>(v{k}));')
    else:
        # neighbours that also are neighbours in the registers go as words
        k, places = 0, i.vectors
        while k < len(places):
            to, offset = places[k]
            step, many = 1 << size, 1
            while size < 2 and many << size < 4 and k + many < len(places) and not to % 4 \
                    and places[k + many] == (to + many * step, offset + many * step):
                many += 1
            kind = 2 if many << size == 4 else size
            many = many if kind == 2 and size < 2 else 1
            if size == 3:
                for half in (0, 4):
                    word = f'ARM_S({(to + half) // 4})'
                    seq = int(k > 0 or half > 0)
                    out.append(f'  {word} = {load[2].format(at(offset + half), seq)};' if not i.mem.store else
                               '  ' + store[2].format(at(offset + half), seq, word))
            elif kind == 2:
                word = f'ARM_S({to // 4})'
                out.append(f'  {word} = {load[2].format(at(offset), int(k > 0))};' if not i.mem.store else
                           '  ' + store[2].format(at(offset), int(k > 0), word))
            else:
                lane = to >> size
                if i.mem.store:
                    out.append('  ' + store[size].format(at(offset), int(k > 0), f'arm::neon::Lane<{t}>(ARM_VREGS, {lane})'))
                else:
                    out.append(f'  arm::neon::PutLane<{t}>(ARM_VREGS, {lane}, ({t}){load[size].format(at(offset), int(k > 0))});')
            k += many
    if after:
        out.append(f'  {a} = n;')
    return out + ['}']


def emit(i, pc, ctx):
    if i.vectors:
        return _emit_memory(i)
    return [f'{{ using namespace arm::neon; uint32_t* const s = ARM_VREGS; uint32_t& f = ARM_FPSCR; (void)s, (void)f; {i.code} }}']
