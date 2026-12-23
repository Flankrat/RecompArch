# SPDX-License-Identifier: GPL-3.0-or-later
"""3DS graphics chip (PICA200) shader programs, compiled ahead of time into C++ (N3DS design part 5, "Vertices").

A 3DS game keeps its vertex and geometry shaders as SHBIN files ("DVLB"): one program (DVLP: instruction words
and operand descriptors) with one or more entry points (DVLE). They sit in the game's file system or inside its
code. This tool finds them, follows every path the shader unit can take through each program, and writes one C++
function per program that does what Azahar's shader interpreter does, instruction by instruction, with every
register, swizzle, mask and jump known when it is compiled. runtime/n3ds/gpu/pica_compiled_shader.h runs them in
place of the interpreter when the program the game uploaded is one of them (the words it depends on are
compared), and leaves everything else to the interpreter.

Exactness: the C++ uses Azahar's own number type (Pica::f24) and the stacks' rules, including the quirks
(circular stacks of 8 IFs, 4 CALLs and 4 LOOPs; four CALL scopes closed at once; LOOP keeps aL's new value as
the "previous" one). tools/n3ds_test/pica_shader_check compares both on random states, bit for bit.

Refused (left to the interpreter, with the reason): instructions the interpreter only logs (DST, LIT, unknown
opcodes, CMP's two unknown comparisons), paths that run past the program's last word, and programs with more
than MAX_STATES control states.

  python tools/n3ds/pica_shader.py scan FILE|FOLDER...              list the shader programs found
  python tools/n3ds/pica_shader.py compile OUT.cpp FILE|FOLDER...   write their C++ (and the table of them)
  python tools/n3ds/pica_shader.py dis FILE                         print a program's instructions
  -h / --help: this text
"""
import os
import struct
import sys

MAX_PROGRAM = 4096          # Pica::MAX_PROGRAM_CODE_LENGTH: the instruction memory, in words
END_AT = MAX_PROGRAM - 1    # the interpreter takes any address from 4095 on as END
MAX_STATES = 200000         # control states followed per program before giving up
IF_DEPTH, CALL_DEPTH, LOOP_DEPTH = 8, 4, 4   # the shader unit's stacks (circular: a push onto a full one drops the oldest)

# opcodes (6 bits, bits 26-31); MAD/MADI ignore their low 3 bits, CMP its low bit
OPS = {0x00: 'add', 0x01: 'dp3', 0x02: 'dp4', 0x03: 'dph', 0x04: 'dst', 0x05: 'ex2', 0x06: 'lg2', 0x07: 'lit',
       0x08: 'mul', 0x09: 'sge', 0x0A: 'slt', 0x0B: 'flr', 0x0C: 'max', 0x0D: 'min', 0x0E: 'rcp', 0x0F: 'rsq',
       0x12: 'mova', 0x13: 'mov', 0x18: 'dphi', 0x19: 'dsti', 0x1A: 'sgei', 0x1B: 'slti',
       0x20: 'break', 0x21: 'nop', 0x22: 'end', 0x23: 'breakc', 0x24: 'call', 0x25: 'callc', 0x26: 'callu',
       0x27: 'ifu', 0x28: 'ifc', 0x29: 'loop', 0x2A: 'emit', 0x2B: 'setemit', 0x2C: 'jmpc', 0x2D: 'jmpu'}
ARITH = {'add', 'dp3', 'dp4', 'dph', 'dst', 'ex2', 'lg2', 'lit', 'mul', 'sge', 'slt', 'flr', 'max', 'min', 'rcp',
         'rsq', 'mova', 'mov', 'dphi', 'dsti', 'sgei', 'slti', 'cmp'}
INVERTED = {'dphi', 'dsti', 'sgei', 'slti'}       # 7-bit register in the second source, 5-bit in the first
ONE_SOURCE = {'mov', 'mova', 'flr', 'rcp', 'rsq', 'ex2', 'lg2'}
LOGGED_ONLY = {'dst', 'lit', 'dsti'}               # the interpreter logs these and changes nothing: not compiled
CMP_OPS = {0: '==', 1: '!=', 2: '<', 3: '<=', 4: '>', 5: '>='}
JUMPS = {'jmpc', 'jmpu', 'call', 'callc', 'callu', 'ifu', 'ifc'}


class ShaderFileError(Exception):
    """A DVLB that can't be read."""


class Program:
    """One DVLP with its entry points. code/opdescs: lists of 32-bit words; entries: [(type, main, endmain)]."""

    def __init__(self, code, opdescs, entries, where=''):
        self.code, self.opdescs, self.entries, self.where = list(code), list(opdescs), list(entries), where

    def key(self):
        return (tuple(self.code), tuple(self.opdescs))


def _u32(data, at):
    if at < 0 or at + 4 > len(data):
        raise ShaderFileError('read past the end at 0x%x' % at)
    return struct.unpack_from('<I', data, at)[0]


def parse_dvlb(data, at=0, where=''):
    """Reads the DVLB at `at`: count, DVLE offsets, then the DVLP right after them (3dbrew's SHBIN page)."""
    if data[at:at + 4] != b'DVLB':
        raise ShaderFileError('no DVLB magic')
    n = _u32(data, at + 4)
    if not 1 <= n <= 64:
        raise ShaderFileError('%d entry points' % n)
    dvle_offsets = [_u32(data, at + 8 + 4 * i) for i in range(n)]
    p = at + 8 + 4 * n
    if data[p:p + 4] != b'DVLP':
        raise ShaderFileError('no DVLP after the DVLB header')
    code_off, code_words = _u32(data, p + 8), _u32(data, p + 12)
    desc_off, desc_count = _u32(data, p + 16), _u32(data, p + 20)
    if not 1 <= code_words <= MAX_PROGRAM or desc_count > 128:
        raise ShaderFileError('%d words, %d operand descriptors' % (code_words, desc_count))
    code = [_u32(data, p + code_off + 4 * i) for i in range(code_words)]
    # an operand descriptor is 8 bytes; the shader unit is given the first word of each
    opdescs = [_u32(data, p + desc_off + 8 * i) for i in range(desc_count)]
    entries = []
    for off in dvle_offsets:
        e = at + off
        if data[e:e + 4] != b'DVLE':
            raise ShaderFileError('no DVLE magic at +0x%x' % off)
        kind = data[e + 6] & 1                          # 0 vertex, 1 geometry
        main, endmain = _u32(data, e + 8), _u32(data, e + 12)
        if main >= code_words:
            raise ShaderFileError('entry %d outside %d words' % (main, code_words))
        entries.append((kind, main, endmain))
    return Program(code, opdescs, entries, where)


def scan_bytes(data, where=''):
    """Every readable DVLB in a blob (a file, a game's code). Unreadable "DVLB" bytes are skipped."""
    found, at = [], data.find(b'DVLB')
    while at >= 0:
        try:
            found.append(parse_dvlb(data, at, '%s+0x%x' % (where, at)))
        except ShaderFileError:
            pass
        at = data.find(b'DVLB', at + 1)
    return found


def scan_paths(paths):
    """Programs in files and folders (recursively), each program once, in a fixed order."""
    files = []
    for p in paths:
        if os.path.isdir(p):
            for root, dirs, names in os.walk(p):
                dirs.sort()
                files += [os.path.join(root, n) for n in sorted(names)]
        else:
            files.append(p)
    seen, out = {}, []
    for f in files:
        with open(f, 'rb') as fh:
            data = fh.read()
        for prog in scan_bytes(data, os.path.basename(f)):
            k = prog.key()
            if k in seen:                   # the same program twice: one function, all entry points
                old = seen[k]
                old.entries += [e for e in prog.entries if e not in old.entries]
                continue
            seen[k] = prog
            out.append(prog)
    return out


class Instr:
    """One decoded instruction word (field layout: 3dbrew "PICA200 shader instruction set")."""

    def __init__(self, word):
        self.word = w = word
        raw = self.raw = word >> 26
        if raw >= 0x38:
            self.op = 'mad'
        elif raw >= 0x30:
            self.op = 'madi'
        elif raw in (0x2E, 0x2F):
            self.op = 'cmp'
        else:
            self.op = OPS.get(raw, 'unknown')
        self.desc = None
        if self.op in ARITH:
            self.desc = w & 0x7F
            if self.op in INVERTED:
                self.src1, self.src2 = (w >> 14) & 0x1F, (w >> 7) & 0x7F
            else:
                self.src1, self.src2 = (w >> 12) & 0x7F, (w >> 7) & 0x1F
            self.idx = (w >> 19) & 3
            self.dest = (w >> 21) & 0x1F
            self.cmp_x, self.cmp_y = (w >> 24) & 7, (w >> 21) & 7
        elif self.op in ('mad', 'madi'):
            self.desc = w & 0x1F
            if self.op == 'madi':
                self.src1, self.src2, self.src3 = (w >> 17) & 0x1F, (w >> 12) & 0x1F, (w >> 5) & 0x7F
            else:
                self.src1, self.src2, self.src3 = (w >> 17) & 0x1F, (w >> 10) & 0x7F, (w >> 5) & 0x1F
            self.idx = (w >> 22) & 3
            self.dest = (w >> 24) & 0x1F
        else:
            self.num = w & 0xFF
            self.dst = (w >> 10) & 0xFFF
            self.cond_op = (w >> 22) & 3
            self.refy, self.refx = (w >> 24) & 1, (w >> 25) & 1
            self.bool_id = (w >> 22) & 0xF
            self.int_id = (w >> 22) & 3
            self.winding, self.prim_emit, self.vertex_id = (w >> 22) & 1, (w >> 23) & 1, (w >> 24) & 3

    def refusal(self):
        """Why this instruction isn't compiled (None: it is)."""
        if self.op == 'unknown':
            return 'unknown opcode 0x%02x' % self.raw
        if self.op in LOGGED_ONLY:
            return '%s (the interpreter only logs it)' % self.op
        if self.op == 'cmp' and (self.cmp_x > 5 or self.cmp_y > 5):
            return 'cmp with an unknown comparison'
        return None


def fetch(code, pc):
    """The instruction the interpreter runs at pc (END from 4095 on); None past the program's end."""
    if pc >= END_AT:
        return Instr(0x22 << 26)
    if pc >= len(code):
        return None
    return Instr(code[pc])


def _push(stack, item, depth):
    """A push onto the shader unit's circular stack: when full, the oldest entry goes."""
    stack = stack + (item,)
    return stack[1:] if len(stack) > depth else stack


def _after(old, pc, brk, calls, ifs, loops):
    """The checks after each instruction (interpreter order: CALL up to 4 times, then IF, then LOOP).
    LOOP's repeat depends on its counter, unknown here: both ways are returned. -> [(pc, calls, ifs, loops)]"""
    nxt = old + 1
    for i in range(4):
        if not calls or calls[-1][0] != nxt:
            break
        if i < 3:                                       # the hardware's fourth pop leaves the address alone
            pc = calls[-1][1]
            nxt = pc
        calls = calls[:-1]
    if ifs and ifs[-1][0] == old + 1:
        pc = ifs[-1][1]
        ifs = ifs[:-1]
    if loops and (loops[-1][1] == old + 1 or brk):
        entry, end = loops[-1]
        out = [(end, calls, ifs, loops[:-1])]           # counter ran out (or BREAK)
        if not brk:
            out.append((entry, calls, ifs, loops))      # once more
        return out
    return [(pc, calls, ifs, loops)]


def steps(ins, pc):
    """Where an instruction can go before the checks: [(pc, brk, push)] with push = (stack, item) or None."""
    op = ins.op
    if op == 'end':
        return []
    if op in ('jmpc', 'jmpu'):
        return [(pc + 1, False, None), (ins.dst, False, None)]
    if op == 'call':
        return [(ins.dst, False, ('call', (ins.dst + ins.num, pc + 1)))]
    if op in ('callc', 'callu'):
        return [(pc + 1, False, None), (ins.dst, False, ('call', (ins.dst + ins.num, pc + 1)))]
    if op in ('ifu', 'ifc'):
        return [(pc + 1, False, ('if', (ins.dst, ins.dst + ins.num))), (ins.dst, False, None)]
    if op == 'loop':
        return [(pc + 1, False, ('loop', (pc + 1, ins.dst + 1)))]
    if op == 'break':
        return [(pc + 1, True, None)]
    if op == 'breakc':
        return [(pc + 1, False, None), (pc + 1, True, None)]
    return [(pc + 1, False, None)]


def explore(code, entries):
    """Every address the shader unit can run, from the given entries, following its stacks exactly (only
    conditions, uniforms and loop counters are left open). -> (set of addresses, refusal or None)"""
    start = [(e, (), (), ()) for e in sorted(set(entries))]
    seen, todo, pcs = set(start), list(start), set()
    while todo:
        if len(seen) > MAX_STATES:
            return pcs, 'more than %d control states' % MAX_STATES
        pc, calls, ifs, loops = todo.pop()
        ins = fetch(code, pc)
        if ins is None:
            return pcs, "a path runs past the program's end (address %d of %d words)" % (pc, len(code))
        pcs.add(pc)
        why = ins.refusal()
        if why:
            return pcs, 'address %d: %s' % (pc, why)
        for npc, brk, push in steps(ins, pc):
            c, f, l = calls, ifs, loops
            if push:
                kind, item = push
                if kind == 'call':
                    c = _push(c, item, CALL_DEPTH)
                elif kind == 'if':
                    f = _push(f, item, IF_DEPTH)
                else:
                    l = _push(l, item, LOOP_DEPTH)
            for state in _after(pc, npc, brk, c, f, l):
                if state not in seen:
                    seen.add(state)
                    todo.append(state)
    return pcs, None


def checked_after(code, pcs):
    """Addresses after which the stack checks can do something: old+1 is a scope's end, else or return address,
    or the instruction is a BREAK. After all others the next instruction simply follows (or the jump's target)."""
    ends = set()
    for pc in pcs:
        ins = fetch(code, pc)
        if ins.op in ('call', 'callc', 'callu'):
            ends.update((ins.dst + ins.num, pc + 1))
        elif ins.op in ('ifu', 'ifc'):
            ends.add(ins.dst)
        elif ins.op == 'loop':
            ends.add(ins.dst + 1)
    return {pc for pc in pcs if pc + 1 in ends or fetch(code, pc).op in ('break', 'breakc')}


# ---------------------------------------------------------------- C++ output
def _src(reg, idx, rel_ok):
    """C++ pointer to a source register's 4 components. rel_ok: this operand takes the address register."""
    if reg < 0x10:
        return 'state.input[%d].AsArray()' % reg
    if reg < 0x20:
        return 'state.temporary[%d].AsArray()' % (reg - 0x10)
    if rel_ok and idx:
        return 'Rt::UniformRel(u, state, %d, %d)' % (reg - 0x20, idx - 1)
    return 'u.f[%d].AsArray()' % (reg - 0x20)


def _operand(lines, name, ptr, desc, which):
    """Loads one swizzled, maybe negated operand into the locals name0..name3 (copies: dest may be a source)."""
    shift = {1: 5, 2: 14, 3: 23}[which]
    neg = (desc >> {1: 4, 2: 13, 3: 22}[which]) & 1
    lines.append('        const Pica::f24* %sp = %s;' % (name, ptr))
    for i in range(4):
        sel = (desc >> (shift + 2 * (3 - i))) & 3           # component 0 (x) is the highest pair of bits
        lines.append('        const Pica::f24 %s%d = %s%sp[%d];' % (name, i, '-' if neg else '', name, sel))


def _dest(lines, dest):
    if dest < 0x10:
        lines.append('        Pica::f24* d = state.output[state.output_bank][%d].AsArray();' % dest)
    else:
        lines.append('        Pica::f24* d = state.temporary[%d].AsArray();' % (dest - 0x10))


def _cond(ins):
    """C++ for a condition on the two condition flags (JMPC, CALLC, IFC, BREAKC)."""
    x = 'state.conditional_code[0] == %s' % ('true' if ins.refx else 'false')
    y = 'state.conditional_code[1] == %s' % ('true' if ins.refy else 'false')
    return ['(%s) || (%s)' % (x, y), '(%s) && (%s)' % (x, y), x, y][ins.cond_op]


def _arith(ins, opdescs, lines):
    """C++ for an arithmetic or multiply-add instruction (the interpreter's cases, same order of operations)."""
    desc = opdescs[ins.desc] if ins.desc < len(opdescs) else 0
    mask = [(desc & (8 >> i)) != 0 for i in range(4)]       # bit 3 = x ... bit 0 = w
    op = ins.op
    if op in ('mad', 'madi'):
        inv = op == 'madi'
        _operand(lines, 'a', _src(ins.src1, 0, False), desc, 1)
        _operand(lines, 'b', _src(ins.src2, ins.idx, not inv), desc, 2)
        _operand(lines, 'c', _src(ins.src3, ins.idx, inv), desc, 3)
        _dest(lines, ins.dest)
        for i in range(4):
            if mask[i]:
                lines.append('        d[%d] = a%d * b%d + c%d;' % (i, i, i, i))
        return
    inv = op in INVERTED
    _operand(lines, 'a', _src(ins.src1, ins.idx, not inv), desc, 1)
    if op not in ONE_SOURCE:
        _operand(lines, 'b', _src(ins.src2, ins.idx, inv), desc, 2)
    if op == 'cmp':
        for i, c in enumerate((ins.cmp_x, ins.cmp_y)):
            lines.append('        state.conditional_code[%d] = (a%d %s b%d);' % (i, i, CMP_OPS[c], i))
        return
    if op == 'mova':
        for i in range(2):
            if mask[i]:
                lines.append('        state.address_registers[%d] = Rt::ToAddress(a%d.ToFloat32());' % (i, i))
        return
    _dest(lines, ins.dest)
    one, zero = 'Pica::f24::One()', 'Pica::f24::Zero()'
    per = {'add': 'a{i} + b{i}', 'mul': 'a{i} * b{i}', 'mov': 'a{i}',
           'flr': 'Pica::f24::FromFloat32(std::floor(a{i}.ToFloat32()))',
           'max': '(a{i} > b{i}) ? a{i} : b{i}', 'min': '(a{i} < b{i}) ? a{i} : b{i}',
           'sge': '(a{i} >= b{i}) ? %s : %s' % (one, zero), 'sgei': '(a{i} >= b{i}) ? %s : %s' % (one, zero),
           'slt': '(a{i} < b{i}) ? %s : %s' % (one, zero), 'slti': '(a{i} < b{i}) ? %s : %s' % (one, zero)}
    if op in per:
        for i in range(4):
            if mask[i]:
                lines.append('        d[%d] = %s;' % (i, per[op].format(i=i)))
        return
    if op in ('dp3', 'dp4', 'dph', 'dphi'):
        a3 = one if op in ('dph', 'dphi') else 'a3'
        terms = ['a0 * b0', 'a1 * b1', 'a2 * b2', '%s * b3' % a3][:3 if op == 'dp3' else 4]
        lines.append('        Pica::f24 r = %s;   // std::inner_product from zero: ((0 + a0*b0) + a1*b1) + ...' % zero)
        lines += ['        r = r + %s;' % t for t in terms]
    else:
        fn = {'rcp': '1.0f / a0.ToFloat32()', 'rsq': '1.0f / std::sqrt(a0.ToFloat32())',
              'ex2': 'std::exp2(a0.ToFloat32())', 'lg2': 'std::log2(a0.ToFloat32())'}[op]
        lines.append('        const Pica::f24 r = Pica::f24::FromFloat32(%s);' % fn)
    lines += ['        d[%d] = r;' % i for i in range(4) if mask[i]]


def _flow(ins, pc):
    """C++ statements for a non-arithmetic instruction; they leave the next address in pc (and brk)."""
    op = ins.op
    if op == 'nop':
        return ['pc = %d;' % (pc + 1)]
    if op == 'jmpc':
        return ['pc = (%s) ? %d : %d;' % (_cond(ins), ins.dst, pc + 1)]
    if op == 'jmpu':     # taken when the bool uniform equals !(num & 1)
        return ['pc = (u.b[%d] == %s) ? %d : %d;' % (ins.bool_id, 'false' if ins.num & 1 else 'true', ins.dst, pc + 1)]
    if op in ('call', 'callc', 'callu'):
        push = 'st.calls.push_back({%d, %d}); pc = %d;' % (ins.dst + ins.num, pc + 1, ins.dst)
        if op == 'call':
            return [push]
        c = _cond(ins) if op == 'callc' else 'u.b[%d]' % ins.bool_id
        return ['if (%s) { %s } else { pc = %d; }' % (c, push, pc + 1)]
    if op in ('ifu', 'ifc'):
        c = _cond(ins) if op == 'ifc' else 'u.b[%d]' % ins.bool_id
        return ['if (%s) { st.ifs.push_back({%d, %d}); pc = %d; } else { pc = %d; }' % (
            c, ins.dst, ins.dst + ins.num, pc + 1, ins.dst)]
    if op == 'loop':
        # as the interpreter: aL is set before the "previous aL" is read, so the previous value is the new one
        return ['{ const auto& lp = u.i[%d];' % ins.int_id,
                '  state.address_registers[2] = lp.y;',
                '  const u8 prev = static_cast<u8>(state.address_registers[2]);',
                '  st.loops.push_back({%d, %d, lp.x, lp.z, prev});' % (pc + 1, ins.dst + 1),
                '  state.address_registers[2] = lp.y; }',
                'pc = %d;' % (pc + 1)]
    if op == 'break':
        return ['brk = true; pc = %d;' % (pc + 1)]
    if op == 'breakc':
        return ['brk = (%s); pc = %d;' % (_cond(ins), pc + 1)]
    if op == 'emit':
        return ['state.emitter_ptr->Emit(state.output[state.output_bank]);',
                'state.output_bank = !state.output_bank;', 'pc = %d;' % (pc + 1)]
    if op == 'setemit':
        return ['state.emitter_ptr->emit_state.vertex_id = %d;' % ins.vertex_id,
                'state.emitter_ptr->emit_state.prim_emit = %s;' % ('true' if ins.prim_emit else 'false'),
                'state.emitter_ptr->emit_state.winding = %s;' % ('true' if ins.winding else 'false'),
                'pc = %d;' % (pc + 1)]
    raise AssertionError(op)        # explore() refuses everything else


def emit_program(prog, name):
    """C++ for one program: bool name(setup, state, entry); false = that entry wasn't compiled, and only then:
    nothing has run yet, so another engine can take the state.
    -> (text, info) with info = {'pcs', 'entries', 'descs'}, or (None, refusal)."""
    code = prog.code
    entries = sorted({e[1] for e in prog.entries})
    pcs, why = explore(code, entries)
    if why:
        return None, why
    checked = checked_after(code, pcs)
    order = sorted(p for p in pcs if p < END_AT)
    L = ['// %s: %d words, %d operand descriptors, entries %s, %d addresses reachable' % (
        prog.where, len(code), len(prog.opdescs), entries, len(order)),
        'static bool %s(const Pica::ShaderSetup& setup, Pica::ShaderUnit& state, u32 entry) {' % name,
        '    const Pica::Uniforms& u = setup.uniforms;',
        '    Rt::Stacks st;',
        '    u32 pc = entry;',
        '    bool brk = false;',
        '    if (%s) return false;' % ' && '.join('entry != %d' % e for e in entries),
        '    (void)u;',
        'dispatch:',
        '    switch (pc) {']
    L += ['    case %d: goto L%d;' % (pc, pc) for pc in order]
    L += ['    default:',
          '        if (pc >= %d) { Rt::After(st, state, pc, pc + 1, false); return true; }   // END from 4095 on' % END_AT,
          '        Rt::NotReachable(pc);   // explore() followed every path; the state has changed, so no way back',
          '    }']
    for pc in order:
        ins = fetch(code, pc)
        L.append('L%d: {   // %08x %s' % (pc, ins.word, ins.op))
        body = []
        if ins.op == 'end':
            body.append('    pc = %d;' % (pc + 1))
            if pc in checked:       # the checks still run after END (a LOOP's end adds to aL)
                body.append('    Rt::After(st, state, %d, pc, false);' % pc)
            body.append('    return true;')
            L += body + ['}']
            continue
        if ins.desc is not None:
            body.append('    {')
            _arith(ins, prog.opdescs, body)
            body.append('    }')
            body.append('    pc = %d;' % (pc + 1))
        else:
            body += ['    ' + s for s in _flow(ins, pc)]
        if pc in checked:
            body.append('    pc = Rt::After(st, state, %d, pc, brk); brk = false; goto dispatch;' % pc)
        elif ins.op in JUMPS or pc + 1 not in pcs or pc + 1 >= END_AT:
            body.append('    goto dispatch;')
        # else: falls through into L(pc+1)
        L += body + ['}']
    L.append('}')
    descs = sorted({fetch(code, p).desc for p in order if fetch(code, p).desc is not None})
    return '\n'.join(L), {'pcs': order, 'entries': entries, 'descs': descs}


def _words(ws):
    return ', '.join('0x%08x' % w for w in ws)


def emit_file(programs, source_note=''):
    """The whole C++ file: one function per program and the table pica_compiled_shader.h reads.
    -> (text, [(program, refusal or None)])"""
    out = ['// Made by tools/n3ds/pica_shader.py%s. Do not edit: build it again.' % (' from ' + source_note if source_note else ''),
           '#include <cmath>',
           '#include "n3ds/gpu/pica_shader_rt.h"',
           '',
           'namespace RecompArch::N3ds::PicaGen {',
           'namespace Rt = RecompArch::N3ds::PicaRt;', '']
    rows, report = [], []
    for k, prog in enumerate(programs):
        text, info = emit_program(prog, 'P%d' % k)
        report.append((prog, None if text else info))
        if not text:
            continue
        out.append(text)
        # the words the function was compiled from: all of the program, and the descriptors with zeros for ids past
        # the program's table (the interpreter reads whatever is uploaded there; the function took 0)
        ndesc = max([len(prog.opdescs)] + [d + 1 for d in info['descs']])
        descs = prog.opdescs + [0] * (ndesc - len(prog.opdescs))
        out.append('static const u32 P%d_code[] = {%s};' % (k, _words(prog.code)))
        out.append('static const u32 P%d_desc[] = {%s};' % (k, _words(descs) or '0'))
        out.append('static const u16 P%d_pcs[] = {%s};' % (k, ', '.join(map(str, info['pcs']))))
        out.append('static const u16 P%d_used_desc[] = {%s};' % (k, ', '.join(map(str, info['descs'])) or '0'))
        out.append('static const u32 P%d_entries[] = {%s};' % (k, ', '.join(map(str, info['entries']))))
        out.append('')
        rows.append('    {"%s", P%d_code, %d, P%d_desc, %d, P%d_pcs, %d, P%d_used_desc, %d, P%d_entries, %d, P%d},' % (
            prog.where.replace('\\', '/').replace('"', ''), k, len(prog.code), k, len(descs), k, len(info['pcs']),
            k, len(info['descs']), k, len(info['entries']), k))
    out.append('extern const CompiledPicaShader kShaders[] = {')
    out += rows or ['    {"", nullptr, 0, nullptr, 0, nullptr, 0, nullptr, 0, nullptr, 0, nullptr},']
    out.append('};')
    out.append('extern const std::size_t kShaderCount = %d;' % len(rows))
    out.append('')
    out.append('}  // namespace RecompArch::N3ds::PicaGen')
    out.append('')
    return '\n'.join(out), report


def disassemble(prog, out=sys.stdout):
    """One line per word: address, word, mnemonic (and the jump's target/count)."""
    for pc, w in enumerate(prog.code):
        ins = Instr(w)
        extra = ' dst=%d num=%d' % (ins.dst, ins.num) if ins.desc is None and ins.op != 'unknown' else ''
        out.write('%4d: %08x %s%s\n' % (pc, w, ins.op, extra))


def main(argv):
    if not argv or argv[0] in ('-h', '--help'):
        print(__doc__)
        return 0
    cmd = argv[0]
    if cmd == 'scan':
        for prog in scan_paths(argv[1:]):
            _, why = explore(prog.code, [e[1] for e in prog.entries])
            kinds = ','.join('%s@%d' % ('gs' if e[0] else 'vs', e[1]) for e in prog.entries)
            print('%s: %d words, %d descriptors, entries %s: %s' % (
                prog.where, len(prog.code), len(prog.opdescs), kinds, 'NOT compiled: ' + why if why else 'compiles'))
        return 0
    if cmd == 'compile':
        if len(argv) < 3:
            print('compile OUT.cpp FILE|FOLDER...', file=sys.stderr)
            return 2
        programs = scan_paths(argv[2:])
        text, report = emit_file(programs, ' '.join(os.path.basename(p.rstrip('/\\')) for p in argv[2:]))
        with open(argv[1], 'w', newline='\n') as fh:
            fh.write(text)
        bad = [(p, why) for p, why in report if why]
        print('%d shader programs, %d compiled' % (len(report), len(report) - len(bad)))
        for p, why in bad:
            print('  not compiled: %s: %s' % (p.where, why))
        return 0
    if cmd == 'dis':
        for prog in scan_paths(argv[1:2]):
            print('== %s entries %s' % (prog.where, prog.entries))
            disassemble(prog)
        return 0
    print('unknown command %r (-h for help)' % cmd, file=sys.stderr)
    return 2


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
