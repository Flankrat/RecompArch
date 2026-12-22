# SPDX-License-Identifier: GPL-3.0-or-later
"""Finds the functions in a piece of Nintendo 64 code and writes them as C for the N64's state (cores/n64).

What an instruction is comes from the shared MIPS front end (tools/mips/isa.py, with vr4300.py's rows). Finding and
writing are the N64's own for now: tools/mips/flow.py and emit.py write 32-bit registers, call the program's MIPS
runtime and can't leave in the middle of a block, which a TLB miss needs. The two are meant to become one.

  decode(word, pc)            -> isa.Insn or None (reserved on the VR4300)
  text(insn)                  -> readable form, for reports
  Code(data, base)            -> a piece of memory: words by address
  find_functions(code, ...)   -> {start: Function}, following calls, branches and jump tables
  emit_function(code, f, ...) -> C text of one function, enterable at every block

  python tools/n64/n64_flow.py 0085102D [ADDRESS]     says what one instruction word is
"""
import os
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), os.pardir))
from mips import isa, vr4300  # noqa: E402


def decode(word, pc=0):
    return isa.decode(word, vr4300.VR4300, pc)


_NAMES = ('zero at v0 v1 a0 a1 a2 a3 t0 t1 t2 t3 t4 t5 t6 t7 s0 s1 s2 s3 s4 s5 s6 s7 t8 t9 k0 k1 gp sp s8 ra').split()


def text(i):
    r = ['$' + n for n in _NAMES]
    s, t, d = r[i.rs], r[i.rt], r[i.rd]
    if i.word == 0:
        return 'nop'
    form, to, at = i.row.form, f'0x{i.target or 0:X}', f'{i.imm}({s})'
    args = {'d,s,t': f'{d}, {s}, {t}', 'd,t,sa': f'{d}, {t}, {i.sa}', 'd,t,s': f'{d}, {t}, {s}', 't,s,imm': f'{t}, {s}, {i.imm}',
            't,s,uimm': f'{t}, {s}, 0x{i.uimm:X}', 't,uimm': f'{t}, 0x{i.uimm:X}', 's,t': f'{s}, {t}', 's,imm': f'{s}, {i.imm}',
            'd': d, 's': s, 'jr': s, 'jalr': f'{d}, {s}', 'target': to, 'target,link': to, 's,t,rel': f'{s}, {t}, {to}',
            's,rel': f'{s}, {to}', 's,rel,link': f'{s}, {to}', 'bc1': to, 'cache': f'0x{i.rt:X}, {at}',
            'load': f'{t}, {at}', 'loadpart': f'{t}, {at}', 'store': f'{t}, {at}', 'store,flag': f'{t}, {at}',
            'fload': f'$f{i.rt}, {at}', 'fstore': f'$f{i.rt}, {at}', 'mfc': f'{t}, ${i.rd}', 'mtc': f'{t}, ${i.rd}',
            'fd,fs,ft': f'$f{i.sa}, $f{i.rd}, $f{i.rt}', 'fd,fs': f'$f{i.sa}, $f{i.rd}', 'fs,ft': f'$f{i.rd}, $f{i.rt}'}.get(form, '')
    if form in ('mfc1', 'mtc1'):
        args = f'{t}, ${"" if i.op in ("cfc1", "ctc1") else "f"}{i.rd}'
    return f'{i.op} {args}'.strip()


class Code:
    """A run of memory that may hold code. base: its 32-bit address."""

    def __init__(self, data, base):
        self.base, self.size = base & 0xFFFFFFFF, len(data) & ~3
        self.end = self.base + self.size
        self.words = struct.unpack(f'>{self.size // 4}I', data[:self.size])
        self._cache = {}

    def __contains__(self, a):
        return self.base <= a < self.end

    def word(self, a):
        return self.words[(a - self.base) >> 2] if a in self and not a & 3 else None

    def insn(self, a):
        if a not in self._cache:
            w = self.word(a)
            self._cache[a] = None if w is None else decode(w, a)
        return self._cache[a]


class Function:
    __slots__ = ('start', 'insns', 'blocks', 'calls', 'tails', 'tables', 'why', 'bad', 'unknown_jumps')

    def __init__(self, start, why):
        self.start, self.why = start, why
        self.insns = set()         # addresses of its instructions (delay slots included)
        self.blocks = {start}      # addresses where a block starts: branch targets and return points
        self.calls, self.tails = set(), set()
        self.tables = {}           # jr address -> its targets
        self.unknown_jumps = []    # jr of a register whose targets aren't known
        self.bad = None            # why it can't be code

    @property
    def end(self):
        return max(self.insns) + 4


def _writes(i):
    """The general register an instruction writes, or 0."""
    return (i.writes | i.delayed).bit_length() - 1 if i.writes | i.delayed else 0


def jump_table(code, jr, start):
    """The targets of `jr reg` when it is a compiler's switch: lw reg, lo(hi + index * 4). None if it isn't.
    start: the function's; the search goes back from the jump to at most there."""
    want, reg = 'load', code.insn(jr).rs
    lo = hi = None
    parts, bound = set(), None
    a = jr
    for _ in range(40):
        a -= 4
        i = code.insn(a) if a >= start else None
        if i is None:
            break
        if want == 'load' and _writes(i) == reg:
            if i.op != 'lw':
                return None
            lo, parts, want = i.imm, {i.rs}, 'base'
        elif want == 'base' and _writes(i) in parts:
            r = _writes(i)
            if i.op in ('addu', 'daddu'):
                parts = parts - {r} | {i.rs, i.rt}
            elif i.op == 'lui':
                hi = i.uimm << 16 if hi is None else hi
                parts.discard(r)
            elif i.op == 'addiu' and i.rs != 0:
                lo += i.imm
                parts = parts - {r} | {i.rs}
            else:
                parts.discard(r)      # the index: sll, or a load of it
        if i.op == 'sltiu' and bound is None and 0 < i.imm < 2048:
            bound = i.imm
    if lo is None or hi is None:
        return None
    table = (hi + lo) & 0xFFFFFFFF
    targets = []
    for n in range(bound or 2048):
        t = code.word(table + n * 4)
        if t is None or t & 3 or t not in code or code.insn(t) is None:
            if bound:
                return None
            break
        # without a known length: stop at a word that points far away
        if bound is None and abs(t - jr) > 0x8000:
            break
        targets.append(t)
    return (table, targets) if targets else None


def trace(code, start, why, starts=()):
    """Follows one function from its start. `starts`: the known functions. `j` serves for jumps inside a function
    and for calls in its last line: inside means before the next known function."""
    f = Function(start, why)
    limit = min((s for s in starts if s > start), default=code.end)
    todo = [start]
    done = set()
    while todo:
        a = todo.pop()
        while a not in done:
            i = code.insn(a)
            if i is None:
                f.bad = f'no instruction at {a:08X}'
                return f
            if a != start and a in starts:
                f.tails.add(a)
                break
            done.add(a)
            f.insns.add(a)
            if i.flow in (None, 'sync') or i.op == 'syscall':
                if i.flow == 'sync':
                    f.blocks.add(a + 4)
                a += 4
                continue
            if i.flow in ('eret', 'trap'):     # `break` ends a path: compilers put it after a checked division,
                if i.op == 'break':            # where the program goes on, and at places never reached
                    f.blocks.add(a + 4)
                    a += 4
                    continue
                break
            slot = code.insn(a + 4)
            if slot is None or slot.flow not in (None, 'sync', 'trap'):
                f.bad = f'no usable delay slot at {a + 4:08X}'
                return f
            f.insns.add(a + 4)
            after = a + 8
            always = i.flow == 'branch' and vr4300.condition(i) == '1' and not i.writes
            if i.flow == 'branch':
                if i.target not in code:
                    f.bad = f'branch out of the piece at {a:08X}'
                    return f
                if i.writes:
                    f.calls.add(i.target)
                else:
                    f.blocks.add(i.target)
                    todo.append(i.target)
                if always:
                    break
                f.blocks.add(after)
            elif i.flow in ('call', 'call_reg'):
                if i.target is not None:
                    f.calls.add(i.target)
                f.blocks.add(after)
            elif i.flow == 'jump':
                t = i.target
                if start <= t < limit and code.insn(t) is not None:
                    f.blocks.add(t)
                    todo.append(t)
                else:
                    f.tails.add(t)
                break
            else:                               # jr
                if i.rs != 31:
                    table = jump_table(code, a, start)
                    if table:
                        f.tables[a] = table
                        f.blocks.update(table[1])
                        todo.extend(table[1])
                    else:
                        f.unknown_jumps.append(a)
                break
            a = after
    if not f.insns:
        f.bad = f.bad or 'empty'
    f.blocks &= f.insns
    return f


def address_constants(code, insns):
    """Addresses the code builds with lui + addiu/ori (a function pointer, a table)."""
    out = set()
    his = {}
    last = None
    for a in sorted(insns):
        if last is not None and a != last + 4:
            his = {}
        last = a
        i = code.insn(a)
        if i.op == 'lui':
            his[i.rt] = i.uimm << 16
        elif i.op == 'addiu' and i.rs in his:
            out.add((his[i.rs] + i.imm) & 0xFFFFFFFF)
            if i.rt != i.rs:
                his.pop(i.rt, None)
            else:
                his.pop(i.rs)
        elif _writes(i) in his:
            his.pop(_writes(i))
    return out


def find_functions(code, entries, gaps=True, stop=None):
    """{start: Function} reachable from the entries, then by addresses taken, then in the gaps between them.
    entries: {address: why}. stop: an address where code surely ends."""
    funcs, todo, rejected = {}, dict(entries), set()
    limit = stop or code.end

    def run():
        while todo:
            start = min(todo)
            why = todo.pop(start)
            if start in funcs or start in rejected or start not in code or start & 3 or start >= limit:
                continue
            starts = set(funcs) | set(todo)
            f = trace(code, start, why, starts)
            if f.bad:
                # a direct call is sure to be a function, even when it can't be followed to its end
                rejected.add(start)
                continue
            funcs[start] = f
            for t in f.calls | f.tails:
                if t not in funcs and t not in rejected:
                    todo.setdefault(t, 'call')

    def covered():
        s = set()
        for f in funcs.values():
            s |= f.insns
        return s

    run()
    while True:
        have = covered()
        new = {}
        for f in list(funcs.values()):
            for t in address_constants(code, f.insns):
                if t in code and not t & 3 and t < limit and t not in have and t not in rejected and _looks_like_start(code, t, have):
                    new[t] = 'address taken'
        if not new and gaps and have:
            # the first instruction after a finished function
            runs = sorted(have)
            for prev, nxt in zip(runs, runs[1:] + [None]):
                if nxt == prev + 4:
                    continue
                a = prev + 4
                while a in code and a < limit and code.word(a) == 0 and (nxt is None or a < nxt):
                    a += 4
                if a in code and a < limit and a not in have and a not in rejected and (nxt is None or a < nxt):
                    if _looks_like_start(code, a, have):
                        new[a] = 'gap'
                    else:
                        rejected.add(a)
        if not new:
            break
        before = len(funcs), len(rejected)
        todo.update(new)
        run()
        if (len(funcs), len(rejected)) == before:
            break
    _split(code, funcs)
    return funcs


def unlikely(i):
    """Instructions compilers don't write into games: seeing one says "this is data". `teq x, zero, 7` is a
    compiler's check for a division by zero."""
    if i.row.form == 's,imm' or i.op in ('tge', 'tgeu', 'tlt', 'tltu', 'teq', 'tne'):
        return not (i.op == 'teq' and i.word >> 6 & 0x3FF in (6, 7))
    return i.op in ('syscall', 'lld', 'scd', 'll', 'sc')


def _looks_like_start(code, a, have):
    """Whether unreached words at `a` follow the end of a function and read as one."""
    p = a - 4
    while p in code and code.word(p) == 0 and p not in have:
        p -= 4
    if p in code and p not in have and code.insn(p - 4 if p - 4 in code else p) is None:
        return False
    f = trace(code, a, '')
    if f.bad or len(f.insns) < 2:
        return False
    # Data often decodes as something. Real functions end in a return or a jump, and don't use odd instructions.
    words = [code.word(x) for x in f.insns]
    if all(w == 0 for w in words[:2]) or len(set(words)) * 4 < len(words):
        return False
    odd = any(unlikely(code.insn(x)) for x in f.insns)
    ends = any(code.insn(x).flow in ('jump_reg', 'eret', 'jump') for x in f.insns)
    return ends and not odd


def _split(code, funcs):
    """A function that ran into a later-found one is followed again, so that no instruction has two owners."""
    starts = set(funcs)
    for s in sorted(funcs):
        f = funcs[s]
        if any(t != s and t in f.insns for t in starts):
            g = trace(code, s, f.why, starts)
            if not g.bad:
                funcs[s] = g


# ---------------------------------------------------------------- C output
class _Ctx:
    leave = ''


def _pc(a):
    return f'0x{(a - 0x100000000 if a & 0x80000000 else a) & 0xFFFFFFFFFFFFFFFF:X}ull'


def emit_function(code, f, name):
    """The C function `name` for f: void name(N64Cpu* s). It enters at s->pc, which must be one of f.blocks."""
    out = [f'/* {f.start:08X}..{f.end:08X}, found by: {f.why} */', f'static void {name}(N64Cpu* s)', '{',
           '    uint64_t at;', '    switch ((uint32_t)s->pc)', '    {']
    blocks = sorted(f.blocks)
    for b in blocks:
        out.append(f'    case 0x{b:08X}u: goto L_{b:08X};')
    out += ['    default: s->need_interp = 1; return;', '    }']
    ctx = _Ctx()
    emitted = set()

    def cost(i):
        return 1 + vr4300.EXTRA_CYCLES.get(i.op, 0)

    def one(i, left, delay):
        """An instruction with the way out when it faults. left: the cycles of the block after it."""
        ctx.leave = f'{{ at = N64_FAULT_AT(0x{i.pc:08X}u, {delay}, {left}); goto fault; }}'
        t = vr4300.emit(i, ctx)
        return f'    {t}  /* {i.pc:08X} {text(i)} */' if t else f'    /* {i.pc:08X} {text(i)} */'

    def go(target):
        if target in f.blocks:
            return f'goto L_{target:08X};'
        return f'{{ s->pc = {_pc(target)}; return; }}'

    for b in blocks:
        # the block's instructions, up to its control flow or the next block
        body, a, last = [], b, None
        while True:
            i = code.insn(a)
            body.append(i)
            if i.flow in ('branch', 'jump', 'call', 'jump_reg', 'call_reg', 'eret'):
                last = i
                break
            if i.flow == 'sync':
                last = i
                break
            a += 4
            if a in f.blocks or a not in f.insns:
                break
        slot = code.insn(last.pc + 4) if last is not None and last.has_slot else None
        parts = body + ([slot] if slot else [])
        emitted.update(i.pc for i in parts)
        total = sum(cost(i) for i in parts)
        out.append(f'L_{b:08X}:')
        out.append(f'    if (N64_UNLIKELY(s->budget <= 0 || s->stop)) {{ s->pc = {_pc(b)}; return; }}')
        needs = []
        if any(i.op in vr4300.SIXTY_FOUR for i in parts):
            needs.append('!n64_kernel(s)')
        if any(i.row.cop == 1 for i in parts):
            needs.append('!(s->status & N64_ST_CU1)')
        if any(i.row.cop == 0 for i in parts):
            needs.append('!n64_kernel(s)')
        if needs:
            out.append(f'    if (N64_UNLIKELY({" || ".join(dict.fromkeys(needs))})) {{ s->pc = {_pc(b)}; s->need_interp = 1; return; }}')
        out.append(f'    s->budget -= {total};')
        left = total
        for i in body:
            left -= cost(i)
            if i is last and i.flow != 'sync':
                break
            out.append(one(i, left, 0))
        if last is None:
            out.append('    ' + go(a))
            continue
        i = last
        if i.flow == 'sync':                     # what comes next may have changed: an interrupt let in, a page, new code
            out.append(f'    s->pc = {_pc(i.pc + 4)}; return;')
            continue
        if i.flow == 'eret':
            out.append('    n64_eret(s); return;')
            continue
        after = i.pc + 8
        slot_text = one(slot, 0, 1)
        note = f'  /* {i.pc:08X} {text(i)} */'
        if i.flow == 'branch':
            cond = vr4300.condition(i)
            if i.likely:
                link = f' s->r[31] = {_pc(after)};' if i.writes else ''
                out.append(f'    {{ int yes = {cond};{link}{note}')
                out.append(f'    if (!yes) {{ s->budget += {cost(slot)}; {go(after)} }} }}')
                out.append(slot_text)
                out.append('    ' + go(i.target))
            elif cond == '1' and not i.writes:
                out.append(f'    {note.strip()}')
                out += [slot_text, '    ' + go(i.target)]
            else:
                link = f' s->r[31] = {_pc(after)};' if i.writes else ''
                out.append(f'    {{ int yes = {cond};{link}{note}')
                out.append('    ' + slot_text.strip())
                out.append(f'    if (yes) {go(i.target)}')
                out.append(f'    }} {go(after)}')
        elif i.flow in ('jump', 'call'):
            if i.writes:
                out.append(f'    s->r[31] = {_pc(after)};{note}')
            else:
                out.append(f'    {note.strip()}')
            out += [slot_text, '    ' + go(i.target)]
        else:                                    # jr, jalr
            out.append(f'    {{ uint64_t to = {vr4300.reg(i.rs)};{note}')
            if i.writes:
                out.append(f'    s->r[{_writes(i)}] = {_pc(after)};')
            out.append('    ' + slot_text.strip())
            if i.pc in f.tables:
                out.append('    switch ((uint32_t)to) {')
                out += [f'    case 0x{t:08X}u: goto L_{t:08X};' for t in sorted(set(f.tables[i.pc][1])) if t in f.blocks]
                out.append('    default: break; }')
            out.append('    s->pc = to; return; }')
    if any('goto fault;' in line for line in out):
        out += ['fault:', '    n64_leave_fault(s, at);']
    else:
        out[out.index('    uint64_t at;')] = ''
    out.append('}')
    return '\n'.join(out) + '\n'


if __name__ == '__main__':
    if not 2 <= len(sys.argv) <= 3 or sys.argv[1] in ('-h', '--help'):
        sys.exit(__doc__)
    found = decode(int(sys.argv[1], 16), int(sys.argv[2], 16) if len(sys.argv) > 2 else 0)
    print('reserved instruction' if found is None else text(found))
