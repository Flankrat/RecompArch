# SPDX-License-Identifier: GPL-3.0-or-later
"""The PSP's processor (Sony Allegrex) for the MIPS recompiler: what it has beyond MIPS I.

The shared front end (tools/mips/isa.py, semantics.py, flow.py, emit.py) knows MIPS I; this file adds one
processor to it:
  - ROWS: every instruction that isn't in MIPS I. rotr and rotrv are MIPS I's srl and srlv with a bit
    set that MIPS I ignores and the Allegrex does look at; the more exact row wins.
  - ALLEGREX: the isa.Variant made of both, with this file's plugs:
      emit(insn, ctx)       the C for one instruction
      condition(insn, ctx)  the C for a branch's condition
      runs_past(branch)     whether the clock is looked at after a branch that isn't taken
      cost(insn)            how many cycles it is charged with
      block_end(ctx)        what a vector prefix still waiting at a block's end needs (vfpu.py)

The Allegrex is a little-endian 32-bit MIPS: MIPS II, parts of MIPS32r2, five instructions of its own
(max, min, bitrev, wsbw, and mfic / mtic for switching interrupts), a float unit for single precision
only and the vector unit (vfpu.py). It has no load delay: a load's result is there for the next
instruction. add, sub and addi are treated as addu, subu and addiu, without the overflow exception, as
PPSSPP does. How oddly encoded words decode was checked on a PSP by PPSSPP's
authors (Core/MIPS/MIPSCodeUtils.h AllegrexBitOp, docs/cpu-equivalence.md item 1; commit 161d8cf).

WHAT THE GENERATED C USES beyond mips_state.h and vfpu.py's list (runtime/psp/fpu_ops.h has fp_...):
  MIPS_F(i)             float register i as bits (uint32_t), readable and writable
  MIPS_FCR31            the float unit's control register, MIPS_FCOND its condition (0 or 1)
  MIPS_LLBIT            what ll sets and sc looks at
  MIPS_CODE_CHANGED(s, addr, len)   the game says it has put new code there (cache instruction)
Instructions left to the interpreter (interpreted_only) are the ones games don't run: halt, mfic, mtic.
"""
from . import isa, semantics, vfpu

_OP = 0xFC000000
_SPECIAL = 0xFC00003F       # opcode and function
_REGIMM = 0xFC1F0000

# operand forms the shared table doesn't have: (reads, writes, writes one instruction later)
isa.FORMS.update({
    'd,s': ('s', 'd', ''), 'd,t': ('t', 'd', ''),
    'd,s,t,d': ('std', 'd', ''),        # movz, movn: may leave d as it is
    't,s': ('s', 't', ''), 't,s,t': ('st', 't', ''),      # ext; ins and sc
    't': ('', 't', ''), 'rt': ('t', '', ''),              # moves out of and into a special register
    'base': ('s', '', ''),              # a memory access that touches no other general register
    'rel': ('', '', ''),
})

_FEATURES = ('MIPS1', 'MIPS2', 'MIPS32', 'ALLEGREX', 'FPU_S', 'VFPU')


def _rows():
    rows = []

    def add(needs, name, mask, match, form, **facts):
        rows.append(isa.Row(name, mask, match, form, needs=[needs], **facts))

    likely = dict(flow='branch', likely=True)
    for i, (name, form) in enumerate((('beql', 's,t,rel'), ('bnel', 's,t,rel'), ('blezl', 's,rel'), ('bgtzl', 's,rel'))):
        add('MIPS2', name, _OP, (0x14 + i) << 26, form, **likely)
    for rt, name, form in ((2, 'bltzl', 's,rel'), (3, 'bgezl', 's,rel'), (18, 'bltzall', 's,rel,link'), (19, 'bgezall', 's,rel,link')):
        add('MIPS2', name, _REGIMM, 1 << 26 | rt << 16, form, **likely)
    add('MIPS2', 'll', _OP, 0x30 << 26, 'load', mem=(4, False, False))
    add('MIPS2', 'sc', _OP, 0x38 << 26, 't,s,t', mem=(4, False, True))
    add('MIPS2', 'sync', _SPECIAL, 0x0F, 'none')
    add('MIPS2', 'cache', _OP, 0x2F << 26, 'base')
    # parts of MIPS32
    for funct, name, form in ((0x0A, 'movz', 'd,s,t,d'), (0x0B, 'movn', 'd,s,t,d'), (0x16, 'clz', 'd,s'), (0x17, 'clo', 'd,s')):
        add('MIPS32', name, _SPECIAL, funct, form)
    for funct, name in ((0x1C, 'madd'), (0x1D, 'maddu'), (0x2E, 'msub'), (0x2F, 'msubu')):
        add('MIPS32', name, _SPECIAL, funct, 's,t', hilo='rw')
    # (only the lowest bit of the field MIPS I leaves unused counts)
    add('MIPS32', 'rotr', _SPECIAL | 0x00200000, 0x00200002, 'd,t,sa')
    add('MIPS32', 'rotrv', _SPECIAL | 0x40, 0x46, 'd,t,s')
    add('MIPS32', 'ext', _SPECIAL, 0x7C000000, 't,s')
    add('MIPS32', 'ins', _SPECIAL, 0x7C000004, 't,s,t')
    add('ALLEGREX', 'nop3', _SPECIAL, 0x7C000018, 'none')      # does nothing, whatever else is in the word
    for mask, match, name in ((0x440, 0x000, 'wsbh'), (0x440, 0x040, 'wsbw'), (0x700, 0x400, 'seb'), (0x700, 0x600, 'seh'),
                              (0x500, 0x500, 'bitrev')):
        add('ALLEGREX' if name in ('wsbw', 'bitrev') else 'MIPS32', name, _SPECIAL | mask, 0x7C000020 | match, 'd,t')
    # Sony's own
    add('ALLEGREX', 'max', _SPECIAL, 0x2C, 'd,s,t')
    add('ALLEGREX', 'min', _SPECIAL, 0x2D, 'd,s,t')
    add('ALLEGREX', 'halt', _SPECIAL, 0x70000000, 'none', flow='sync')
    add('ALLEGREX', 'mfic', _SPECIAL, 0x70000024, 't')
    add('ALLEGREX', 'mtic', _SPECIAL, 0x70000026, 'rt', flow='sync')
    # the float unit: single precision only
    add('FPU_S', 'lwc1', _OP, 0x31 << 26, 'base', mem=(4, False, False))
    add('FPU_S', 'swc1', _OP, 0x39 << 26, 'base', mem=(4, False, True))
    for rs, name, form in ((0, 'mfc1', 't'), (2, 'cfc1', 't'), (4, 'mtc1', 'rt'), (6, 'ctc1', 'rt')):
        add('FPU_S', name, 0xFFE00000, 0x44000000 | rs << 21, form)
    for rt, name in enumerate(('bc1f', 'bc1t', 'bc1fl', 'bc1tl')):
        add('FPU_S', name, 0xFFFF0000, 0x45000000 | rt << 16, 'rel', flow='branch', likely=rt >= 2)
    singles = {0: 'add.s', 1: 'sub.s', 2: 'mul.s', 3: 'div.s', 4: 'sqrt.s', 5: 'abs.s', 6: 'mov.s', 7: 'neg.s', 12: 'round.w.s',
               13: 'trunc.w.s', 14: 'ceil.w.s', 15: 'floor.w.s', 36: 'cvt.w.s'}
    for i, cond in enumerate(('f', 'un', 'eq', 'ueq', 'olt', 'ult', 'ole', 'ule', 'sf', 'ngle', 'seq', 'ngl', 'lt', 'nge', 'le', 'ngt')):
        singles[48 + i] = f'c.{cond}.s'
    for funct, name in singles.items():
        add('FPU_S', name, 0xFFE0003F, 0x46000000 | funct, 'none')
    add('FPU_S', 'cvt.s.w', 0xFFE0003F, 0x46800020, 'none')
    # the vector unit
    for name, mask, match, form in vfpu.ROWS:
        if form == 'v_branch':
            add('VFPU', name, mask, match, 'rel', flow='branch', likely=name.endswith('l'))
        elif form == 'v_mem':
            add('VFPU', name, mask, match, 'base', mem=(4 if name.endswith('_s') else 16, False, name[0] == 's'))
        else:
            add('VFPU', name, mask, match, {'mfv': 't', 'mtv': 'rt'}.get(name, 'none'))
    return tuple(rows)


ROWS = _rows()
_ROW = {row.name: row for row in ROWS}
_BY_TOP = {}
for _row in ROWS:
    _BY_TOP.setdefault(_row.match >> 26, []).append(_row)
_VECTOR = {row[0] for row in vfpu.ROWS}


def lookup(word):
    """The name of an instruction the Allegrex has beyond MIPS I, or None."""
    for row in _BY_TOP.get(word >> 26, ()):
        if word & row.mask == row.match:
            return row.name
    return None


def is_branch(name):
    return _ROW[name].flow == 'branch'


def interpreted_only():
    """The instructions that still go to the interpreter."""
    return ['halt', 'mfic', 'mtic']


# ---------------------------------------------------------------------------------- meanings

_FLOAT_TWO = {'add.s': 'fp_add', 'sub.s': 'fp_sub', 'mul.s': 'fp_mul'}
_TO_INT = {'round.w.s': '0u', 'trunc.w.s': '1u', 'ceil.w.s': '2u', 'floor.w.s': '3u', 'cvt.w.s': 'MIPS_FCR31'}


def _address(insn, ctx):
    offset = ctx.imm(insn)
    return ctx.src(insn.rs) if offset == '0x0u' else f'{ctx.src(insn.rs)} + {offset}'


def _emit_float(insn, ctx):
    op, fs, ft, fd, rt = insn.op, insn.rd, insn.rt, insn.sa, insn.rt
    if op == 'lwc1':
        return [f'MIPS_F({ft}) = MIPS_LD32(s, {_address(insn, ctx)}, {ctx.left});']
    if op == 'swc1':
        return [f'MIPS_ST32(s, {_address(insn, ctx)}, MIPS_F({ft}), {ctx.left});']
    if op == 'mfc1':
        return ctx.put(rt, f'MIPS_F({fs})')
    if op == 'mtc1':
        return [f'MIPS_F({fs}) = {ctx.src(rt)};']
    if op == 'cfc1':
        if fs == 31:        # (the condition lives in a place of its own; reading puts it into the register too)
            return ([f'MIPS_FCR31 = (MIPS_FCR31 & 0xFF7FFFFFu) | MIPS_FCOND << 23;'] if rt else []) + ctx.put(rt, 'MIPS_FCR31')
        return ctx.put(rt, '0x3351u' if fs == 0 else '0u')
    if op == 'ctc1':
        if fs != 31:
            return []
        value = ctx.src(rt)
        return [f'MIPS_FCOND = ({value} >> 23) & 1;', f'MIPS_FCR31 = {value} & 0x0181FFFFu;']
    a, b = f'MIPS_F({fs})', f'MIPS_F({ft})'
    if op in _FLOAT_TWO:
        return [f'MIPS_F({fd}) = {_FLOAT_TWO[op]}({a}, {b}, MIPS_FCR31 & FP_MODE);']
    if op == 'div.s':
        return [f'{{ uint32_t control = MIPS_FCR31; const uint32_t q = fp_div({a}, {b}, &control); MIPS_FCR31 = control; MIPS_F({fd}) = q; }}']
    if op in ('sqrt.s', 'cvt.s.w'):
        return [f'MIPS_F({fd}) = {"fp_sqrt" if op == "sqrt.s" else "fp_from_int"}({a}, MIPS_FCR31 & FP_MODE);']
    if op in ('abs.s', 'mov.s', 'neg.s'):
        return [f'MIPS_F({fd}) = {a}{ {"abs.s": " & 0x7FFFFFFFu", "mov.s": "", "neg.s": " ^ 0x80000000u"}[op]};']
    if op in _TO_INT:
        return [f'MIPS_F({fd}) = fp_to_int({a}, {_TO_INT[op]});']
    return [f'MIPS_FCOND = fp_compare({insn.word & 15}, {a}, {b});']


def _emit_extra(insn, ctx):
    """The integer instructions beyond MIPS I."""
    op, rs, rt = insn.op, ctx.src(insn.rs), ctx.src(insn.rt)
    if op in ('sync', 'nop3'):
        return []
    if op == 'll':
        return ctx.load(insn, f'MIPS_LD32(s, {_address(insn, ctx)}, {ctx.left})') + ['MIPS_LLBIT = 1;']
    if op == 'sc':
        store = f'MIPS_ST32(s, {_address(insn, ctx)}, {rt}, {ctx.left});'
        return [f'if (MIPS_LLBIT) {{ {store} {" ".join(ctx.put(insn.rt, "1u"))} }}'
                + (f' else {" ".join(ctx.put(insn.rt, "0u"))}' if insn.rt else '')]
    if op == 'cache':
        # 8 throws a 64-byte line out of the instruction cache; the others are about data, which has no cache here
        if insn.rt != 8:
            return []
        return [f'{{ const uint32_t a = {_address(insn, ctx)}; MIPS_CODE_CHANGED(s, a & ~63u, 64u + (a & 63u)); }}']
    if op in ('madd', 'maddu', 'msub', 'msubu'):
        sign = '+' if op.startswith('madd') else '-'
        return [f'{{ const uint64_t sum = ((uint64_t)MIPS_HI << 32 | MIPS_LO) {sign} al_mul({rs}, {rt}, {int(not op.endswith("u"))});'
                ' MIPS_LO = (uint32_t)sum; MIPS_HI = (uint32_t)(sum >> 32); }']
    if op == 'ext':                 # the size field: bits - 1 for ext, the last bit's number for ins
        return ctx.put(insn.rt, f'{rs} >> {insn.sa} & {vfpu.hexu(0xFFFFFFFF >> (31 - insn.rd))}')
    if op == 'ins':
        field = (0xFFFFFFFF >> (31 - insn.rd)) >> insn.sa
        return ctx.put(insn.rt, f'({rt} & {vfpu.hexu(~(field << insn.sa))}) | ({rs} & {vfpu.hexu(field)}) << {insn.sa}')
    if op in ('movz', 'movn'):
        move = ctx.put(insn.rd, rs)
        return [f'if ({rt} {"==" if op == "movz" else "!="} 0u) {move[0]}'] if move else []
    if op in ('max', 'min'):
        return ctx.put(insn.rd, f'(int32_t){rs} {">" if op == "max" else "<"} (int32_t){rt} ? {rs} : {rt}')
    return ctx.put(insn.rd, {
        'clz': f'al_clz({rs})', 'clo': f'al_clz(~{rs})', 'rotr': f'al_rotr({rt}, {insn.sa})', 'rotrv': f'al_rotr({rt}, {rs})',
        'wsbh': f'al_wsbh({rt})', 'wsbw': f'al_wsbw({rt})', 'bitrev': f'al_bitrev({rt})',
        'seb': f'(uint32_t)(int32_t)(int8_t){rt}', 'seh': f'(uint32_t)(int32_t)(int16_t){rt}'}[op])


# MIPS I instructions that mean something a little different here
_NO_TRAP = {'add': ('rd', '{s} + {t}'), 'sub': ('rd', '{s} - {t}'), 'addi': ('rt', '{s} + {i}')}


def _prefixes(ctx):
    return ctx.scratch.setdefault('prefixes', vfpu.Prefixes())


def emit(insn, ctx):
    """C statements for one instruction (branches and jumps are the shared part's)."""
    op = insn.op
    if op in _VECTOR:
        prefixes = _prefixes(ctx)
        offset = ctx.imm(insn) if insn.mem else None
        lines = vfpu.emit(insn.word, prefixes, ctx.left, None if offset == semantics.hexu(insn.imm) else offset)
        if ctx.slot:        # nothing comes after a delay slot that could still use a prefix: into memory with it
            lines = lines + prefixes.finish()[0]
        return ['{', *lines, '}'] if lines else []
    if op in interpreted_only():
        return [f'MIPS_INTERP(s, {vfpu.hexu(insn.word)});']
    if op in _ROW:
        return (_emit_float if 'FPU_S' in insn.row.needs else _emit_extra)(insn, ctx)
    if op in _NO_TRAP:
        target, value = _NO_TRAP[op]
        return ctx.put(getattr(insn, target), value.format(s=ctx.src(insn.rs), t=ctx.src(insn.rt), i=ctx.imm(insn)))
    if op == 'divu':
        return [f'{{ uint32_t hi, lo; al_divu({ctx.src(insn.rs)}, {ctx.src(insn.rt)}, &hi, &lo); MIPS_HI = hi; MIPS_LO = lo; }}']
    lines = semantics.emit(insn, ctx)
    if insn.flow == 'trap':     # leaves the block here, so a waiting prefix goes into memory first
        lines = _prefixes(ctx).finish()[0] + lines
    return lines


_LIKE = {'beql': 'beq', 'bnel': 'bne', 'blezl': 'blez', 'bgtzl': 'bgtz', 'bltzl': 'bltz', 'bgezl': 'bgez', 'bltzall': 'bltzal', 'bgezall': 'bgezal'}


def condition(insn, ctx):
    """Whether a branch is taken, on the registers before its delay slot."""
    if insn.op in _VECTOR:
        return vfpu.branch_condition(insn.word)[0]
    if insn.op.startswith('bc1'):
        return 'MIPS_FCOND' if insn.op in ('bc1t', 'bc1tl') else '!MIPS_FCOND'
    return semantics.CONDITIONS[_LIKE.get(insn.op, insn.op)].format(s=ctx.src(insn.rs), t=ctx.src(insn.rt))


def cost(insn):
    """Processor cycles an instruction is charged with, as in PPSSPP (Core/MIPS/MIPSTables.cpp)."""
    return 29 if insn.op == 'div.s' else 2 if insn.op in _VECTOR else 1


def runs_past(branch):
    """Whether PPSSPP goes on without looking at the clock when this branch isn't taken (MIPSTables.cpp
    IsContinuableBranch): not after likely branches, those on the float or vector unit's condition, and
    those a compiler could decide."""
    if branch is None:
        return True
    decided = branch.rs == branch.rt if branch.op in ('beq', 'bne') else branch.rs == 0
    return branch.op in ('beq', 'bne', 'blez', 'bgtz', 'bltz', 'bgez', 'bltzal', 'bgezal') and not decided


def block_end(ctx):
    """Called before a block's last jump. A vector prefix that nothing in the block used goes into
    memory, and ctx.interpret_next says that the interpreter has to go on from there. The jump's
    delay slot still runs after this, so it is looked at here: it may use the prefix or load one."""
    prefixes = _prefixes(ctx)
    jumps = ctx.block.kind in ('branch', 'jump', 'call', 'jump_reg', 'call_reg')
    slot = ctx.block.insns[-1] if jumps else None
    if slot is None or slot.op not in _VECTOR:
        lines, ctx.interpret_next = prefixes.finish()
        return lines
    if ctx.block.insns[-2].likely and not prefixes.is_default():
        # the slot runs on one of the two ways only: both ways find the prefix in memory, and the slot's
        # instruction is the interpreter's
        ctx.interpret_next = True
        return prefixes.store()
    after = prefixes.copy()
    vfpu.emit(slot.word, after)
    ctx.interpret_next = not after.is_default()
    return []


# (a likely branch that isn't taken pays for the slot it skips, as in PPSSPP)
ALLEGREX = isa.Variant('ALLEGREX', _FEATURES, tuple(isa.ROWS) + ROWS, emit=emit, block_end=block_end, condition=condition,
                       headers=(), cost=cost, skipped_slot_costs=True, runs_past=runs_past)
