# SPDX-License-Identifier: GPL-3.0-or-later
"""What each R3000A instruction does, as C: emit(insn, ctx) -> list of C lines. Control flow
(branches, jumps, delay slots) is emit.py's; here a line only works on registers, HI/LO, memory
and the coprocessors, through the macros of runtime/mips/mips_state.h and the helpers of
mips_ops.h.

`ctx` (emit.BlockWriter) gives
  ctx.src(n)           the C value of register n ('0u' for register 0), its low 32 bits
  ctx.put(n, value)    the line(s) writing register n now, a 32-bit result
  ctx.full(n), ctx.put_full(n, value)  the same for a whole register (64 bits on some processors)
  ctx.imm(insn), ctx.upper(insn), ctx.pc(insn)  the immediate, LUI's value and the instruction's
                       address: constants, or worked out from where a module was loaded
  ctx.load(insn, v)    the same for a load's target, which may have to wait one instruction
  ctx.old_target(insn) the bytes LWL / LWR keep: the register's, or those of a load on its way
  ctx.trap(code, ...)  the statement that raises an exception at this instruction and leaves
  ctx.leave_as_is()    the statement that leaves after an access that faulted
  ctx.left             cycles already charged for instructions after this one
  ctx.waits, ctx.after_load  whether the waits are written (Variant feature WAITS); whether the instruction before was a load
"""

SHIFT = {'sll': '{t} << {n}', 'srl': '{t} >> {n}', 'sra': '(uint32_t)((int32_t){t} >> {n})'}
THREE = {'addu': '{s} + {t}', 'subu': '{s} - {t}'}
# these work on the whole register
FULL = {
    'and': '{s} & {t}', 'or': '{s} | {t}', 'xor': '{s} ^ {t}', 'nor': '~({s} | {t})',
    'slt': '(MipsSigned){s} < (MipsSigned){t}', 'sltu': '{s} < {t}',
    'slti': '(MipsSigned){s} < (MipsSigned){i}', 'sltiu': '{s} < {i}',
    'andi': '{s} & {i}', 'ori': '{s} | {i}', 'xori': '{s} ^ {i}',
}
LOADS = {'lb': '(uint32_t)(int32_t)(int8_t)MIPS_LD8', 'lbu': 'MIPS_LD8',
         'lh': '(uint32_t)(int32_t)(int16_t)MIPS_LD16', 'lhu': 'MIPS_LD16', 'lw': 'MIPS_LD32'}
STORES = {'sb': ('MIPS_ST8', ' & 0xFFu'), 'sh': ('MIPS_ST16', ' & 0xFFFFu'), 'sw': ('MIPS_ST32', '')}


def hexu(v):
    return f'0x{v & 0xFFFFFFFF:X}u'


def _address(insn, ctx):
    s, i = ctx.src(insn.rs), ctx.imm(insn)
    return f'const uint32_t a = {s};' if i == '0x0u' else f'const uint32_t a = {s} + {i};'


def _aligned(insn, ctx, store):
    size = insn.mem[0]
    if size == 1 or insn.op in ('lwl', 'lwr', 'swl', 'swr'):
        return []
    trap = ctx.trap('MIPS_EXC_ADES' if store else 'MIPS_EXC_ADEL', bad='a')
    return [f'if (MIPS_ALIGN_CHECK && (a & {size - 1}) != 0) {trap}']


def _around_access(insn, ctx, line):
    """A memory access on consoles whose accesses can fault: say where before, look after."""
    return [f'MIPS_AT(s, {ctx.pc(insn)}, {ctx.slot});', line, f'if (MIPS_FAULTED(s)) {ctx.leave_as_is()}']


def _alone(ctx):
    """A load that doesn't follow another one directly takes a little longer."""
    return ['MIPS_LOAD_ALONE(s, a);'] if ctx.waits and not ctx.after_load else []


def _part(ctx):
    """The address for LWL and its like, which count bytes from the other end on a big-endian processor."""
    return 'a' if ctx.fw.prog.variant.little else '(a ^ 3u)'


def emit(insn, ctx):
    op, row = insn.op, insn.row
    s, t = ctx.src(insn.rs), ctx.src(insn.rt)

    if op in SHIFT:
        if insn.rd == 0:
            return []
        return ctx.put(insn.rd, SHIFT[op].format(t=t, n=insn.sa) if insn.sa else t)
    if op in ('sllv', 'srlv', 'srav'):
        return ctx.put(insn.rd, SHIFT[op[:3]].format(t=t, n=f'({s} & 31)'))
    if op in THREE:
        return ctx.put(insn.rd, THREE[op].format(s=s, t=t))
    if op in FULL:
        three = row.form == 'd,s,t'
        text = FULL[op].format(s=ctx.full(insn.rs), t=ctx.full(insn.rt), i='' if three else ctx.imm(insn, True))
        return ctx.put_full(insn.rd if three else insn.rt, text)
    if op == 'addiu':
        return ctx.put(insn.rt, f'{s} + {ctx.imm(insn)}')
    if op == 'lui':
        return ctx.put(insn.rt, ctx.upper(insn))
    if op in ('add', 'sub', 'addi'):
        other = ctx.imm(insn) if op == 'addi' else t
        check = 'mips_sub_overflows' if op == 'sub' else 'mips_add_overflows'
        sign = '-' if op == 'sub' else '+'
        return [f'if ({check}({s}, {other})) {ctx.trap("MIPS_EXC_OV")}',
                *ctx.put(insn.rt if op == 'addi' else insn.rd, f'{s} {sign} {other}')]

    ready = [f'MIPS_HILO_WAIT(s, {ctx.left});'] if ctx.waits else []
    if op == 'mfhi':
        return ready + ctx.put_full(insn.rd, 'MIPS_HI')
    if op == 'mflo':
        return ready + ctx.put_full(insn.rd, 'MIPS_LO')
    if op == 'mthi':
        return [f'MIPS_HI = {ctx.full(insn.rs)};']
    if op == 'mtlo':
        return [f'MIPS_LO = {ctx.full(insn.rs)};']
    if op in ('mult', 'multu'):
        wide = f'(int64_t)(int32_t){s} * (int32_t){t}' if op == 'mult' else f'(uint64_t){s} * {t}'
        busy = [f'MIPS_{op.upper()}_BUSY(s, {s}, {ctx.left});'] if ctx.waits else []
        return [*busy, f'{{ const uint64_t p = (uint64_t)({wide}); MIPS_LO = MIPS_SX32(p); MIPS_HI = MIPS_SX32(p >> 32); }}']
    if op in ('div', 'divu'):
        return [*([f'MIPS_DIV_BUSY(s, {ctx.left});'] if ctx.waits else []), f'{{ uint32_t hi, lo; mips_{op}({s}, {t}, &hi, &lo); MIPS_HI = MIPS_SX32(hi); MIPS_LO = MIPS_SX32(lo); }}']

    if op in LOADS:
        value = f'{LOADS[op]}(s, a, {ctx.left})'
        return ['{', _address(insn, ctx), *_aligned(insn, ctx, False), *_alone(ctx),
                *_around_access(insn, ctx, f'const uint32_t v = {value};'), *ctx.load(insn, 'v'), '}']
    if op in ('lwl', 'lwr'):
        value = f'mips_{op}({ctx.old_target(insn)}, m, {_part(ctx)})'
        return ['{', _address(insn, ctx), *_alone(ctx),
                *_around_access(insn, ctx, f'const uint32_t m = MIPS_LD32(s, a & ~3u, {ctx.left});'),
                *ctx.load(insn, value), '}']
    if op in STORES:
        store, mask = STORES[op]
        if ctx.fw.prog.variant.has('WHOLE_STORES'):
            mask = ''
        return ['{', _address(insn, ctx), *_aligned(insn, ctx, True),
                *_around_access(insn, ctx, f'{store}(s, a, {t}{mask}, {ctx.left});'), '}']
    if op in ('swl', 'swr'):
        return ['{', _address(insn, ctx),
                *_around_access(insn, ctx, f'MIPS_{op.upper()}(s, {_part(ctx)}, {t}, {ctx.left});'), '}']

    if op == 'syscall':
        return [ctx.trap('MIPS_EXC_SYS')]
    if op == 'break':
        return [ctx.trap('MIPS_EXC_BP')]

    if row.cop is not None:
        usable = [f'if (!mips_cop_usable(s, {row.cop})) {ctx.trap("MIPS_EXC_CPU", cop=row.cop)}']
        if op == 'mfc0':
            return usable + ctx.load(insn, f'MIPS_COP0_READ(s, {insn.rd})')
        if op == 'mtc0':
            return usable + [f'MIPS_COP0_WRITE(s, {insn.rd}, {t});']
        if op == 'rfe':
            return usable + ['mips_rfe(s);']
        if op in ('mfc2', 'cfc2'):
            read = 'MIPS_COP2_READ' if op == 'mfc2' else 'MIPS_COP2_CTRL_READ'
            return usable + ctx.load(insn, f'{read}(s, {insn.rd}, {ctx.left})')
        if op in ('mtc2', 'ctc2'):
            write = 'MIPS_COP2_WRITE' if op == 'mtc2' else 'MIPS_COP2_CTRL_WRITE'
            return usable + [f'{write}(s, {insn.rd}, {t}, {ctx.left});']
        if op == 'cop2':
            return usable + [f'MIPS_COP2_OP(s, {hexu(insn.word)}, {ctx.left});']
        if op == 'lwc2':
            load = 'MIPS_LD32_COP2' if ctx.waits else 'MIPS_LD32'
            ready = [f'MIPS_COP2_WAIT(s, {ctx.left});'] if ctx.waits else []
            return usable + ['{', _address(insn, ctx), *_aligned(insn, ctx, False), *ready, *_alone(ctx),
                             f'MIPS_COP2_WRITE(s, {insn.rt}, {load}(s, a, {ctx.left}), {ctx.left});', '}']
        if op == 'swc2':
            return usable + ['{', _address(insn, ctx), *_aligned(insn, ctx, True),
                             f'MIPS_ST32(s, a, MIPS_COP2_READ(s, {insn.rt}, {ctx.left}), {ctx.left});', '}']
    raise ValueError(f'no meaning for {insn}')


# a branch's condition on the registers before its delay slot
CONDITIONS = {
    'beq': '{s} == {t}', 'bne': '{s} != {t}', 'blez': '(MipsSigned){s} <= 0', 'bgtz': '(MipsSigned){s} > 0',
    'bltz': '(MipsSigned){s} < 0', 'bgez': '(MipsSigned){s} >= 0', 'bltzal': '(MipsSigned){s} < 0',
    'bgezal': '(MipsSigned){s} >= 0',
}


def condition(insn, ctx):
    name = insn.op if insn.op in CONDITIONS else insn.op[:-1]   # (beql: beq's)
    return CONDITIONS[name].format(s=ctx.full(insn.rs), t=ctx.full(insn.rt))
