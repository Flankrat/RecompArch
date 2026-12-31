# SPDX-License-Identifier: GPL-3.0-or-later
"""Finds SuperH code: from entry points to functions, blocks, literal pools and switch tables.

The console describes its memory with an object that has:
  arch              isa.SH2 or isa.SH4
  read(addr, size)  the value of 1, 2 or 4 bytes of the program's image, zero-extended, in the
                    console's byte order; None where the image has nothing
  fixed(addr)       optional: whether those bytes can never change while the game runs (default:
                    yes). Only such words are followed as code addresses or switch tables.

find(console, entries) -> {start: Function}. A Function is what can be reached from its start
without a call; functions reached by calls whose address is known are found too.

SuperH code reaches everything through constants stored between the functions ("literal pools"): a
call is `mov.l @(disp,PC),R3; jsr @R3`. So following code means knowing what a register holds: the
walk carries known constants along each path, and a switch as "a value read from a table at A".
What it can't work out is left to the interpreter and noted in `unknown`. pointers() then looks for
functions that only a table in the data leads to.
"""
from collections import namedtuple

from . import isa

Block = namedtuple('Block', 'start end insns words')     # insns: [(address, Insn or None)]
Table = namedtuple('Table', 'base size signed shift add')   # value read from a table, then << and +


class Function:
    def __init__(self, start, arch):
        self.start, self.arch = start, arch
        self.first = start          # lowest and highest address used (code, literal pools, switch tables; the
        self.end = start            # end not included). first can lie below start: a branch back to a shared ending
        self.blocks = {}            # start -> Block
        self.calls = set()          # known addresses it calls
        self.switches = {}          # address of a BRAF/JMP -> its targets
        self.tail_jumps = set()     # known addresses it jumps to outside itself
        self.unknown = set()        # addresses of jumps and calls whose target isn't known


def _track(regs, insn, pc, console):
    """What the registers hold after `insn`: regs maps a register to an int or a Table."""
    r, new = insn.row.name, {}
    n, m = insn.n, insn.m
    fixed = getattr(console, 'fixed', lambda a: True)

    def load(addr, size, signed):
        v = console.read(addr, size) if fixed(addr) else None
        return None if v is None else (isa.sign(v, size * 8) if signed else v) & 0xFFFFFFFF

    size = {'b': 1, 'w': 2, 'l': 4}.get(r[4:5], 0)
    if r == 'mov #imm,Rn':
        new[n] = isa.sign(insn.i, 8) & 0xFFFFFFFF
    elif r == 'mov.l @(disp,PC),Rn':
        new[n] = load((pc + 4 & ~3) + insn.d * 4, 4, False)
    elif r == 'mov.w @(disp,PC),Rn':
        new[n] = load(pc + 4 + insn.d * 2, 2, True)
    elif r == 'mova @(disp,PC),R0':
        new[0] = (pc + 4 & ~3) + insn.d * 4
    elif r == 'mov Rm,Rn':
        new[n] = regs.get(m)
    elif r.endswith('@(R0,Rm),Rn') and r.startswith('mov.'):
        base = regs.get(0) if isinstance(regs.get(0), int) else regs.get(m)
        if isinstance(base, int):
            new[n] = Table(base, size, size < 4, 0, 0)
    elif r in ('mov.b @Rm,Rn', 'mov.w @Rm,Rn', 'mov.l @Rm,Rn') and isinstance(regs.get(m), tuple) and regs[m][0] == 'index':
        new[n] = Table(regs[m][1], size, size < 4, 0, 0)
    elif r in ('extu.b Rm,Rn', 'extu.w Rm,Rn') and isinstance(regs.get(m), Table):
        if regs[m].size == (1 if r[5] == 'b' else 2):
            new[n] = regs[m]._replace(signed=False)
    elif r in ('shll Rn', 'shll2 Rn') and isinstance(regs.get(n), Table) and not regs[n].add:
        new[n] = regs[n]._replace(shift=regs[n].shift + (2 if r == 'shll2 Rn' else 1))
    elif r == 'add #imm,Rn' and isinstance(regs.get(n), int):
        new[n] = (regs[n] + isa.sign(insn.i, 8)) & 0xFFFFFFFF
    elif r == 'add Rm,Rn':
        a, b = regs.get(n), regs.get(m)
        if isinstance(a, Table) and n == m and not a.add:
            new[n] = a._replace(shift=a.shift + 1)
        elif isinstance(a, int) and isinstance(b, int):
            new[n] = (a + b) & 0xFFFFFFFF
        elif isinstance(a, Table) and isinstance(b, int):
            new[n] = a._replace(add=(a.add + b) & 0xFFFFFFFF)
        elif isinstance(b, Table) and isinstance(a, int):
            new[n] = b._replace(add=(b.add + a) & 0xFFFFFFFF)
        elif isinstance(a, int) != isinstance(b, int):       # table address + something unknown
            new[n] = ('index', a if isinstance(a, int) else b)
    out = {k: v for k, v in regs.items() if k not in isa.registers(insn)[1]}
    out.update((k, v) for k, v in new.items() if v is not None)
    return out


def _limit(insn, regs):
    """`cmp/hi Rm,Rn` and `cmp/hs Rm,Rn` with a known Rm: how many values Rn can have below it."""
    if insn.row.name in ('cmp/hi Rm,Rn', 'cmp/hs Rm,Rn') and isinstance(regs.get(insn.m), int):
        return regs[insn.m] + (1 if insn.row.name == 'cmp/hi Rm,Rn' else 0)
    return None


def _switch_targets(table, origin, limit, console):
    """The addresses a switch can go to. Tables lie before the code they lead to, so without a
    known length the table ends where its nearest target begins."""
    targets, k = [], 0
    end = 0xFFFFFFFF
    while k < (limit if limit is not None else 1024):
        at = table.base + k * table.size
        if limit is None and at >= end:
            break
        v = console.read(at, table.size) if getattr(console, 'fixed', lambda a: True)(at) else None
        if v is None:
            break
        if table.signed:
            v = isa.sign(v, table.size * 8)
        t = ((v << table.shift) + table.add + origin) & 0xFFFFFFFF
        if t & 1 or console.read(t, 2) is None:
            if limit is not None:
                return None           # not a table after all
            break
        targets.append(t)
        if t > table.base:
            end = min(end, t)
        k += 1
    return targets or None


def _walk(console, start, others):
    func = Function(start, console.arch)
    code = {}             # address -> (Insn or None, word)
    leaders, edges = {start}, {}
    work = [(start, {}, None)]
    seen = {}
    while work:
        pc, regs, limit = work.pop()
        old = seen.get(pc)
        if old is not None:           # keep only what every way in agrees on; go again if less
            both = {k: v for k, v in regs.items() if old[0].get(k) == v}
            lim = limit if limit == old[1] else None
            if both == old[0] and lim == old[1]:
                continue
            regs, limit = both, lim
        seen[pc] = (dict(regs), limit)
        leaders.add(pc)
        while True:
            word = console.read(pc, 2)
            if word is None:
                edges[pc] = ()
                break
            insn = isa.decode(word, console.arch)
            code[pc] = (insn, word)
            func.first, func.end = min(func.first, pc), max(func.end, pc + 2)
            if insn is None:
                edges[pc] = ()
                break
            r = insn.row
            if r.name.startswith('mov.') and '(disp,PC)' in r.name:      # its literal belongs to it
                size = 4 if r.name[4] == 'l' else 2
                at = (pc + 4 & ~3) + insn.d * 4 if size == 4 else pc + 4 + insn.d * 2
                func.end = max(func.end, at + size)
            new_limit = _limit(insn, regs)
            before = regs
            if new_limit is not None:
                limit = new_limit
            if r.flow == isa.SEQ:
                regs = _track(regs, insn, pc, console)
                pc += 2
                if pc in seen or 'sr' in r.flags:
                    work.append((pc, regs, limit))
                    break
                continue
            after = pc + (4 if r.delayed else 2)
            if r.delayed:
                w = console.read(pc + 2, 2)
                if w is None:
                    edges[pc] = ()
                    break
                slot = isa.decode(w, console.arch)
                code[pc + 2] = (slot, w)
                func.end = max(func.end, pc + 4)
                if slot is not None and slot.row.flow == isa.SEQ:
                    regs = _track(regs, slot, pc + 2, console)
            target = isa.branch_target(insn, pc)
            if r.flow in (isa.JUMPR, isa.CALLR):
                v = before.get(insn.m)
                origin = pc + 4 if r.name in ('braf Rm', 'bsrf Rm') else 0
                if isinstance(v, int):
                    target = (v + origin) & 0xFFFFFFFF
                elif isinstance(v, Table) and r.flow == isa.JUMPR:
                    targets = _switch_targets(v, origin, limit, console)
                    if targets:
                        func.switches[pc] = targets
                        func.first = min(func.first, v.base)
                        for k in range(len(targets)):
                            func.end = max(func.end, v.base + (k + 1) * v.size)
                        work += [(t, regs, None) for t in set(targets)]
            kept = {k: v for k, v in regs.items() if k >= 8}      # a call may change R0-R7
            if r.flow in (isa.CALL, isa.CALLR):
                if target is None:
                    func.unknown.add(pc)
                else:
                    func.calls.add(target)
                work.append((after, kept, None))
            elif r.flow == isa.COND:
                work += [(after, regs, limit), (target, regs, limit)]
            elif r.flow in (isa.JUMP, isa.JUMPR):
                if target is not None:
                    if target in others and target != start:
                        func.tail_jumps.add(target)
                    elif r.flow == isa.JUMPR and not start <= target < start + 0x10000:
                        func.tail_jumps.add(target)
                    else:
                        work.append((target, regs, limit))
                elif pc not in func.switches:
                    func.unknown.add(pc)
            elif r.flow in (isa.TRAP, isa.STOP):
                work.append((after, kept, None))
            break
    # cut the code into blocks at every address something jumps to
    for start_pc in sorted(leaders):
        insns, words, pc = [], [], start_pc
        while pc in code:
            insn, word = code[pc]
            insns.append((pc, insn))
            words.append(word)
            pc += 2
            if insn is None:
                break
            if insn.row.flow != isa.SEQ:
                if insn.row.delayed:
                    if pc not in code:
                        insns.pop()
                        words.pop()
                        break
                    insns.append((pc, code[pc][0]))
                    words.append(code[pc][1])
                    pc += 2
                break
            if pc in leaders:
                break
        if insns:
            func.blocks[start_pc] = Block(start_pc, pc, insns, words)
    return func


def find(console, entries):
    """Every function reachable from `entries` through known calls."""
    known, todo, out = set(entries), sorted(set(entries)), {}
    while todo:
        start = todo.pop()
        if start in out or start & 1 or console.read(start, 2) is None:
            continue
        func = _walk(console, start, known)
        out[start] = func
        for t in func.calls | func.tail_jumps:
            if t not in known:
                known.add(t)
                todo.append(t)
    return out


def pointers(console, first, last, functions):
    """Addresses of code nothing calls directly: words of [first, last) that point into the same
    range at something that reads as a whole function (every path decodes; one returns or jumps on
    to a known function). Finds tables of functions and callbacks; pass them to find() as more
    entries. A wrong guess costs a little space, never correctness: code runs only when the game
    goes to exactly that address.

    Every instruction is looked at once, however many pointers lead over it. Data that reads as one long
    piece of code can hold thousands of such pointers, and find() would write that piece out for each:
    past a limit only those are kept that no other found code just runs into."""
    inside = {pc for f in functions.values() for b in f.blocks.values() for pc, _ in b.insns}
    wanted = set()
    for at in range(first + 3 & ~3, last - 3, 4):
        v = console.read(at, 4)
        if v is not None and not v & 1 and first <= v < last and v not in inside:
            wanted.add(v)
    # everything they lead to: address -> the addresses after it
    after, wrong, ends, runs_into = {}, set(), set(), set()
    work = list(wanted)
    while work:
        pc = work.pop()
        if pc in after:
            continue
        after[pc] = ()
        word = console.read(pc, 2) if first <= pc and pc + 2 <= last else None
        insn = isa.decode(word, console.arch) if word is not None else None
        if insn is None:
            wrong.add(pc)
            continue
        r = insn.row
        if r.name.startswith('mov.') and '(disp,PC)' in r.name:
            size = 4 if r.name[4] == 'l' else 2
            if ((pc + 4 & ~3) + insn.d * 4 if size == 4 else pc + 4 + insn.d * 2) + size > last:
                wrong.add(pc)
        if r.delayed:
            slot = console.read(pc + 2, 2) if pc + 4 <= last else None
            if slot is None or isa.decode(slot, console.arch) is None:
                wrong.add(pc)
                continue
        follows, target = pc + (4 if r.delayed else 2), isa.branch_target(insn, pc)
        if r.flow in (isa.RET, isa.JUMPR) or (r.flow == isa.JUMP and target in functions):
            ends.add(pc)              # (a jump to a register: a switch or a jump to another function)
        elif r.flow == isa.JUMP:
            after[pc] = (target,)
        else:
            after[pc] = (follows, target) if r.flow == isa.COND else (follows,)
            runs_into.add(follows)
        work += after[pc]
    before = {}
    for pc, others in after.items():
        for t in others:
            before.setdefault(t, []).append(pc)

    def leading_to(goals):
        seen, work = set(goals), list(goals)
        while work:
            for pc in before.get(work.pop(), ()):
                if pc not in seen:
                    seen.add(pc)
                    work.append(pc)
        return seen

    out, left = [], 65536 + 2 * (last - first)        # instructions find() may write more than once
    for v in sorted((wanted & leading_to(ends)) - leading_to(wrong)):
        if left <= 0 and v in runs_into:
            continue
        out.append(v)
        seen, work = {v}, [v]
        while work and left > 0:
            left -= 1
            for t in after[work.pop()]:
                if t not in seen:
                    seen.add(t)
                    work.append(t)
    return out


def coverage(functions, first, last):
    """How many bytes of [first, last) are decoded instructions (each counted once)."""
    seen = set()
    for f in functions.values():
        covered = getattr(f, 'covered', None)       # (blood_superh.py's functions know it without their instructions)
        if covered:
            seen.update(pc for pc in covered() if first <= pc < last)
            continue
        for b in f.blocks.values():
            seen.update(pc for pc, insn in b.insns if insn is not None and first <= pc < last)
    return len(seen) * 2
