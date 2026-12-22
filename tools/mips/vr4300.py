# SPDX-License-Identifier: GPL-3.0-or-later
"""The Nintendo 64's processor (VR4300, MIPS III) for the MIPS front end.

  VR4300       the processor: isa.py's MIPS I rows and the ones here
  ROWS         what it has beyond MIPS I (MIPS II and III are complete, for other processors to take)
  emit(i, ctx) the C text for one instruction, MIPS I ones included (registers are 64 bits wide here, so they
               mean something slightly different). Control flow (branches, jumps, eret) is the writer's.

The generated text calls the functions in cores/n64/vr4300_ops.h and vr4300_fpu.h (MIT), which the interpreter
calls too. The table was written from the public MIPS III instruction encoding; tools/tests/test_n64_mips.py
checks it.
"""
from . import isa

# operand forms this processor adds: (general registers read, written, delayed), as in isa.FORMS
isa.FORMS.update({
    'store,flag': ('st', '', 't'),    # sc, scd: rt tells whether it stored
    's,imm': ('s', '', ''),           # tgei ...
    'cache': ('s', '', ''),
    'bc1': ('', '', ''),
    'mfc1': ('', '', 't'), 'mtc1': ('t', '', ''),
    'fload': ('s', '', ''), 'fstore': ('s', '', ''),
    'fd,fs,ft': ('', '', ''), 'fd,fs': ('', '', ''), 'fs,ft': ('', '', ''),
})

ROWS = []


def _add(name, mask, match, form, needs, **kw):
    ROWS.append(isa.Row(name, mask, match, form, needs=[needs], **kw))


def _run(names, shift, mask, match, form, needs, **kw):
    """A run of names, one per value of the field at `shift`; "-" leaves a hole."""
    for n, name in enumerate(names.split()):
        if name != '-':
            _add(name, mask, match + (n << shift), form, needs, **kw)


_OP, _FN, _RI = 0xFC000000, 0xFC00003F, 0xFC1F0000
_LIKELY = dict(flow='branch', likely=True)

# MIPS II
_run('beql bnel', 26, _OP, 0x14 << 26, 's,t,rel', 'MIPS2', **_LIKELY)
_run('blezl bgtzl', 26, 0xFC1F0000, 0x16 << 26, 's,rel', 'MIPS2', **_LIKELY)
_run('bltzl bgezl', 16, _RI, 0x04020000, 's,rel', 'MIPS2', **_LIKELY)
_run('bltzall bgezall', 16, _RI, 0x04120000, 's,rel,link', 'MIPS2', **_LIKELY)
_run('tgei tgeiu tlti tltiu teqi - tnei', 16, _RI, 0x04080000, 's,imm', 'MIPS2', traps=True)
_run('tge tgeu tlt tltu teq - tne', 0, _FN, 0x30, 's,t', 'MIPS2', traps=True)
_add('sync', _FN, 0x0F, 'none', 'MIPS2')
_add('ll', _OP, 0x30 << 26, 'load', 'LLSC', mem=(4, True, False))
_add('sc', _OP, 0x38 << 26, 'store,flag', 'LLSC', mem=(4, False, True))

# MIPS III: 64-bit registers
_add('daddi', _OP, 0x18 << 26, 't,s,imm', 'MIPS3', traps=True)
_add('daddiu', _OP, 0x19 << 26, 't,s,imm', 'MIPS3')
_run('ldl ldr', 26, _OP, 0x1A << 26, 'loadpart', 'MIPS3', mem=(8, False, False))
_add('lwu', _OP, 0x27 << 26, 'load', 'MIPS3', mem=(4, False, False))
_run('sdl sdr', 26, _OP, 0x2C << 26, 'store', 'MIPS3', mem=(8, False, True))
_add('lld', _OP, 0x34 << 26, 'load', 'LLSC64', mem=(8, False, False))
_add('ld', _OP, 0x37 << 26, 'load', 'MIPS3', mem=(8, False, False))
_add('scd', _OP, 0x3C << 26, 'store,flag', 'LLSC64', mem=(8, False, True))
_add('sd', _OP, 0x3F << 26, 'store', 'MIPS3', mem=(8, False, True))
_run('dsllv - dsrlv dsrav', 0, 0xFC0007FF, 0x14, 'd,t,s', 'MIPS3')
_run('dmult dmultu ddiv ddivu', 0, 0xFC00FFFF, 0x1C, 's,t', 'MULDIV64', hilo='w')
_run('dadd - dsub', 0, 0xFC0007FF, 0x2C, 'd,s,t', 'MIPS3', traps=True)
_run('daddu - dsubu', 0, 0xFC0007FF, 0x2D, 'd,s,t', 'MIPS3')
_run('dsll - dsrl dsra dsll32 - dsrl32 dsra32', 0, 0xFFE0003F, 0x38, 'd,t,sa', 'MIPS3')

# system control: TLB, cache, 64-bit moves
_run('mfc0 dmfc0', 21, 0xFFE007FF, 0x40000000, 'mfc', 'COP0_R4000', cop=0)
_run('mtc0 dmtc0', 21, 0xFFE007FF, 0x40800000, 'mtc', 'COP0_R4000', cop=0, flow='sync')
for _n, _name in ((1, 'tlbr'), (2, 'tlbwi'), (6, 'tlbwr'), (8, 'tlbp'), (24, 'eret')):
    _add(_name, 0xFFFFFFFF, 0x42000000 | _n, 'none', 'COP0_R4000', cop=0,
         flow='eret' if _name == 'eret' else 'sync' if _name.startswith('tlbw') else None)
_add('cache', _OP, 0x2F << 26, 'cache', 'COP0_R4000', cop=0, flow='sync')

# floating point, single and double
_run('mfc1 dmfc1 cfc1', 21, 0xFFE007FF, 0x44000000, 'mfc1', 'FPU64', cop=1)
_run('mtc1 dmtc1 ctc1', 21, 0xFFE007FF, 0x44800000, 'mtc1', 'FPU64', cop=1)
_run('bc1f bc1t', 16, 0xFFFF0000, 0x45000000, 'bc1', 'FPU64', cop=1, flow='branch')
_run('bc1fl bc1tl', 16, 0xFFFF0000, 0x45020000, 'bc1', 'FPU64', cop=1, **_LIKELY)
_add('lwc1', _OP, 0x31 << 26, 'fload', 'FPU64', cop=1, mem=(4, False, False))
_add('ldc1', _OP, 0x35 << 26, 'fload', 'FPU64', cop=1, mem=(8, False, False))
_add('swc1', _OP, 0x39 << 26, 'fstore', 'FPU64', cop=1, mem=(4, False, True))
_add('sdc1', _OP, 0x3D << 26, 'fstore', 'FPU64', cop=1, mem=(8, False, True))
CONDITIONS = 'f un eq ueq olt ult ole ule sf ngle seq ngl lt nge le ngt'.split()
for _fmt, _f in (('s', 16), ('d', 17)):
    _m = 0x44000000 | _f << 21
    _run(' '.join(f'{n}.{_fmt}' for n in ('add', 'sub', 'mul', 'div')), 0, 0xFFE0003F, _m, 'fd,fs,ft', 'FPU64', cop=1)
    _run(' '.join(f'{n}.{_fmt}' for n in ('sqrt', 'abs', 'mov', 'neg', 'round.l', 'trunc.l', 'ceil.l', 'floor.l',
                                          'round.w', 'trunc.w', 'ceil.w', 'floor.w')),
         0, 0xFFFF003F, _m | 4, 'fd,fs', 'FPU64', cop=1)
    _add('cvt.d.s' if _fmt == 's' else 'cvt.s.d', 0xFFFF003F, _m | (0x21 if _fmt == 's' else 0x20), 'fd,fs', 'FPU64', cop=1)
    _run(f'cvt.w.{_fmt} cvt.l.{_fmt}', 0, 0xFFFF003F, _m | 0x24, 'fd,fs', 'FPU64', cop=1)
    _run(' '.join(f'c.{c}.{_fmt}' for c in CONDITIONS), 0, 0xFFE007FF, _m | 0x30, 'fs,ft', 'FPU64', cop=1)
for _fmt, _f in (('w', 20), ('l', 21)):
    _run(f'cvt.s.{_fmt} cvt.d.{_fmt}', 0, 0xFFFF003F, 0x44000020 | _f << 21, 'fd,fs', 'FPU64', cop=1)

FEATURES = {'MIPS1', 'MIPS2', 'MIPS3', 'MULDIV64', 'LLSC', 'LLSC64', 'COP0_R4000', 'FPU64'}

# processor cycles an instruction costs beyond the first, without memory waits
EXTRA_CYCLES = {'mult': 4, 'multu': 4, 'div': 36, 'divu': 36, 'dmult': 7, 'dmultu': 7, 'ddiv': 68, 'ddivu': 68,
                'add.s': 2, 'sub.s': 2, 'add.d': 2, 'sub.d': 2, 'mul.s': 4, 'mul.d': 7, 'div.s': 28, 'div.d': 57,
                'sqrt.s': 28, 'sqrt.d': 57, 'cvt.s.d': 1}
for _r in ROWS:
    if _r.name.split('.')[0] in ('round', 'trunc', 'ceil', 'floor') or _r.name in (
            'cvt.w.s', 'cvt.w.d', 'cvt.l.s', 'cvt.l.d', 'cvt.s.w', 'cvt.d.w', 'cvt.s.l', 'cvt.d.l'):
        EXTRA_CYCLES[_r.name] = 4

# ---- C text ----
# V: a value for the destination. T: a function that may fault, with the destination's address as its last argument.
# S: the same without a destination. N: a statement that can't fault. {a} = rs, {b} = rt, {m} = address, {i} = immediate.
_IMM = {'addiu': ('V', 'n64_addu({a}, {i})'), 'slti': ('V', 'n64_slt({a}, {i})'), 'sltiu': ('V', 'n64_sltu({a}, {i})'),
        'andi': ('V', '{a} & {u}'), 'ori': ('V', '{a} | {u}'), 'xori': ('V', '{a} ^ {u}'), 'daddiu': ('V', '{a} + {i}'),
        'addi': ('T', 'n64_add(s, {a}, {i}'), 'daddi': ('T', 'n64_dadd(s, {a}, {i}')}
_REG = {'addu': ('V', 'n64_addu({a}, {b})'), 'subu': ('V', 'n64_subu({a}, {b})'), 'and': ('V', '{a} & {b}'),
        'or': ('V', '{a} | {b}'), 'xor': ('V', '{a} ^ {b}'), 'nor': ('V', '~({a} | {b})'), 'slt': ('V', 'n64_slt({a}, {b})'),
        'sltu': ('V', 'n64_sltu({a}, {b})'), 'daddu': ('V', '{a} + {b}'), 'dsubu': ('V', '{a} - {b}'),
        'add': ('T', 'n64_add(s, {a}, {b}'), 'sub': ('T', 'n64_sub(s, {a}, {b}'), 'dadd': ('T', 'n64_dadd(s, {a}, {b}'),
        'dsub': ('T', 'n64_dsub(s, {a}, {b}'),
        'sll': ('V', 'n64_sll({b}, {n})'), 'srl': ('V', 'n64_srl({b}, {n})'), 'sra': ('V', 'n64_sra({b}, {n})'),
        'sllv': ('V', 'n64_sll({b}, (uint32_t){a})'), 'srlv': ('V', 'n64_srl({b}, (uint32_t){a})'),
        'srav': ('V', 'n64_sra({b}, (uint32_t){a})'),
        'dsll': ('V', '{b} << {n}'), 'dsrl': ('V', '{b} >> {n}'), 'dsra': ('V', 'n64_dsra({b}, {n})'),
        'dsll32': ('V', '{b} << {n32}'), 'dsrl32': ('V', '{b} >> {n32}'), 'dsra32': ('V', 'n64_dsra({b}, {n32})'),
        'dsllv': ('V', '{b} << ({a} & 63)'), 'dsrlv': ('V', '{b} >> ({a} & 63)'), 'dsrav': ('V', 'n64_dsra({b}, (uint32_t){a})'),
        'mfhi': ('V', 's->hi'), 'mflo': ('V', 's->lo'), 'mthi': ('N', 's->hi = {a}'), 'mtlo': ('N', 's->lo = {a}')}
for _n in ('mult', 'multu', 'div', 'divu', 'dmult', 'dmultu', 'ddiv', 'ddivu'):
    _REG[_n] = ('N', 'n64_%s(s, {a}, {b})' % _n)
_MEM = {n: ('T', 'n64_%s(s, {m}' % n) for n in ('lb', 'lbu', 'lh', 'lhu', 'lw', 'lwu', 'ld', 'll', 'lld')}
_MEM.update({n: ('T', 'n64_%s(s, {m}, {b}' % n) for n in ('lwl', 'lwr', 'ldl', 'ldr', 'sc', 'scd')})
_MEM.update({n: ('S', 'n64_%s(s, {m}, {b})' % n) for n in ('sb', 'sh', 'sw', 'sd', 'swl', 'swr', 'sdl', 'sdr')})
_TRAP = {'tge': '(int64_t){a} >= (int64_t){x}', 'tgeu': '{a} >= {x}', 'tlt': '(int64_t){a} < (int64_t){x}',
         'tltu': '{a} < {x}', 'teq': '{a} == {x}', 'tne': '{a} != {x}'}
_FP = {'lwc1': 'n64_lwu(s, {m}, &s->sink)', 'ldc1': 'n64_ld(s, {m}, &s->sink)'}
_ROUND = {'round': 0, 'trunc': 1, 'ceil': 2, 'floor': 3}

SIXTY_FOUR = {r.name for r in ROWS if r.needs & {'MIPS3', 'LLSC64', 'MULDIV64'} and r.name != 'lwu'} | {'dmfc0', 'dmtc0'}


def reg(n):
    return f's->r[{n}]' if n else '0ull'


def _hex64(v):
    return f'0x{v & 0xFFFFFFFFFFFFFFFF:X}ull'


def emit(insn, ctx):
    """One instruction that isn't control flow, as C. ctx.leave: the statement that leaves after a fault."""
    n, w = insn.op, insn.word
    rs, rt, rd, sa = insn.rs, insn.rt, insn.rd, insn.sa
    mem = _hex64(insn.imm) if rs == 0 else f'{reg(rs)} + {_hex64(insn.imm)}'
    f = dict(a=reg(rs), b=reg(rt), i=_hex64(insn.imm), u=_hex64(insn.uimm), n=sa, n32=sa + 32, m=mem)

    def fault(call):
        return f'if (N64_UNLIKELY({call})) {ctx.leave}'

    for table, dest in ((_IMM, rt), (_REG, rd), (_MEM, rt)):
        if n in table:
            kind, text = table[n]
            text = text.format(**f)
            if kind == 'V':
                return f's->r[{dest}] = {text};' if dest else ''
            if kind == 'N':
                return text + ';'
            if kind == 'S':
                return fault(text)
            return fault(f'{text}, &s->{"r[%d]" % dest if dest else "sink"})')
    if n == 'lui':
        return f's->r[{rt}] = {_hex64(((insn.uimm << 16) ^ 0x80000000) - 0x80000000)};' if rt else ''
    if n == 'sync':
        return ''
    if n in ('syscall', 'break'):
        return f'n64_fault(s, N64_EXC_{n.upper()}); {ctx.leave}'
    if n in _TRAP or insn.row.form == 's,imm':
        if insn.row.form == 's,imm':
            base, other = n.replace('iu', 'u') if n.endswith('iu') else n[:-1], f['i']
        else:
            base, other = n, f['b']
        return f'if (N64_UNLIKELY({_TRAP[base].format(a=f["a"], x=other)})) {{ n64_fault(s, N64_EXC_TRAP); {ctx.leave} }}'
    if n in ('mfc0', 'dmfc0', 'mtc0', 'dmtc0'):
        if n in ('mfc0', 'dmfc0'):
            v = f'n64_mfc0(s, {rd})'
            v = v if n == 'dmfc0' else f'N64_SX32({v})'
            return f's->{"r[%d]" % rt if rt else "sink"} = {v};'
        return f'n64_mtc0(s, {rd}, {f["b"] if n == "dmtc0" else "N64_SX32(%s)" % f["b"]});'
    if n.startswith('tlb'):
        return f's->bus->tlb(s, 0x{w:08X}u); s->stop = 1;'
    if n == 'cache':
        return fault(f's->bus->cache(s, {rt}, {mem})') + ' s->stop = 1;'

    # floating point: fmt fs = rd's place, ft = rt's, fd = sa's
    fs, ft, fd = rd, rt, sa
    if n == 'lwc1':
        return fault(_FP[n].format(m=mem)) + f' n64_fput32(s, {ft}, (uint32_t)s->sink);'
    if n == 'ldc1':
        return fault(_FP[n].format(m=mem)) + f' s->f[n64_fs(s, {ft})] = s->sink;'
    if n == 'swc1':
        return fault(f'n64_sw(s, {mem}, n64_fget32(s, {ft}))')
    if n == 'sdc1':
        return fault(f'n64_sd(s, {mem}, s->f[n64_fs(s, {ft})])')
    if n == 'mfc1':
        return f's->r[{rt}] = N64_SX32(n64_fget32(s, {fs}));' if rt else ''
    if n == 'dmfc1':
        return f's->r[{rt}] = s->f[n64_fs(s, {fs})];' if rt else ''
    if n == 'mtc1':
        return f'n64_fput32(s, {fs}, (uint32_t){f["b"]});'
    if n == 'dmtc1':
        return f's->f[n64_fs(s, {fs})] = {f["b"]};'
    if n == 'cfc1':
        return f's->r[{rt}] = n64_cfc1(s, {fs});' if rt else ''
    if n == 'ctc1':
        return fault(f'n64_ctc1(s, {fs}, {f["b"]})')
    if insn.row.form == 'fs,ft':
        return fault(f'n64_cmp_{n[-1]}(s, {w & 15}, {fs}, {ft})')
    if insn.row.form == 'fd,fs,ft':
        return fault(f'n64_{n.replace(".", "_")}(s, {fd}, {fs}, {ft})')
    if n.startswith('mov.'):
        return f'n64_mov_fmt(s, {fd}, {fs});'
    parts = n.split('.')
    if parts[0] in _ROUND or (parts[0] == 'cvt' and parts[1] in 'wl'):
        rm = _ROUND.get(parts[0], 's->fcr31 & 3')
        return fault(f'n64_to_int(s, {fd}, {fs}, {int(parts[2] == "d")}, {int(parts[1] == "l")}, {rm})')
    if insn.row.form == 'fd,fs':
        return fault(f'n64_{n.replace(".", "_")}(s, {fd}, {fs})')
    raise ValueError(f'no meaning for {n} ({w:08X})')


# The condition of each conditional branch.
_COND = {'beq': '{a} == {b}', 'bne': '{a} != {b}', 'blez': '(int64_t){a} <= 0', 'bgtz': '(int64_t){a} > 0',
         'bltz': '(int64_t){a} < 0', 'bgez': '(int64_t){a} >= 0', 'bltzal': '(int64_t){a} < 0', 'bgezal': '(int64_t){a} >= 0',
         'bc1f': '!(s->fcr31 & N64_FCR31_C)', 'bc1t': '(s->fcr31 & N64_FCR31_C) != 0'}


def condition(insn):
    """The C condition of a conditional branch ("1" when it always goes)."""
    n = insn.op
    if n in ('beq', 'beql', 'bgez', 'bgezl', 'bgezal', 'blez', 'blezl') and insn.rs == insn.rt == 0 or \
            n in ('beq', 'beql') and insn.rs == insn.rt or n in ('bgez', 'bgezl', 'bgezal', 'bgezall') and insn.rs == 0:
        return '1'
    base = n if n in _COND else n[:-1]
    return _COND[base].format(a=reg(insn.rs), b=reg(insn.rt))


VR4300 = isa.Variant('VR4300', FEATURES, isa.ROWS + ROWS, little=False, bits=64, emit=emit)
isa.VARIANTS[VR4300.name] = VR4300
