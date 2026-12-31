#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Finds functions, calls, branches and jump tables in N64 programs.

flow.py's finder starts at addresses it is given and looks for the usual first instruction in between.
This one is built on it for programs in which an address says little (requirement 7): it follows a
function until every way through it has left, and takes what comes next for the next function. DESIGN.md
has the reasons. flow.py itself is unchanged; the results have the same form:

  prog = N64Program(VR4300, [flow.Piece(address, data)], [start]).find()
  prog.functions       [flow.Function]; .span(f) gives (start, end)
  prog.tables          {address of the jump: Table}
  prog.unknown_jumps   [address]: register jumps whose targets nobody knows
  prog.code_end        where the last function ends

  python n64_finder.py code.bin --base 80010000 [--entry 80010000] [--little] [--tables]
"""
import argparse
import bisect
import heapq
import os
import sys

if __package__ in (None, ''):
    sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    from mips import flow, isa, vr4300
else:
    from . import flow, isa, vr4300

M32 = 0xFFFFFFFF
SP, RA = 29, 31
RETURN = 0x03E00008                    # jr ra
RAM = 0x80000000, 0x80800000           # what a call can reach outside its own piece: 8 MiB at most


def looks_written(i):
    """Whether a compiler or assembler may have written this instruction (None: no instruction)."""
    if i is None or not vr4300.written_by_compiler(i):
        return False
    form = i.row.form
    if i.word and form not in ('jr', 'jalr') and not i.row.cop:
        to = i.rd if form == 'd' or form[:2] == 'd,' else i.rt
        if (form in ('d', 't,uimm') or form[:2] in ('d,', 't,') or form.startswith('load')) and to == 0:
            return False        # a result nobody can see
    # a word or doubleword at an odd distance from a pointer
    return not (i.mem and i.imm % i.mem[0] and i.op[2:] not in ('l', 'r'))


class Table:
    """A jump table: where it lies, its targets in order, and whether its length was proven by a
    comparison (or only read as far as it made sense; None: one word of something unknown)."""
    __slots__ = ('at', 'targets', 'proven', 'size')

    def __init__(self, at, targets, proven, size=4):
        self.at, self.targets, self.proven, self.size = at, tuple(targets), proven, size

    @property
    def end(self):
        return self.at + self.size * len(self.targets)

    def __repr__(self):
        return f'Table({self.at:08x}, {len(self.targets)}{"" if self.proven else "?"})'


# ---- running a function on values instead of numbers ------------------------------------------------
# A value is a tuple:
#   ('const', n)              the number n
#   ('stack', n)              the stack pointer at the function's start plus n
#   ('times', x, k)           the unknown x, shifted left by k; k = 0 is x itself
#   ('place', n, x, k)        n plus that
#   ('entry', n, x, size)     the word (or doubleword) loaded from there
#   ('entry', n, None, size, a)  the word the load at a brought from n itself: one entry, or just a variable
#   ('below', x, n)           1 when x < n (without sign), else 0
#   ('from', x, n)            1 when x >= n, else 0
#   ('lost', a)              what the call at a left in the return address register
# An unknown's name is where it was made: (address, register), or (block, register, 'meets') where two
# ways met with different values.
ZERO = ('const', 0)
# registers a called function gives back as they were
KEPT = frozenset([0, *range(16, 24), 28, SP, 30])
ADDS = {'addu', 'daddu', 'add', 'dadd'}
ADDS_NUMBER = {'addiu', 'daddiu', 'addi', 'daddi'}
SHIFTS = {'sll': 0, 'dsll': 0, 'dsll32': 32}


def unknown(*name):
    return ('times', name, 0)


def as_index(v):
    """A variable's value taken as an unknown number, so that it can be compared and lead into a table."""
    return unknown('loaded', v[4], v[1]) if v[0] == 'entry' and v[2] is None else v


def renamed(a, b, names):
    """What two values that differ have in common when they say the same about two unknowns that have one new name
    from here on, or None: x < 9 on one way and y < 9 on the other is z < 9."""
    if a[0] != b[0] or a[0] not in ('below', 'from', 'times', 'place', 'entry'):
        return None
    at = 2 if a[0] in ('place', 'entry') else 1
    z = names.get((a[at], b[at]))
    return a[:at] + (z,) + a[at + 1:] if z is not None and a[:at] + a[at + 1:] == b[:at] + b[at + 1:] else None


def add(a, b):
    """The sum of two values, or None when it has no form of its own."""
    if a[0] != 'const':
        a, b = b, a
    if a[0] != 'const':
        return None
    if b[0] == 'const':
        return ('const', a[1] + b[1] & M32)
    if a[1] == 0 and b[0] not in ('below', 'from'):
        return b
    if b[0] == 'stack':
        return ('stack', b[1] + ((a[1] ^ 0x80000000) - 0x80000000))
    if b[0] == 'times':
        return ('place', a[1], b[1], b[2])
    if b[0] == 'place':
        return ('place', a[1] + b[1] & M32, b[2], b[3])
    return None


class State:
    """What the registers hold, what the function put into its stack frame, and the limits known for
    unknowns: {x: (n, exact)}, x < n; `exact` when a comparison says so, not only a mask."""
    __slots__ = ('regs', 'limits', 'frame')

    def __init__(self, regs, limits, frame):
        self.regs, self.limits, self.frame = regs, limits, frame

    @classmethod
    def first(cls, start):
        regs = [unknown(start, n, 'given') for n in range(32)]
        regs[0], regs[SP] = ZERO, ('stack', 0)
        return cls(regs, {}, {})

    def copy(self):
        return State(self.regs[:], dict(self.limits), dict(self.frame))

    def meet(self, other, block):
        """Keeps what both agree on; True when that changed anything."""
        changed = False
        differ = [(n, a, b) for n, (a, b) in enumerate(zip(self.regs, other.regs)) if a != b]
        names = {}
        for n, a, b in differ:
            a, b = as_index(a), as_index(b)
            if a[0] == b[0] == 'times' and a[2] == b[2] == 0:
                names.setdefault((a[1], b[1]), (block, n, 'meets'))
        limits = {}                 # what holds for both unknowns holds for the new one
        for (x, y), z in names.items():
            one, two = self.limits.get(x), other.limits.get(y)
            limits[z] = (max(one[0], two[0]), one[1] and two[1]) if one and two else None
        for n, a, b in differ:
            both = renamed(a, b, names)
            if both is None:
                both = unknown(block, n, 'meets')
                limits[both[1]] = None      # (also when an earlier round had one)
            if a != both:
                self.regs[n] = both
                changed = True
        for z, most in limits.items():
            if most and self.limits.get(z) != most:
                self.limits[z] = most
                changed = True
        for x in list(self.limits):
            most = limits[x] if x in limits else other.limits.get(x)
            if most is None:
                del self.limits[x]
                changed = True
            elif most > self.limits[x]:
                self.limits[x] = most
                changed = True
        for n in list(self.frame):
            if other.frame.get(n) != self.frame[n]:
                del self.frame[n]
                changed = True
        return changed

    def run(self, i, made=None):
        """The instruction's effect. `made`: collects the addresses instructions put together."""
        regs, o = self.regs, i.op
        if i.mem and i.mem[2] and regs[i.rs][0] == 'stack':
            at = regs[i.rs][1] + i.imm
            if o in ('sw', 'sd'):
                self.frame.pop(at, None)
                self.frame[at] = regs[i.rt]
                if len(self.frame) > 256:           # (the oldest is forgotten)
                    del self.frame[next(iter(self.frame))]
            else:
                self.frame.pop(at & ~3, None)
        if not i.writes | i.delayed:
            return
        form = i.row.form
        s, t = regs[i.rs], regs[i.rt]
        v = None
        if o == 'lui':
            v = ('const', i.uimm << 16)
        elif o in ADDS_NUMBER:
            v = add(s, ('const', i.imm & M32)) if s[0] != 'times' or i.imm == 0 else None
            if made is not None and v and v[0] == 'const' and s != ZERO:
                made.append(v[1])
        elif o in ADDS:
            v = add(s, t)
        elif o == 'ori':
            if s[0] == 'const':
                v = ('const', s[1] | i.uimm)
                if made is not None and s != ZERO:
                    made.append(v[1])
            elif i.uimm == 0:
                v = s
        elif o == 'or':
            v = s if t == ZERO else t if s == ZERO else None
        elif o in SHIFTS:
            by = i.sa + SHIFTS[o]
            t = as_index(t)
            if t[0] in ('below', 'from') and by:
                # (GCC takes the answer of a comparison for an index. It is 0 or 1, but the table goes on, with
                # cases nothing reaches that belong to the function all the same: so this is no limit)
                x = i.pc, i.rd, 'answer'
                v = 'times', x, by
                self.limits.pop(x, None)
            elif t[0] == 'times':
                v = ('times', t[1], t[2] + by)
            elif t[0] == 'const' and by < 32:
                v = ('const', t[1] << by & M32)
            elif by == 0:
                v = t
        elif o in ('dsrl32', 'dsra32', 'dsrl', 'dsra') and t[0] == 'times':
            by = i.sa + (32 if o.endswith('32') else 0)
            if t[2] >= 32 and t[2] >= by:      # the pair that clears or copies the upper half
                v = ('times', t[1], t[2] - by)
        elif o in ('sltiu', 'sltu'):
            if o == 'sltiu':
                t = ('const', i.imm) if i.imm > 0 else None
            s, t = as_index(s), t and as_index(t)
            if t and t[0] == 'const' and s[0] == 'times' and s[2] == 0:
                v = ('below', s[1], t[1])
            elif t and s[0] == 'const' and t[0] == 'times' and t[2] == 0:
                v = ('from', t[1], s[1] + 1)
        elif o == 'xori' and i.uimm == 1 and s[0] in ('below', 'from'):
            v = ('from' if s[0] == 'below' else 'below', s[1], s[2])
        elif o in ('lw', 'ld') and s[0] == 'const' and s != ZERO:
            v = ('entry', s[1] + i.imm & M32, None, i.mem[0], i.pc)
            self.limits.pop(as_index(v)[1], None)
        elif o in ('lw', 'ld') and s[0] == 'stack':
            v = self.frame.get(s[1] + i.imm)
        elif o in ('lw', 'lwu', 'ld') and s[0] == 'place' and s[3] == (3 if o == 'ld' else 2):
            v = ('entry', s[1] + i.imm & M32, s[2], i.mem[0])
        if v is None:
            for n in (i.rd if form[0] == 'd' else i.rt,):
                v = unknown(i.pc, n)
                self.limits.pop(v[1], None)
                if o == 'andi':
                    self.limits[v[1]] = i.uimm + 1, False
                    if len(self.limits) > 64:
                        del self.limits[next(iter(self.limits))]
        if form == 'jalr' or form.endswith('link'):
            return      # (called() does it)
        n = i.rd if form[0] == 'd' else i.rt
        if n:
            regs[n] = v

    def called(self, at):
        for n in range(1, 32):
            if n not in KEPT:
                self.regs[n] = unknown(at, n, 'call')
        self.regs[RA] = 'lost', at

    def learn(self, value, truth):
        """On the way where the comparison `value` was true, or false."""
        if value[0] in ('below', 'from') and (value[0] == 'below') == truth:
            old = self.limits.get(value[1])
            if old is None or value[2] <= old[0]:
                self.limits[value[1]] = value[2], True


def always(i):
    """A branch that compares a register with itself: B."""
    return i.op in ('beq', 'beql') and i.rs == i.rt or i.rs == 0 and i.op in ('bgez', 'bgezl', 'blez', 'blezl')


def links(i):
    return i.flow == 'branch' and bool(i.writes)


class Enough(Exception):
    """One function, or the whole program, has cost more steps than any real one does."""


class Body:
    """One function as followed from its start."""

    def __init__(self, start):
        self.start, self.blocks, self.end = start, {}, start
        self.calls = {}        # block -> address called (None: through a register)
        self.away = set()      # targets of jumps that leave it
        self.surely = set()    # those of them that are certainly calls in the last line
        self.returns = []      # blocks that end in jr ra or ERET
        self.unknown = []      # blocks that end in a register jump with unknown targets
        self.bad = []          # blocks that run into something that isn't code
        self.into = set()      # known starts it runs into
        self.states = {}
        self.made = set()      # addresses it puts together
        self.again = set()     # blocks that go to its start again with stack held: that is another's call
        self.lost = []         # returns through an address that a call overwrote


class N64Program(flow.Program):
    """`elsewhere(address)`: what is known about addresses outside the pieces: True (a function starts
    there), False (none does), None (unknown). Without it any address in RAM may hold a function."""

    # Limits, counted in steps (about one instruction looked at), not in time: the same file gives the same
    # result on every computer. Lua, zlib and the test programs need 14 to 40 steps a word.
    STEPS_A_WORD, STEPS_MORE = 150, 600000          # for the whole program
    STEPS_A_FUNCTION = 2000000                      # for one function, each time it is followed

    def __init__(self, variant, pieces, entries, elsewhere=None, max_block=256):
        super().__init__(variant, pieces, entries, max_block)
        self.steps = 0
        self.most = self.STEPS_MORE + self.STEPS_A_WORD * sum(len(p.data) // 4 for p in self.pieces)
        self._until = self.most
        self.complete = True        # False: a limit was reached, some functions are left out
        self.too_long = []          # starts of functions that reached the limit for one
        self.elsewhere = elsewhere
        self.tables, self.unknown_jumps = {}, []
        self.no_return = set()      # addresses of calls that never come back
        self.bodies = {}
        self.starts = set()
        self._inner = {}            # start -> targets of jumps found to be inside that function
        self._good = {}

    def _step(self, n):
        self.steps += n
        if self.steps > self._until:
            raise Enough

    # ---- reading ----
    def good(self, addr):
        """Whether a compiler or assembler may have written the word at addr."""
        known = self._good.get(addr)
        if known is None:
            known = looks_written(self.insn(addr))
            self._good[addr] = known
        return known

    def _block(self, start, stops=()):
        """flow.py's block, except that ERET ends one."""
        b = super()._block(start, stops)
        for n, i in enumerate(b.insns):
            if i.flow == 'eret':
                b.insns = b.insns[:n + 1]
                b.kind, b.target, b.table, b.next, b.sync = 'eret', None, (), i.pc + 4, True
                break
        return b

    def _never_back(self, b):
        """(By the address of the call: where its block begins can change.)"""
        return b.end - 8 in self.no_return

    def jump_table(self, jr, reg, look_back=24, most=1024):
        t = self.tables.get(jr)
        return t.targets if t else ()

    def successors(self, b):
        if b.kind == 'eret' or self._never_back(b):
            return []
        if b.kind == 'branch':
            i = b.insns[-2]
            if links(i):
                return [b.end]
            if always(i):
                return [b.target] if self.is_code_address(b.target) else []
        return super().successors(b)

    # ---- following one function ----
    def _follow(self, start, starts):
        """Everything that belongs to the function at start, as far as branches and known tables tell."""
        body = Body(start)
        blocks, held = body.blocks, set()       # held: targets of jumps
        surely = body.surely        # targets of jumps that give back the stack, where a new frame is taken

        def walk(todo):
            while todo:
                a = todo.pop()
                if a in blocks:
                    continue
                if a in starts and a != start:
                    body.into.add(a)
                    continue
                if not self.is_code_address(a) or self.insn(a) is None:
                    body.bad.append(a)
                    continue
                b = blocks[a] = self._block(a, starts)
                self._step(4 + len(b.insns))
                i = b.insns[-2] if len(b.insns) > 1 and b.insns[-2].has_slot else None
                if b.kind == 'jump' or b.kind == 'branch' and i and always(i) and not links(i):
                    held.add(b.target)      # perhaps inside, perhaps not
                    x = b.insns[-1]
                    if self._makes_room(b.target) and (x.op in ('addiu', 'daddiu') and x.rs == x.rt == SP and x.imm > 0
                                                       or any(y.op == 'lui' and y.rt == SP for y in b.insns)):
                        surely.add(b.target)    # (or: start code has just set up the stack)
                elif b.kind == 'branch' and not self.is_code_address(b.target):
                    body.bad.append(a)
                else:
                    todo += self.successors(b)
                    if b.kind == 'next' and not self.is_code_address(b.next):
                        body.bad.append(b.next)

        walk([start, *self._inner.get(start, ())])
        tried = set()               # (a target that is no instruction never gets a block)
        while True:
            # a jump into the body, or to right behind it, stays inside
            end = max((b.end for b in blocks.values()), default=start)
            inside = {t for t in held if t not in blocks and t not in tried | surely and t not in starts
                      and self.is_code_address(t) and start < t and (t < end or t == self._skip(end))}
            if not inside:
                break
            tried |= inside
            self._step(1 + len(inside))
            walk(sorted(inside))
        self._cut(body)
        body.away = {t for t in held if t not in body.blocks}
        for a, b in body.blocks.items():
            i = b.insns[-2] if len(b.insns) > 1 and b.insns[-2].has_slot else None
            if b.kind == 'call':
                body.calls[a] = b.target
            elif b.kind == 'call_reg':
                body.calls[a] = None
            elif i is not None and links(i):
                body.calls[a] = b.target
            elif b.kind == 'eret':
                body.returns.append(a)
            elif b.kind == 'jump_reg':
                if i.rs == RA:
                    body.returns.append(a)
                elif not b.table:
                    body.unknown.append(a)
        body.end = max((b.end for b in body.blocks.values()), default=start)
        return body

    def _next_start(self, a):
        k = bisect.bisect_right(self._sorted, a)
        return self._sorted[k] if k < len(self._sorted) else M32

    def _skip(self, a):
        """Past the zero words after a function or in front of a branch's target."""
        while self.word(a) == 0:
            a += 4
        return a

    def _cut(self, body):
        """Cuts blocks where another one begins (a delay slot can belong to two)."""
        order = sorted(body.blocks)
        for a, following in zip(order, order[1:]):
            if following < body.blocks[a].end:
                body.blocks[a] = self._block(a, {following})

    # ---- running it on values ----
    def _run(self, body):
        """Fills body.states (what is known at each block's start), finds its jump tables; True when
        a new table was found."""
        blocks, states = body.blocks, {body.start: State.first(body.start)}
        todo, rounds = [body.start], 0
        most = 40 * len(blocks) + 200
        jumps = {}
        waiting = set(todo)
        while todo and rounds < most:
            rounds += 1
            a = heapq.heappop(todo)
            waiting.discard(a)
            b, state = blocks[a], states[a].copy()
            for to, after in self._through(b, state, jumps, None):
                if to not in blocks:
                    continue
                if to == body.start and after.regs[SP][0] == 'stack' and after.regs[SP][1]:
                    body.again.add(a)
                    continue
                if to not in states:
                    states[to] = after.copy()
                elif not states[to].meet(after, to):
                    continue
                if to not in waiting:
                    waiting.add(to)
                    heapq.heappush(todo, to)
        body.states = states
        made = []
        for a in states:
            for _ in self._through(blocks[a], states[a].copy(), jumps, made):
                pass
        body.made = {m for m in made if self.is_code_address(m)}
        found = False
        for jr, (value, limit) in sorted(jumps.items()):
            t = self._table(jr, value, limit, body)
            old = self.tables.get(jr)
            if t and (old is None or old.targets != t.targets):
                # proven beats read; proven grows with the ways that are known; read ends at other tables
                n, m = len(t.targets), len(old.targets) if old else 0
                if old is None or old.proven is None or t.proven and (not old.proven or n > m) \
                        or t.proven is False and not old.proven and n < m:
                    self.tables[jr] = t
                    self._words_of = -1
                    found = True
        return found

    def _through(self, b, state, jumps, made):
        """Runs block b on state; [(next block, the state there)]."""
        insns = b.insns
        self._step(8 + len(insns) + (len(state.limits) + len(state.frame) >> 3))
        i = insns[-2] if len(insns) > 1 and insns[-2].has_slot else None
        for x in insns[:-2] if i is not None else insns:
            state.run(x, made)
        if i is None:
            return [(x, state) for x in self.successors(b)]
        if b.kind == 'jump_reg':
            v = state.regs[i.rs]
            if v[0] == 'entry':
                jumps[i.pc] = v, state.limits.get(v[2])
            elif v[0] == 'const' and made is not None:
                made.append(v[1])
        skipped = state.copy() if i.likely else state
        test, other = state.regs[i.rs], state.regs[i.rt]
        state.run(insns[-1], made)
        if b.kind in ('call', 'call_reg') or links(i):
            state.called(b.start)
            return [(x, state) for x in self.successors(b)]
        if b.kind != 'branch' or always(i):
            return [(x, state) for x in self.successors(b)]
        out = []
        if i.op[:3] in ('beq', 'bne') and ZERO in (test, other):
            value = other if test == ZERO else test
            taken, falls = state.copy(), skipped.copy()
            taken.learn(value, i.op[1] == 'n')
            falls.learn(value, i.op[1] == 'e')
        else:
            taken, falls = state, skipped
        if self.is_code_address(b.target):
            out.append((b.target, taken))
        out.append((b.end, falls))
        return out

    def _table(self, jr, value, limit, body, most=2048):
        _, at, x, size = value[:4]
        limit, exact = limit or (most, False)
        if x is None:
            # The first time round a loop the index may be a known number. Its one target leads on, and
            # once the whole loop is known, so is the table.
            limit = 1
        lo, hi = body.start, self._next_start(body.start)
        if at & 3 or self.word(at) is None:
            return None
        targets = []
        self._step(len(self.tables) >> 2)
        others = () if exact else {t.at for t in self.tables.values()} - {at}   # (jumps can share a table)
        while len(targets) < limit:
            a = at + size * len(targets)
            t = self.word(a + size - 4)
            fits = t is not None and self.is_code_address(t) and self.insn(t) is not None
            if fits and not lo <= t < hi:
                # (a known start in between can be a mistake; far away can't be right)
                fits = exact and lo - 0x8000 < t < body.end + 0x20000
            if not exact and a in others:
                break
            if not fits:
                if exact:
                    return None
                break
            targets.append(t)
        self._step(len(targets))
        return Table(at, targets, None if x is None else exact, size) if targets else None

    # ---- where a function ends although no return is there ----
    def _seams(self, body):
        """The calls after which another function could begin: nothing else connects the two sides."""
        self._step(4 * len(body.blocks))
        steps = {}
        for a, b in body.blocks.items():
            for to in self.successors(b):
                if a in body.again and to == body.start:
                    continue
                if to in body.blocks and not (b.kind in ('call', 'call_reg') and to == b.end):
                    lo, hi = sorted((b.start, to))
                    steps[lo] = steps.get(lo, 0) + 1
                    steps[hi] = steps.get(hi, 0) - 1
        crossing, out, order = 0, [], sorted(body.blocks)
        for a in order:
            b = body.blocks[a]
            crossing += steps.get(a, 0)
            # (edges that begin at or before a and end after it)
            if a in body.calls and crossing == 0 and b.kind in ('call', 'call_reg') and not self._never_back(b):
                out.append(a)
        return out

    def _lost_ends(self, body):
        """Calls that can't have come back, by what the code after them does."""
        seams = self._seams(body)
        if not seams:
            return set()
        self._step(len(seams) * (len(body.bad) + len(body.returns)) >> 4)
        out = set()
        for a in seams:
            after = body.blocks[a].end
            state = body.states.get(after)
            if after in body.blocks and state and self._makes_room(after):
                held = state.regs[SP]
                if held[0] == 'stack' and (held[1] != 0 or after not in self.starts):
                    out.add(a)              # it takes a stack frame in the middle of another
        for wrong in body.bad:
            before = [a for a in seams if a < wrong]
            if before:
                out.add(before[-1])         # what follows isn't code
        # (a call in the last line is a way out as well; a jump ahead may still turn out to be inside)
        for r in body.returns + sorted(a for a, b in body.blocks.items()
                                       if b.kind == 'jump' and (a in body.again or b.target in body.away and (
                                           b.target < body.start or b.target in self.starts))):
            state = body.states.get(r)
            if state is None or body.blocks[r].kind == 'eret':
                continue
            state = state.copy()
            for i in body.blocks[r].insns:
                state.run(i)
            if state.regs[RA][0] == 'lost':
                body.lost.append(r)
            stack = state.regs[SP]
            if stack[0] == 'stack' and stack[1] != 0:
                before = [a for a in seams if a < r]
                if before:                  # it returns without giving back the stack it took
                    # (the other function began where as much was held as is held at its end)
                    after = [body.states.get(body.blocks[a].end) for a in before]
                    same = [a for a, state in zip(before, after) if state and state.regs[SP] == stack]
                    out.add((same or before)[-1])
        return out

    def _makes_room(self, a):
        """Whether the function's first straight piece takes a stack frame."""
        for n in range(8):
            i = self.insn(a + 4 * n)
            if i is None or i.has_slot:
                return False
            if i.op in ('addiu', 'daddiu') and i.rs == i.rt == SP:
                return i.imm < 0
        return False

    # ---- judging a place nobody pointed at ----
    def _sound_body(self, body):
        """Whether the whole body looks written, and it ends like a function."""
        if body.bad or not body.blocks:
            return False
        for b in body.blocks.values():
            if not all(self.good(i.pc) for i in b.insns):
                return False
            if b.kind == 'next' and b.next not in body.blocks and any(i.word for i in b.insns):
                return False        # (also when it only runs on into a known function; zeros after a last call may)
        for t in list(body.calls.values()) + list(body.away):
            if t is not None and not self._can_be_called(t):
                return False
        loops = any(b.kind in ('jump', 'branch') and b.target in body.blocks and b.target <= b.start
                    for b in body.blocks.values())
        return bool(body.returns or body.unknown or body.away or loops and self._makes_room(body.start)
                    or any(self._never_back(body.blocks[a]) or body.blocks[a].end in self.starts for a in body.calls))

    def _can_be_called(self, t):
        if self.is_code_address(t):
            return self.good(t) and self.word(t) != 0
        if self.elsewhere is not None:
            return self.elsewhere(t) is not False
        return RAM[0] <= t < RAM[1]

    # ---- the whole program ----
    def _study(self, start):
        """The function at start, with its tables and lost ends worked out. One that reaches the limit is given
        back as a body without blocks."""
        self._until = min(self.most, self.steps + self.STEPS_A_FUNCTION)
        kept = dict(self.tables), set(self.no_return), self._inner.get(start, frozenset())
        try:
            body = self._study_whole(start)
        except Enough:
            self.tables, self.no_return, self._inner[start] = kept
            self._words_of = -1
            if self.steps > self.most:
                raise
            self.too_long.append(start)
            body = Body(start)
            body.bad.append(start)
        finally:
            self._until = self.most
        body.states = {}            # (only needed until here, and by far the largest part)
        return body

    def _study_whole(self, start):
        body = self._study_once(start)
        while True:
            # A jump over a hole can still be inside, when what is in the hole is reached from behind it:
            # a loop around a switch, for one. Taken as inside, does the hole close?
            stop = self._next_start(start)
            ahead = sorted(t for t in body.away - body.surely if body.end <= t < stop)
            self._step(len(self.tables) + len(self.no_return) >> 4)
            kept = dict(self.tables), set(self.no_return), self._inner.get(start, frozenset())
            for t in ahead:
                inner = kept[2] | {x for x in ahead if x <= t}
                while inner:
                    self._step(len(inner) + (len(self.tables) + len(self.no_return) >> 4))
                    self._inner[start] = inner
                    trial = self._study_once(start)
                    if trial.bad or not self._hole(trial, max(inner)):
                        break
                    more = {x for x in trial.away - trial.surely if body.end <= x < stop} - inner
                    inner = inner | more if more else None      # (what it leads to may close it)
                if inner and not trial.bad:
                    break
                self.tables, self.no_return, self._inner[start] = dict(kept[0]), set(kept[1]), kept[2]
            else:
                return body
            body = trial

    def _hole(self, body, upto):
        """Whether something between the start and the block at `upto` isn't reached."""
        reach = body.start
        for a in sorted(body.blocks):
            while a > self._skip(reach):
                # (an ending that nothing reaches and that only goes back into the function is no hole)
                b = self._block(self._skip(reach), {a})
                self._step(4 + len(b.insns))
                back = b.kind == 'jump' or b.kind == 'branch' and always(b.insns[-2])
                if not back or b.end > a or b.target not in body.blocks or not all(self.good(i.pc) for i in b.insns):
                    return True
                reach = b.end
            if a == upto:
                return False
            reach = max(reach, body.blocks[a].end)
        return True

    def _study_once(self, start):
        for _ in range(40):
            body = self._follow(start, self.starts)
            if self._run(body):
                continue
            lost = self._lost_ends(body)
            if not lost:
                break
            self.no_return.add(body.blocks[min(lost)].end - 8)
        return body

    def _add(self, start):
        """A new start: functions it lies in, or that jump to it, are followed again."""
        if start in self.starts:
            return
        self._step(1 + (len(self._sorted) >> 8))
        self.starts.add(start)
        self._open.add(start)
        bisect.insort(self._sorted, start)
        around = self._sorted[bisect.bisect_left(self._sorted, start) - 1]
        for s in {around, *self._jumped.pop(start, ())} - {start}:
            b = self.bodies.get(s)
            if b and (s < start < b.end or start in b.away):
                del self.bodies[s]
                self._open.add(s)

    def _settle(self):
        """Follows every start, and what they call, until nothing new comes."""
        while True:
            todo = sorted(self._open)
            if not todo:
                return
            for s in todo:
                body = self._study(s)
                self.bodies[s] = body
                self._open.discard(s)
                for t in body.away:
                    self._jumped.setdefault(t, set()).add(s)
                for t in list(body.calls.values()) + sorted(body.away):
                    if t is not None and self.is_code_address(t) and self.good(t):
                        if t in body.away and self._inside_another(t):
                            continue        # (a shared ending: stays with its function)
                        self._add(t)

    def _owner(self, a):
        k = bisect.bisect_right(self._sorted, a) - 1
        if k >= 0:
            b = self.bodies.get(self._sorted[k])
            if b and b.start <= a < b.end:
                return b
        return None

    def _inside_another(self, a):
        b = self._owner(a)
        return bool(b and a != b.start)

    def _try(self, a):
        """Takes a for a start if a sound function can be read there."""
        if a in self.starts or not self.good(a) or self.word(a) == 0:
            return False
        kept = dict(self.tables), set(self.no_return)
        body = self._study(a)
        before = self._leads_back(a, body)
        if before is not None:
            self.tables, self.no_return = kept
            self._inner[before] = self._inner.get(before, frozenset()) | {a}
            del self.bodies[before]
            self._open.add(before)
            self._settle()
            b = self.bodies.get(before)
            return bool(b and a in b.blocks)
        if not self._sound_body(body):
            self.tables, self.no_return = kept
            return False
        self._add(a)
        self._settle()
        return True

    def _leads_back(self, a, body):
        """The start of the function that ends at a, if the code at a only goes back into the middle of it:
        an ending that nothing reaches (GCC leaves some), not a function."""
        if body.bad or body.returns or body.unknown or not body.away or a in self._refused:
            return None
        b = self._owner(a - 4)
        if b is None or b.end != a or not all(b.start < t < a and t in b.blocks for t in body.away):
            return None
        self._refused.add(a)            # (once is enough)
        return b.start

    def _sweep(self, pointed):
        """From one end of the pieces to the other: after each function comes the next. After something
        that isn't code, only an address somebody holds or a stack frame counts."""
        found = False
        for p in self.pieces:
            a, after_end = p.base, True
            while a < p.end:
                self._step(1)
                b = self._owner(a)
                if b is not None and b.end > a:
                    a, after_end = b.end, True
                    continue
                if a in self._table_words():
                    a, after_end = self._table_words()[a], False
                    continue
                if self.word(a) == 0:
                    a += 4
                    continue
                if after_end and self.insn(a) is None and a & 15:
                    a = self._past_filler(a)        # up to the next multiple of 16
                    after_end = not a & 15
                    continue
                if (after_end or a in pointed or self._makes_room_here(a)) and self._try(a):
                    found = True
                    continue
                a, after_end = a + 4, False
        return found

    def _past_filler(self, a):
        """Linkers fill the way to the next function with zeros or with a word that is no instruction."""
        filler = self.word(a)
        a += 4
        while a & 15 and self.word(a) == filler:
            a += 4
        return a

    def _makes_room_here(self, a):
        w = self.word(a)
        return w >> 16 in (0x27BD, 0x67BD) and bool(w & 0x8000)

    def _table_words(self):
        if self._words_of != len(self.tables):
            self._words_of = len(self.tables)
            self._words = {t.at: t.end for t in self.tables.values() if t.proven is not None}
        return self._words

    def _pointers(self):
        """Addresses of code that code builds or data holds."""
        out = set()
        for b in self.bodies.values():
            out |= b.made
        lo, hi = (min(self._sorted), max(b.end for b in self.bodies.values())) if self.bodies else (0, 0)
        for p in self.pieces:
            self._step(len(p.data) // 4)
            for a in range(p.base, p.end, 4):
                w = self.word(a)
                if lo <= w < hi + 0x1000 and not w & 3 and self._owner(a) is None:
                    out.add(w)
        return {a for a in out if self.is_code_address(a)}

    def _split_at(self, pointed):
        """An address somebody holds, right after a call inside a function: the call never came back."""
        found = False
        for a in sorted(pointed):
            b = self._owner(a)
            if b is None or a in self.starts:
                continue
            for s in self._seams(b):
                if b.blocks[s].end == a:
                    self.no_return.add(a - 8)
                    self._add(a)
                    found = True
        return found

    def _same_callee(self):
        """A function that never came back at one call doesn't at the others, if each of them could be the
        end of its function. And one that has no way out never came back where the code after the call
        returns without the caller's return address (otherwise that code is an ending nobody uses)."""
        sites = {}
        for s, b in self.bodies.items():
            possible = set(self._seams(b)) if any(t is not None for t in b.calls.values()) else set()
            for a, t in b.calls.items():
                if t is not None:
                    sites.setdefault(t, []).append((s, a, self._never_back(b.blocks[a]) or a in possible
                                                    or b.blocks[a].end in self.starts))
        again = set()
        for t, where in sites.items():
            endless = self._no_way_out(t)
            if endless or any(self._never_back(self.bodies[s].blocks[a]) for s, a, _ in where) and all(ok for _, _, ok in where):
                for s, a, ok in where:
                    b = self.bodies[s]
                    if endless and not (ok and any(x > a for x in b.lost)):
                        continue
                    if not self._never_back(b.blocks[a]) and b.blocks[a].end not in self.starts:
                        self.no_return.add(b.blocks[a].end - 8)
                        again.add(s)
        for s in again:
            del self.bodies[s]
            self._open.add(s)
        return bool(again)

    def _no_way_out(self, start):
        b = self.bodies.get(start)
        return bool(b and b.blocks) and not (b.returns or b.unknown or b.away or b.into or b.bad)

    def find(self, scan=True):
        blood = flow._blood()       # (the same, much faster; of the bodies it leaves only the calls)
        made = blood and blood.find_n64(self, scan)
        if made is not None and not blood.blood_run.checking():
            vars(self).update(made)
            return self
        self._find(scan)
        if made is not None:
            blood.same_n64(self, made)
        return self

    def _find(self, scan):
        self.starts = {e for e in self.entries if self.good(e) and self.word(self._skip(e)) is not None}
        self._sorted, self._words_of, self._words = sorted(self.starts), -1, {}
        self._refused = set()
        self._open = set(self.starts)            # starts not followed yet, or to be followed again
        self.bodies, self._jumped = {}, {}       # (_jumped: target -> starts of functions that jump there)
        try:
            self._settle()
            while scan:
                changed = self._same_callee()
                self._settle()
                pointed = self._pointers()
                changed |= self._split_at(pointed)
                self._settle()
                changed |= self._sweep(pointed)
                if not changed:
                    break
        except Enough:              # what was found so far is right; the rest stays unknown code
            self.complete = False
        self._words_of = -1
        self.complete = self.complete and not self.too_long
        self._build(sorted(s for s in self.starts if s in self.bodies))
        self.unknown_jumps = sorted({b.blocks[a].insns[-2].pc for b in self.bodies.values() for a in b.unknown}
                                    | {jr for jr, t in self.tables.items() if t.proven is None})
        live = {b.insns[-2].pc for f in self.functions for b in f.blocks.values() if b.kind == 'jump_reg'}
        self.tables = {jr: t for jr, t in sorted(self.tables.items()) if jr in live and t.proven is not None}

    # ---- the result ----
    def _build(self, starts):
        """As flow.py's: every block to one function, the first by address that reaches it. Made from the
        bodies, whose blocks never run across another function's start."""
        owner = {}
        for f in starts:
            for a in self.bodies[f].blocks:
                owner.setdefault(a, f)
        order = sorted(owner)
        functions = {}
        for a, following in zip(order, order[1:] + [None]):
            b = self.bodies[owner[a]].blocks[a]
            if following is not None and following < b.end:
                b = self._block(a, {following})
            if b.insns:
                functions.setdefault(owner[a], flow.Function(owner[a])).blocks[a] = b
        self.functions = [functions[f] for f in sorted(functions)]

    @staticmethod
    def span(function):
        """(start, end) of a function, end being where its last instruction ends. Zeros between its last
        call, which doesn't come back, and the next function aren't its own."""
        blocks = sorted(function.blocks.values(), key=lambda b: b.end)
        while len(blocks) > 1 and blocks[-1].kind == 'next' and not any(i.word for i in blocks[-1].insns):
            blocks.pop()
        return function.start, blocks[-1].end

    @property
    def code_end(self):
        return max((self.span(f)[1] for f in self.functions), default=None)


def main(argv=None):
    p = argparse.ArgumentParser(description='Lists the functions and jump tables in MIPS code.')
    p.add_argument('file')
    p.add_argument('--base', required=True, type=lambda v: int(v, 16), help='address of the first byte, hexadecimal')
    p.add_argument('--entry', action='append', type=lambda v: int(v, 16), help='known start (default: the base)')
    p.add_argument('--little', action='store_true', help='little-endian code')
    p.add_argument('--tables', action='store_true', help='list the jump tables too')
    a = p.parse_args(argv)
    with open(a.file, 'rb') as f:
        data = f.read()
    variant = isa.Variant('little', vr4300.FEATURES, vr4300.VR4300.rows, little=True, bits=64) if a.little \
        else vr4300.VR4300
    prog = N64Program(variant, [flow.Piece(a.base, data)], a.entry or [a.base]).find()
    for f in prog.functions:
        lo, hi = prog.span(f)
        print(f'{lo:08x} {hi - lo}')
    if a.tables:
        for jr, t in prog.tables.items():
            print(f'table {t.at:08x} for the jump at {jr:08x}{"" if t.proven else " (length guessed)"}: '
                  + ' '.join(f'{x:08x}' for x in t.targets))
        for jr in prog.unknown_jumps:
            print(f'unknown targets: {jr:08x}')


if __name__ == '__main__':
    main()
