# Copyright (c) 2012- PPSSPP Project.
# SPDX-License-Identifier: GPL-2.0-or-later
# Modified for RecompArch (2026-12; used here under GPL-3.0-or-later): which registers each PSP vector
# (VFPU) instruction reads and writes and how the prefixes change it follow PPSSPP's
# Core/MIPS/InterpreterVFPU.cpp, MIPSVFPUUtils.cpp and MIPSTables.cpp (commit
# 161d8cfd7f0f7b5327a786b1db1f9cd28ab36866). Changed: Python that writes C at build time instead of
# C++ that does the work while playing.
"""The PSP's vector unit (VFPU) for the recompiler: finds the instructions and writes C for them.

The unit has 128 float registers, seen as eight 4x4 matrices. An instruction names a single, pair,
triple, quad or a square of them, lying down or standing up. Registers are written here as an index
into MIPS_V(0..127), in the order PPSSPP keeps them in memory (matrix * 16 + column * 4 + row), so its
interpreter can carry on with the same state at any instruction.

PREFIXES. vpfxs / vpfxt / vpfxd change the operands of the NEXT vector instruction only: swap or
negate lanes, put in constants, clamp or skip results. A PC has nothing like that, but the prefix is
nearly always a constant right before its instruction, so it is worked out while generating and costs
nothing while playing. Prefixes is that small memory between two instructions:
  - every block starts with "no prefix" (Prefixes());
  - when the game loads a prefix from a register, nobody can know it at build time: the state goes to
    memory and the base emulator's interpreter runs the instruction that uses it (MIPS_INTERP);
  - finish() at a block's end stores a prefix that is still waiting and says that the interpreter
    has to go on from there, so the next block may again count on "no prefix".

WHAT THE GENERATED C USES (the console defines these; runtime/psp/vfpu_ops.h has the vf_ functions):
  MIPS_V(i)       vector register i as float bits (uint32_t), readable and writable
  MIPS_VCTRL(i)   VFPU control register i (0 S prefix, 1 T, 2 D, 3 condition bits, 8-15 random numbers)
  R32(n), W32(n, v)            general register n (only called with n != 0)
  MIPS_LD32(s, addr, left), MIPS_ST32(s, addr, v, left)     as in runtime/mips/mips_state.h
  MIPS_ALIGN16(s, addr)        a 16-byte access is about to happen there (may stop the game if it's misaligned)
  MIPS_INTERP(s, word)         run this one instruction in the interpreter
"""
import struct

# The constants a prefix can put in, by lane number + 4 when the "absolute" bit is set
PREFIX_CONSTANTS = (0x00000000, 0x3F800000, 0x40000000, 0x3F000000,   # 0 1 2 1/2
                    0x40400000, 0x3EAAAAAB, 0x3E800000, 0x3E2AAAAB)   # 3 1/3 1/4 1/6
ZERO, ONE, TWO, HALF, THREE, THIRD, FOURTH, SIXTH = range(8)

# vcst's table: 0, the largest float, sqrt(2), sqrt(1/2), 2/sqrt(pi), 2/pi, 1/pi, pi/4, pi/2, pi, e,
# log2(e), log10(e), ln(2), ln(10), 2 pi, pi/6, log10(2), log2(10), sqrt(3)/2; the other twelve are 0
VCST = (0x00000000, 0x7F7FFFFF, 0x3FB504F3, 0x3F3504F3, 0x3F906EBA, 0x3F22F983, 0x3EA2F983, 0x3F490FDB,
        0x3FC90FDB, 0x40490FDB, 0x402DF854, 0x3FB8AA3B, 0x3EDE5BD9, 0x3F317218, 0x40135D8E, 0x40C90FDB,
        0x3F060A92, 0x3E9A209B, 0x40549A78, 0x3F5DB3D7) + (0,) * 12

NO_PREFIX = 0xE4            # S and T: lanes 0 1 2 3 as they are
ANY_LANE = 0xFF             # the bits of an S/T prefix that pick lanes
ABS_ALL = 0xF00

D_PREFIX, COND = 2, 3       # control register numbers (0 and 1: the S and T prefix)
CTRL_COUNT = 16
# What a write to a control register keeps, and what it always sets. Missing: read only.
CTRL_WRITE = {0: (0xFFFFF, 0), 1: (0xFFFFF, 0), 2: (0xFFF, 0), 3: (0x3F, 0), 4: (0xFFFFFFFF, 0)}
CTRL_WRITE.update({n: (0xFFFFF, 0x3F800000) for n in range(8, 16)})


# ---------------------------------------------------------------------------------- registers

def vector_regs(reg, n):
    """MIPS_V indexes of the n lanes of vector register number reg (7 bits)."""
    base = (reg << 2) & 0x70
    col = reg & 3
    if n == 1:
        return [base + col * 4 + ((reg >> 5) & 3)]
    row = (reg >> 6) & 1 if n == 3 else (reg >> 5) & 2
    if reg & 0x20:
        return [base + col + ((row + i) & 3) * 4 for i in range(n)]
    return [base + col * 4 + ((row + i) & 3) for i in range(n)]


def matrix_regs(reg, n):
    """MIPS_V indexes of an n x n matrix register as [column][row]."""
    base = (reg << 2) & 0x70
    col = reg & 3
    if n == 1:
        return [[base + col * 4 + ((reg >> 5) & 3)]]
    row = (reg >> 6) & 1 if n == 3 else (reg >> 5) & 2
    if reg & 0x20:
        return [[base + ((row + i) & 3) * 4 + ((col + j) & 3) for i in range(n)] for j in range(n)]
    return [[base + ((col + j) & 3) * 4 + ((row + i) & 3) for i in range(n)] for j in range(n)]


# ---------------------------------------------------------------------------------- prefixes

def hexu(v):
    return f'0x{v & 0xFFFFFFFF:08X}u'


def _const(text):
    """The value of a lane that is a constant, else None."""
    return int(text[:-1], 16) if len(text) == 11 and text.startswith('0x') and text.endswith('u') else None


def _abs(text):
    v = _const(text)
    return hexu(v & 0x7FFFFFFF) if v is not None else f'({text} & 0x7FFFFFFFu)'


def neg(text):
    v = _const(text)
    return hexu(v ^ 0x80000000) if v is not None else f'({text} ^ 0x80000000u)'


def lane_of(prefix, i):
    return (prefix >> (i * 2)) & 3


def is_const(prefix, i):
    return bool((prefix >> (12 + i)) & 1)


def constants(*names):
    """Prefix bits that put constants into lanes 0, 1, ... (None: leave that lane alone)."""
    bits = 0
    for i, c in enumerate(names):
        if c is not None:
            bits |= (c & 3) << (i * 2) | (c >> 2) << (8 + i) | 1 << (12 + i)
    return bits


def negate(x, y, z, w):
    return (x | y << 1 | z << 2 | w << 3) << 16


def swizzle(x, y, z, w):
    return x | y << 2 | z << 4 | w << 6


def apply_st(prefix, lanes, n, invalid='0x00000000u'):
    """The first n lanes after an S or T prefix; the ones behind them stay. A prefix that names a
    lane the operand doesn't have gives `invalid`."""
    out = list(lanes)
    if prefix == NO_PREFIX:
        return out
    for i in range(n):
        lane, absolute = lane_of(prefix, i), (prefix >> (8 + i)) & 1
        if is_const(prefix, i):
            v = hexu(PREFIX_CONSTANTS[lane + 4 * absolute])
        else:
            v = lanes[lane] if lane < n else invalid
            if absolute:
                v = _abs(v)
        out[i] = neg(v) if (prefix >> (16 + i)) & 1 else v
    return out


def missing_lanes(prefix, n):
    """Which of the first n lanes name a lane the operand doesn't have."""
    return [lane_of(prefix, i) >= n and not is_const(prefix, i) for i in range(n)]


def last_only(d, n):
    """The D prefix of an instruction that applies lane 0's clamp and mask to its last lane."""
    return (d & 0x100) << (n - 1) | (d & 3) << (2 * n - 2)


class Prefixes:
    """The S, T and D prefix at one point of a block: known, or only in memory."""

    def __init__(self):
        self.reset()

    def reset(self):
        self.known = [NO_PREFIX, NO_PREFIX, 0]
        self.in_memory = False

    def copy(self):
        other = Prefixes()
        other.known, other.in_memory = list(self.known), self.in_memory
        return other

    def is_default(self):
        return not self.in_memory and self.known == [NO_PREFIX, NO_PREFIX, 0]

    def store(self):
        """C that puts the known prefixes into the control registers; from then on memory counts."""
        if self.in_memory:
            return []
        default = (NO_PREFIX, NO_PREFIX, 0)
        text = [f'MIPS_VCTRL({i}) = {hexu(v)};' for i, v in enumerate(self.known) if v != default[i]]
        self.in_memory = True
        return text

    def finish(self):
        """At a block's end: (C text, whether the interpreter must run on until the prefix is used)."""
        if self.is_default():
            return [], False
        text = self.store()
        self.reset()
        return text, True


# ---------------------------------------------------------------------------------- decoding

def _rows():
    """(name, mask, match, form): every vector instruction. Sizes are fields, not rows."""
    top = 0xFC000000
    rows = []

    def add(name, op, form, *fields):
        mask, match = top, op << 26
        for shift, width, value in fields:
            mask |= ((1 << width) - 1) << shift
            match |= value << shift
        rows.append((name, mask, match, form))

    # memory and moves
    add('lv_s', 50, 'v_mem')
    add('sv_s', 58, 'v_mem')
    for name, op, low in (('lvl_q', 53, 0), ('lvr_q', 53, 1), ('svl_q', 61, 0), ('svr_q', 61, 1)):
        add(name, op, 'v_mem', (1, 1, low))
    add('lv_q', 54, 'v_mem')
    add('sv_q', 62, 'v_mem')
    add('mfv', 18, 'v_move', (21, 5, 3))
    add('mtv', 18, 'v_move', (21, 5, 7))
    for i, name in enumerate(('bvf', 'bvt', 'bvfl', 'bvtl')):
        add(name, 18, 'v_branch', (21, 5, 8), (16, 2, i))
    # three operands
    for i, name in ((0, 'vadd'), (1, 'vsub'), (2, 'vsbn'), (7, 'vdiv')):
        add(name, 24, 'v3', (23, 3, i))
    for i, name in ((0, 'vmul'), (1, 'vdot'), (2, 'vscl'), (4, 'vhdp'), (5, 'vcrs'), (6, 'vdet')):
        add(name, 25, 'v3', (23, 3, i))
    for i, name in ((0, 'vcmp'), (2, 'vmin'), (3, 'vmax'), (5, 'vscmp'), (6, 'vsge'), (7, 'vslt')):
        add(name, 27, 'v3', (23, 3, i))
    # one operand
    ones = {0: {0: 'vmov', 1: 'vabs', 2: 'vneg', 3: 'vidt', 4: 'vsat0', 5: 'vsat1', 6: 'vzero', 7: 'vone',
                16: 'vrcp', 17: 'vrsq', 18: 'vsin', 19: 'vcos', 20: 'vexp2', 21: 'vlog2', 22: 'vsqrt', 23: 'vasin',
                24: 'vnrcp', 26: 'vnsin', 28: 'vrexp2'},
            1: {0: 'vrnds', 1: 'vrndi', 2: 'vrndf1', 3: 'vrndf2', 18: 'vf2h', 19: 'vh2f', 22: 'vsbz', 23: 'vlgb',
                24: 'vuc2i', 25: 'vc2i', 26: 'vus2i', 27: 'vs2i', 28: 'vi2uc', 29: 'vi2c', 30: 'vi2us', 31: 'vi2s'},
            2: {0: 'vsrt1', 1: 'vsrt2', 2: 'vbfy1', 3: 'vbfy2', 4: 'vocp', 5: 'vsocp', 6: 'vfad', 7: 'vavg',
                8: 'vsrt3', 9: 'vsrt4', 10: 'vsgn', 16: 'vmfvc', 17: 'vmtvc', 25: 'vt4444', 26: 'vt5551', 27: 'vt5650'}}
    for group, names in ones.items():
        for i, name in names.items():
            add(name, 52, 'v2', (21, 5, group), (16, 5, i))
    add('vcst', 52, 'v2', (21, 5, 3))
    for i, name in ((16, 'vf2in'), (17, 'vf2iz'), (18, 'vf2iu'), (19, 'vf2id'), (20, 'vi2f'), (21, 'vcmov')):
        add(name, 52, 'v2_imm', (21, 5, i))
    add('vwbn', 52, 'v2_imm', (24, 2, 3))
    # prefixes and immediates
    for i, name in ((0, 'vpfxs'), (1, 'vpfxt'), (2, 'vpfxd')):
        add(name, 55, 'v_prefix', (24, 2, i))
    add('viim', 55, 'v_imm', (23, 3, 6))
    add('vfim', 55, 'v_imm', (23, 3, 7))
    # matrices
    add('vmmul', 60, 'v_matrix', (23, 3, 0))
    for i, name in ((1, 'vtfm2'), (2, 'vtfm3'), (3, 'vtfm4')):
        add(name, 60, 'v_matrix', (23, 3, i))
    add('vmscl', 60, 'v_matrix', (23, 3, 4))
    add('vcrsp', 60, 'v_matrix', (23, 3, 5))   # vqmul for quads
    for i, name in ((0, 'vmmov'), (3, 'vmidt'), (6, 'vmzero'), (7, 'vmone')):
        add(name, 60, 'v_matrix', (21, 5, 28), (16, 4, i))
    add('vrot', 60, 'v_matrix', (21, 5, 29))
    add('vflush', 63, 'v_none')
    return tuple(rows)


ROWS = _rows()
_BY_TOP = {}
for _row in ROWS:
    _BY_TOP.setdefault(_row[2] >> 26, []).append(_row)


def lookup(word):
    """The name of a vector instruction, or None when the word isn't one."""
    for name, mask, match, _form in _BY_TOP.get(word >> 26, ()):
        if word & mask == match:
            return name
    return None


# ---------------------------------------------------------------------------------- writing C

# Instructions that leave a waiting prefix waiting
KEEP_PREFIX = {'lv_s', 'sv_s', 'lvl_q', 'lvr_q', 'svl_q', 'svr_q', 'lv_q', 'sv_q', 'mfv', 'mtv', 'bvf', 'bvt', 'bvfl', 'bvtl',
               'vmfvc', 'vmtvc', 'vpfxs', 'vpfxt', 'vpfxd'}
_Z = '0x00000000u'


class _Op:
    """One instruction being written: its fields, its C lines, and its temporaries (all of them read
    before the first result is written, as registers may overlap)."""

    def __init__(self, word, s, t, d):
        self.word, self.s, self.t, self.d = word, s, t, d
        self.n = 1 + ((word >> 7) & 1) + ((word >> 14) & 2)
        self.vd, self.vs, self.vt = word & 0x7F, (word >> 8) & 0x7F, (word >> 16) & 0x7F
        self.lines = []
        self.temps = 0

    def temp(self, text):
        if _const(text) is not None:
            return text
        name = f't{self.temps}'
        self.temps += 1
        self.lines.append(f'const uint32_t {name} = {text};')
        return name

    def read(self, reg, n):
        """Lanes of a register, filled up to four with zeros."""
        return [self.temp(f'MIPS_V({r})') for r in vector_regs(reg, n)] + [_Z] * (4 - n)

    def read_matrix(self, reg, n):
        """[column][row], filled up to four rows with zeros."""
        return [[self.temp(f'MIPS_V({r})') for r in column] + [_Z] * (4 - n) for column in matrix_regs(reg, n)]

    def dot(self, a, b):
        i = self.temps
        self.temps += 1
        self.lines.append(f'const uint32_t a{i}[4] = {{{", ".join(a)}}}, b{i}[4] = {{{", ".join(b)}}};')
        self.lines.append(f'const uint32_t t{i} = vfpu_dot(a{i}, b{i});')
        return f't{i}'

    @staticmethod
    def clamp(d, lanes, n):
        """The D prefix's clamps on the first n lanes."""
        out = list(lanes)
        for i in range(n):
            how = (d >> (2 * i)) & 3
            if how == 1:
                out[i] = f'vf_sat01({out[i]})'
            elif how == 3:
                out[i] = f'vf_sat11({out[i]})'
        return out

    def write(self, reg, lanes, n, d=None, clamp=True):
        """Results into a register, through the D prefix (clamp=False: only its mask)."""
        d = self.d if d is None else d
        if clamp:
            lanes = self.clamp(d, lanes, n)
        targets = vector_regs(reg, n)
        keep = [i for i in range(n) if not (d >> (8 + i)) & 1]
        values = [self.temp(lanes[i]) for i in keep]
        self.lines += [f'MIPS_V({targets[i]}) = {v};' for i, v in zip(keep, values)]

    def write_matrix(self, reg, columns, n, d):
        """A whole matrix; the D prefix's mask only counts for the last column."""
        targets = matrix_regs(reg, n)
        out = []
        for j in range(n):
            for i in range(n):
                if j != n - 1 or not (d >> (8 + i)) & 1:
                    out.append((targets[j][i], self.temp(columns[j][i])))
        self.lines += [f'MIPS_V({r}) = {v};' for r, v in out]

    def zero_missing(self, lanes, n):
        """Many instructions give 0 in a lane whose S or T prefix names a lane that isn't there."""
        s, t = missing_lanes(self.s, n), missing_lanes(self.t, n)
        return [_Z if i < n and (s[i] or t[i]) else v for i, v in enumerate(lanes)]


def _names_other_lane(prefix):
    return bool(prefix & 3) and not prefix & 0x1000


def _last_lane_op(o, function, s_prefix, invalid):
    """vrcp, vsin and friends: the prefixes count for the last lane only, as if it were lane 0."""
    s = o.read(o.vs, o.n)
    last = o.n - 1
    s[last] = apply_st(s_prefix, [s[last]], 1, invalid)[0]
    d = [function.format(s=s[i]) for i in range(o.n)]
    if _names_other_lane(o.s):
        d[last] = _Z
    o.write(o.vd, d, o.n, last_only(o.d, o.n))


# lane by lane: the C, and whether the D prefix's clamps count
_LANES = {'vadd': ('vf_add({s}, {t})', True), 'vsub': ('vf_sub({s}, {t})', True), 'vmul': ('vf_mul({s}, {t})', True),
          'vmin': ('vf_min({s}, {t})', True), 'vmax': ('vf_max({s}, {t})', True), 'vscmp': ('vf_scmp({s}, {t})', True),
          'vsge': ('vf_sge({s}, {t})', False), 'vslt': ('vf_slt({s}, {t})', False)}
_NEG_LANE0 = negate(1, 0, 0, 0)
_INF, _NEG_INF = hexu(0x7F800000), hexu(0xFF800000)
_LAST_LANE = {'vrcp': 'vfpu_rcp({s})', 'vrsq': 'vfpu_rsqrt({s})', 'vsin': 'vfpu_sin({s})', 'vcos': 'vfpu_cos({s})',
              'vexp2': 'vfpu_exp2({s})', 'vlog2': 'vfpu_log2({s})', 'vsqrt': 'vfpu_sqrt({s})', 'vasin': 'vfpu_asin({s})'}
_LAST_LANE_NO_SIGN = {'vnrcp': ('(vfpu_rcp({s}) ^ 0x80000000u)', _NEG_INF), 'vnsin': ('(vfpu_sin({s}) ^ 0x80000000u)', _NEG_INF),
                      'vrexp2': ('vfpu_rexp2({s})', _INF)}
# The sorts: how T picks its lanes from the same register, and what each output lane keeps
_LOW, _HIGH = 'vf_min({t}, {s})', 'vf_max({s}, {t})'
_SORTS = {'vsrt1': (swizzle(1, 0, 3, 2), (_LOW, _HIGH, _LOW, _HIGH)), 'vsrt2': (swizzle(3, 2, 1, 0), (_LOW, _LOW, _HIGH, _HIGH)),
          'vsrt3': (swizzle(1, 0, 3, 2), (_HIGH, _LOW, _HIGH, _LOW)), 'vsrt4': (swizzle(3, 2, 1, 0), (_HIGH, _HIGH, _LOW, _LOW))}


def _emit_alu(name, o):
    n = o.n
    if name in _LANES:
        function, clamp = _LANES[name]
        s = apply_st(o.s, o.read(o.vs, n), n)
        t = apply_st(o.t, o.read(o.vt, n), n)
        o.write(o.vd, o.zero_missing([function.format(s=s[i], t=t[i]) for i in range(n)], n), n, clamp=clamp)
    elif name in _LAST_LANE:
        _last_lane_op(o, _LAST_LANE[name], o.s, _INF)
    elif name in _LAST_LANE_NO_SIGN:
        function, invalid = _LAST_LANE_NO_SIGN[name]
        _last_lane_op(o, function, o.s & ~_NEG_LANE0, invalid)
    elif name == 'vdiv':
        s, t = o.read(o.vs, n), o.read(o.vt, n)
        s[n - 1] = apply_st(o.s, [s[n - 1]], 1, _NEG_INF)[0]
        t[n - 1] = apply_st(o.t, [t[n - 1]], 1, _NEG_INF)[0]
        d = [f'vf_div({s[i]}, {t[i]})' for i in range(n)]
        if _names_other_lane(o.s) or _names_other_lane(o.t):
            d[n - 1] = _Z
        o.write(o.vd, d, n, last_only(o.d, n))
    elif name in ('vmov', 'vabs', 'vneg', 'vsat0', 'vsat1'):
        prefix = o.s | {'vabs': ABS_ALL, 'vneg': negate(1, 1, 1, 1)}.get(name, 0)
        s = apply_st(prefix, o.read(o.vs, n), n)
        if name == 'vsat0':
            s = [f'vf_sat01({v})' for v in s]
        elif name == 'vsat1':
            s = [f'vf_sat11({v})' for v in s]
        o.write(o.vd, s, n, clamp=name != 'vsat1')
    elif name in ('vzero', 'vone', 'vidt'):
        if name == 'vidt':
            size = 3 if n >= 3 else 1
            one = [ONE if (o.vd & size) == (i & size) else ZERO for i in range(4)]
        else:
            one = [ONE if name == 'vone' else ZERO] * 4
        o.write(o.vd, apply_st(o.s & ~ANY_LANE | constants(*one), [_Z] * 4, n), n)
    elif name == 'vcst':
        o.write(o.vd, [hexu(VCST[(o.word >> 16) & 31])] * 4, n)
    elif name in ('vdot', 'vhdp', 'vdet', 'vfad', 'vavg'):
        s = o.read(o.vs, n)
        t = o.read(o.vt, n) if name in ('vdot', 'vhdp', 'vdet') else [_Z] * 4
        sp, tp = o.s, o.t
        if name == 'vhdp':        # the last lane of s counts as 1
            last = [None] * 4
            last[n - 1] = ONE
            sp = sp & ~(3 << (2 * (n - 1))) | constants(*last)
        elif name == 'vdet':
            tp = tp & ~0xF | swizzle(1, 0, 0, 0)
        elif name == 'vfad':
            tp = tp & ~ANY_LANE | constants(ONE, ONE, ONE, ONE)
        elif name == 'vavg':
            tp = tp & ~(ANY_LANE | ABS_ALL) | constants(*[(ZERO, HALF, THIRD, FOURTH)[n - 1]] * 4)
        s, t = apply_st(sp, s, 4), apply_st(tp, t, 4)
        if name == 'vdet':
            s[1] = neg(s[1])
        o.write(o.vd, [o.dot(s, t)], 1)
    elif name == 'vscl':
        s = apply_st(o.s, o.read(o.vs, n), n)
        lane = (o.vt >> 5) & 3
        t = [_Z] * 4
        t[lane] = o.read(o.vt, 1)[0]
        t = apply_st(o.t & ~ANY_LANE | swizzle(*[lane] * 4), t, 4)
        o.write(o.vd, [f'vf_mul({s[i]}, {t[i]})' for i in range(n)], n)
    elif name == 'vcrs':
        s = apply_st(o.s & ~0x3F | swizzle(1, 2, 0, 0), o.read(o.vs, n), n)
        t = apply_st(o.t & ~0x3F | swizzle(2, 0, 1, 0), o.read(o.vt, n), n)
        o.write(o.vd, [f'vf_mul({s[i]}, {t[i]})' for i in range(n)], n)
    elif name in ('vbfy1', 'vbfy2'):
        lanes = o.read(o.vs, n)
        second = name == 'vbfy2'
        s = apply_st(o.s | (negate(0, 0, 1, 1) if second else negate(0, 1, 0, 1)), lanes, n)
        t = apply_st(o.t & ~ANY_LANE | (swizzle(2, 3, 0, 1) if second else swizzle(1, 0, 3, 2)), lanes, n)
        o.write(o.vd, [f'vf_add({s[i]}, {t[i]})' for i in range(n)], n)
    elif name in _SORTS:
        lanes = o.read(o.vs, n)
        swap, functions = _SORTS[name]
        s = apply_st(o.s, lanes, n)
        t = apply_st(o.t & ~ANY_LANE | swap, lanes, n)
        o.write(o.vd, o.zero_missing([functions[i].format(s=s[i], t=t[i]) for i in range(n)], n), n)
    elif name == 'vocp':
        s = apply_st(o.s | negate(1, 1, 1, 1), o.read(o.vs, n), n)
        t = apply_st(o.t & ~ANY_LANE | constants(ONE, ONE, ONE, ONE), [_Z] * 4, n)
        o.write(o.vd, o.zero_missing([f'vf_ocp({t[i]}, {s[i]})' for i in range(n)], n), n)
    elif name == 'vsocp':
        out = 2 if n == 1 else 4
        s = apply_st(o.s & ~(ANY_LANE | negate(1, 1, 1, 1)) | swizzle(0, 0, 1, 1) | negate(1, 0, 1, 0), o.read(o.vs, n), out)
        t = apply_st(o.t & ~ANY_LANE | constants(ONE, ZERO, ONE, ZERO), [_Z] * 4, out)
        o.write(o.vd, [f'vf_sat01(vf_add({t[i]}, {s[i]}))' for i in range(out)], out, clamp=False)
    elif name == 'vsgn':
        t = apply_st(o.t & ~ANY_LANE | constants(ZERO, ZERO, ZERO, ZERO), [_Z] * 4, n)
        s = apply_st(o.s, o.read(o.vs, n)[:n] + t[n:], 4)
        o.write(o.vd, [f'vf_sgn({s[i]}, {t[i]})' for i in range(n)], n)
    elif name in ('vlgb', 'vsbz', 'vwbn', 'vsbn'):
        s = apply_st(o.s, o.read(o.vs, n), n)
        d = list(s)
        if name == 'vsbn':
            t = apply_st(o.t, o.read(o.vt, n), n)
            d[0] = f'vf_sbn({s[0]}, {t[0]})'
        elif name == 'vwbn':
            d[0] = f'vf_wbn({s[0]}, {(o.word >> 16) & 0xFF})'
        else:
            d[0] = f'vf_{name[1:]}({s[0]})'
        if name in ('vlgb', 'vwbn'):
            d = o.zero_missing(d, n)
        o.write(o.vd, d, n)
    elif name == 'vcmp':
        s = apply_st(o.s, o.read(o.vs, n), n)
        t = apply_st(o.t, o.read(o.vt, n), n)
        c = [o.temp(f'vf_cond({o.word & 15}, {s[i]}, {t[i]})') for i in range(n)]
        bits = ' | '.join([f'{c[i]} << {i}' for i in range(n)] + [f'({" | ".join(c)}) << 4', f'({" & ".join(c)}) << 5'])
        touched = 0x30 | ((1 << n) - 1)
        o.lines.append(f'MIPS_VCTRL({COND}) = (MIPS_VCTRL({COND}) & {hexu(~touched)}) | {bits};')
    elif name == 'vcmov':
        s = apply_st(o.s, o.read(o.vs, n), n)
        d = apply_st(o.t, o.read(o.vd, n), n)      # what stays comes through the T prefix
        which = (o.word >> 16) & 7                 # a condition bit, or 6: each lane its own
        want = 0 if (o.word >> 19) & 1 else 1      # vcmovt moves where the condition holds, vcmovf where not
        cc = o.temp(f'MIPS_VCTRL({COND})')
        o.write(o.vd, [f'((({cc} >> {i if which == 6 else which}) & 1) == {want} ? {s[i]} : {d[i]})' for i in range(n)], n)
    else:
        return False
    return True


def _float_bits(value):
    return hexu(struct.unpack('<I', struct.pack('<f', float(value)))[0])


def _emit_convert(name, o):
    n = o.n
    imm = (o.word >> 16) & 31
    if name in ('vf2in', 'vf2iz', 'vf2iu', 'vf2id'):
        s = apply_st(o.s, o.read(o.vs, n), n)
        how = ('vf2in', 'vf2iz', 'vf2iu', 'vf2id').index(name)
        o.write(o.vd, [f'vf_f2i({how}, {s[i]}, {imm})' for i in range(n)], n, clamp=False)
    elif name == 'vi2f':
        s = apply_st(o.s, o.read(o.vs, n), n)
        o.write(o.vd, [f'vf_i2f({s[i]}, {imm})' for i in range(n)], n)
    elif name == 'vh2f':
        s = apply_st(o.s, o.read(o.vs, n), n)
        d = [f'vfpu_h2f({s[i // 2]}{" >> 16" if i & 1 else ""})' for i in range(2 if n == 1 else 4)]
        o.write(o.vd, d, len(d))
    elif name == 'vf2h':
        s = apply_st(o.s, o.read(o.vs, n), 4)   # (all four lanes exist here, so no lane is missing)
        d = [f'(vfpu_f2h({s[i]}) | vfpu_f2h({s[i + 1]}) << 16)' for i in range(0, 2 if n <= 2 else 4, 2)]
        o.write(o.vd, d, len(d))
    elif name in ('vuc2i', 'vc2i'):
        s = apply_st(o.s, o.read(o.vs, n), n)
        o.write(o.vd, [f'vf_{name[1:]}({s[0]}, {i})' for i in range(4)], 4)
    elif name in ('vus2i', 'vs2i'):
        s = apply_st(o.s, o.read(o.vs, n), n)
        out = 2 if n == 1 else 4
        o.write(o.vd, [f'vf_{name[1:]}({s[i // 2]}, {i & 1})' for i in range(out)], out)
    elif name in ('vi2uc', 'vi2c'):
        s = apply_st(o.s, o.read(o.vs, n), 4)
        byte = 'vf_i2uc({0})' if name == 'vi2uc' else '({0} >> 24)'
        o.write(o.vd, ['(' + ' | '.join(f'{byte.format(s[i])} << {8 * i}' for i in range(4)) + ')'], 1)
    elif name in ('vi2us', 'vi2s'):
        s = apply_st(o.s, o.read(o.vs, n), 4)
        half = 'vf_i2us({0})' if name == 'vi2us' else '({0} >> 16)'
        out = 2 if n >= 3 else 1
        o.write(o.vd, [f'({half.format(s[2 * i])} | {half.format(s[2 * i + 1])} << 16)' for i in range(out)], out)
    elif name in ('vt4444', 'vt5551', 'vt5650'):
        s = apply_st(o.s, o.read(o.vs, 4), 4)
        o.write(o.vd, [f'(vf_{name[2:]}({s[i]}) | vf_{name[2:]}({s[i + 1]}) << 16)' for i in (0, 2)], 1 if n == 1 else 2)
    elif name == 'viim':
        value = o.word & 0xFFFF
        o.write(o.vt, [_float_bits(value - 0x10000 if value & 0x8000 else value)], 1)
    elif name == 'vfim':
        o.write(o.vt, [f'vfpu_h2f({hexu(o.word & 0xFFFF)})'], 1)
    elif name == 'vrnds':
        seed = apply_st(o.s, o.read(o.vs, 1), 1)[0]
        o.lines.append(f'vrnd_init({seed}, &MIPS_VCTRL(8));')
    elif name in ('vrndi', 'vrndf1', 'vrndf2'):
        d = [''] * n
        for i in reversed(range(n)):
            d[i] = o.temp('vrnd_generate(&MIPS_VCTRL(8))')
        if name != 'vrndi':
            one = hexu(0x3F800000 if name == 'vrndf1' else 0x40000000)
            d = [f'(({v} & 0x007FFFFFu) | {one})' for v in d]
        o.write(o.vd, d, n, last_only(o.d, n))
    else:
        return False
    return True


def _emit_matrix(name, o):
    n = o.n
    if name == 'vmmul':
        s, t = o.read_matrix(o.vs, n), o.read_matrix(o.vt, n)
        d = [[None] * n for _ in range(n)]
        for a in range(n):
            for b in range(n):
                x, y = s[b], t[a]
                if a == b == n - 1:   # the prefixes only reach the last of the dot products
                    x, y = apply_st(o.s, x, 4), apply_st(o.t, y, 4)
                d[a][b] = o.dot(x, y)
        dp = last_only(o.d, n)
        d[n - 1] = o.clamp(dp, d[n - 1], n)
        o.write_matrix(o.vd, d, n, dp)
    elif name == 'vmscl':
        s, scale = o.read_matrix(o.vs, n), o.read(o.vt, 1)[0]
        d = [[f'vf_mul({s[a][b]}, {scale})' for b in range(n)] for a in range(n - 1)]
        lane = (o.vt >> 5) & 3
        t = [_Z] * 4
        t[lane] = scale
        last = apply_st(o.s, s[n - 1], 4)
        t = apply_st(o.t & ~ANY_LANE | swizzle(*[lane] * 4), t, 4)
        d.append(o.clamp(o.d, [f'vf_mul({last[b]}, {t[b]})' for b in range(n)], n))
        o.write_matrix(o.vd, d, n, o.d)
    elif name == 'vmmov':
        s = o.read_matrix(o.vs, n)
        s[n - 1] = o.clamp(o.d, apply_st(o.s, s[n - 1], 4), n)
        o.write_matrix(o.vd, s, n, o.d)
    elif name in ('vmidt', 'vmzero', 'vmone'):
        def lane(j, i):
            return ONE if name == 'vmone' or (name == 'vmidt' and i == j) else ZERO
        d = [[hexu(PREFIX_CONSTANTS[lane(j, i)]) for i in range(4)] for j in range(n)]
        if o.s & (negate(1, 1, 1, 1) | ABS_ALL):
            d[n - 1] = apply_st(o.s & ~ANY_LANE | constants(*[lane(n - 1, i) for i in range(4)]), d[n - 1], 4)
        o.write_matrix(o.vd, d, n, o.d)
    elif name in ('vtfm2', 'vtfm3', 'vtfm4'):
        rows = int(name[4])
        ins = rows - 1
        have = min(n, rows)      # fewer lanes than the matrix: the missing one counts as 1 (vhtfm)
        s, t = o.read_matrix(o.vs, rows), o.read(o.vt, rows)
        plain = [t[i] if i < have else hexu(PREFIX_CONSTANTS[ONE if i == ins else ZERO]) for i in range(4)]
        d = [o.dot(s[i], plain) for i in range(ins)]
        fixed = [None if i < n else ZERO for i in range(4)]
        if ins >= n:
            fixed[ins] = ONE
        tp = o.t & ~sum(3 << (2 * i) for i in range(n, 4)) | constants(*fixed)
        d.append(o.dot(apply_st(o.s, s[ins], 4), apply_st(tp, t, 4)))
        o.write(o.vd, d, rows, last_only(o.d, rows))
    elif name == 'vcrsp':
        _emit_cross(o)
    elif name == 'vrot':
        _emit_rot(o)
    else:
        return False
    return True


def _emit_cross(o):
    """vcrsp.t (cross product) and vqmul.q (quaternion product); pairs and singles are leftovers of
    the hardware that games don't use, but they have a defined result."""
    n = o.n
    s, t = o.read(o.vs, n), o.read(o.vt, n)
    keep = o.t & ~(ANY_LANE | negate(1, 1, 1, 1))
    if n == 3:
        d = [o.dot(s, [_Z, t[2], neg(t[1]), _Z]), o.dot(s, [neg(t[2]), _Z, t[0], _Z])]
        last = apply_st(keep | swizzle(1, 0, 3, 2) | negate(0, 1, 0, 0), t, 4)
        d.append(o.dot(apply_st(o.s, s, 4), last))
    elif n == 4:
        d = [o.dot(s, [t[3], t[2], neg(t[1]), t[0]]), o.dot(s, [neg(t[2]), t[3], t[0], t[1]]),
             o.dot(s, [t[1], neg(t[0]), t[3], t[2]])]
        last = apply_st(keep | swizzle(0, 1, 2, 3) | negate(1, 1, 1, 0), t, 4)
        d.append(o.dot(apply_st(o.s, s, 4), last))
    elif n == 2:
        d = [_Z, f'vf_mul({apply_st(o.s, s, 4)[2]}, {apply_st(keep, t, 4)[2]})']
    else:
        d = [_Z]
    o.write(o.vd, d, n, last_only(o.d, n) if n > 1 else 0)


def _emit_rot(o):
    """vrot: one line of a rotation matrix: a sine, a cosine, and zeros (or sines) for the rest."""
    n = o.n
    imm = (o.word >> 16) & 31
    sine_lane, cosine_lane = (imm >> 2) & 3, imm & 3
    angle = o.read(o.vs, 1)[0]
    turned = apply_st(o.s & ~_NEG_LANE0, [angle], 1)[0]
    sine = f'vfpu_sin({turned})'
    if imm & 0x10:
        sine = f'({sine} ^ 0x80000000u)'
    if missing_lanes(o.s, 1)[0] or (o.s != NO_PREFIX and missing_lanes(o.t, 1)[0]):
        sine = _Z
    sine = o.temp(sine)
    d = [sine] * 4 if sine_lane == cosine_lane else [_Z] * 4
    d[sine_lane] = sine
    # When the angle's own register is one of the results, the unit takes the cosine of what it has
    # just written there.
    where = vector_regs(o.vd, n)
    own = vector_regs(o.vs, 1)[0]
    d[cosine_lane] = f'vfpu_cos({d[where.index(own)] if own in where else angle})'
    o.write(o.vd, d, n, o.d & ~(3 << (2 * cosine_lane) | 1 << (8 + cosine_lane)))


def _emit_memory(name, word, left, offset):
    rs, rt = (word >> 21) & 31, (word >> 16) & 31
    base = f'R32({rs})' if rs else '0u'
    # (the lowest two bits belong to the register number)
    if offset:          # filled in when the program is loaded
        lines = [f'const uint32_t at = {base} + ({offset} & ~3u);']
    else:
        number = ((word & 0xFFFC) ^ 0x8000) - 0x8000
        lines = [f'const uint32_t at = {base} + {hexu(number)};' if number else f'const uint32_t at = {base};']
    load = name[0] == 'l'

    def move(r, where, test=''):
        lines.append(f'{test}MIPS_V({r}) = MIPS_LD32(s, {where}, {left});' if load else f'{test}MIPS_ST32(s, {where}, MIPS_V({r}), {left});')

    if name in ('lv_s', 'sv_s'):
        move(vector_regs(rt | (word & 3) << 5, 1)[0], 'at')
        return lines
    regs = vector_regs(rt | (word & 1) << 5, 4)
    if name in ('lv_q', 'sv_q'):
        lines.append('MIPS_ALIGN16(s, at);')
        for i, r in enumerate(regs):
            move(r, f'at + {4 * i}' if i else 'at')
        return lines
    # the left half goes down from the address to the quad's start, the right half up to its end
    down = name[2] == 'l'
    lines.append('const uint32_t in = (at >> 2) & 3;')
    for i in range(4):
        test = '' if i == 0 else (f'if (in >= {i}) ' if down else f'if (in <= {3 - i}) ')
        move(regs[3 - i] if down else regs[i], 'at' if i == 0 else f'at {"-" if down else "+"} {4 * i}', test)
    return lines


def _emit_moves(name, word, prefixes):
    """Register moves and prefixes: none of them uses up a waiting prefix."""
    lines = []
    if name.startswith('vpfx'):
        which = (word >> 24) & 3
        value = word & (0xFFF if which == D_PREFIX else 0xFFFFF)
        if prefixes.in_memory:
            lines.append(f'MIPS_VCTRL({which}) = {hexu(value)};')
        else:
            prefixes.known[which] = value
        return lines

    def read_ctrl(i):
        return hexu(prefixes.known[i]) if i <= D_PREFIX and not prefixes.in_memory else f'MIPS_VCTRL({i})'

    def write_ctrl(i, value):
        if i not in CTRL_WRITE:
            return
        if i <= D_PREFIX:
            lines.extend(prefixes.store())
        mask, always = CTRL_WRITE[i]
        value = value if mask == 0xFFFFFFFF else f'({value} & {hexu(mask)})'
        lines.append(f'MIPS_VCTRL({i}) = {value}{f" | {hexu(always)}" if always else ""};')

    if name in ('mfv', 'mtv'):
        rt, imm = (word >> 16) & 31, word & 0xFF
        if name == 'mfv':
            if rt and imm < 128 + CTRL_COUNT:
                lines.append(f'W32({rt}, {f"MIPS_V({vector_regs(imm, 1)[0]})" if imm < 128 else read_ctrl(imm - 128)});')
            return lines
        value = f'R32({rt})' if rt else _Z
        if imm < 128:
            lines.append(f'MIPS_V({vector_regs(imm, 1)[0]}) = {value};')
        elif imm < 128 + CTRL_COUNT:
            write_ctrl(imm - 128, value)
    elif name == 'vmfvc':
        imm = (word >> 8) & 0x7F
        lines.append(f'MIPS_V({vector_regs(word & 0x7F, 1)[0]}) = {read_ctrl(imm) if imm < CTRL_COUNT else _Z};')
    elif name == 'vmtvc':
        write_ctrl(word & 0x7F, f'MIPS_V({vector_regs((word >> 8) & 0x7F, 1)[0]})')
    return lines


def branch_condition(word):
    """bvf / bvt and their likely forms: (C condition, likely)."""
    bit = f'((MIPS_VCTRL({COND}) >> {(word >> 18) & 7}) & 1)'
    return (bit if word & 0x10000 else f'!{bit}'), bool(word & 0x20000)


def emit(word, prefixes, left=0, offset=None):
    """C statements for one vector instruction that isn't a branch, as a list of lines that want a
    scope of their own (block() makes one). prefixes is changed to what holds after it; left: the cycles of
    the block that are charged but not run yet (for the memory macros); offset: C for a memory access's offset
    where it isn't the word's own (a program that moves)."""
    name = lookup(word)
    if name is None or name.startswith('bv'):
        raise ValueError(f'{word:08X} is not a vector instruction this can write')
    if name[1] == 'v' and name[0] in 'ls':
        return _emit_memory(name, word, left, offset)
    if name in KEEP_PREFIX:
        return _emit_moves(name, word, prefixes)
    if name == 'vflush' and word >> 16 == 0xFFFF:
        return []       # every vflush / vnop / vsync does nothing, but only this form leaves a waiting prefix alone
    if prefixes.in_memory:
        prefixes.reset()        # (the interpreter puts the default back once it has used the prefix)
        return [f'MIPS_INTERP(s, {hexu(word)});']
    o = _Op(word, *prefixes.known)
    prefixes.reset()
    if name != 'vflush' and not (_emit_alu(name, o) or _emit_convert(name, o) or _emit_matrix(name, o)):
        raise AssertionError(name)
    return o.lines


def block(lines):
    return '{ ' + ' '.join(lines) + ' }' if lines else ''
