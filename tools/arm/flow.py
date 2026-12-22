# SPDX-License-Identifier: GPL-3.0-or-later
"""Finds the code in an ARM program: which bytes are instructions, where functions begin, where each
jump goes. Nothing about the program needs to be known beforehand but where it starts.

  image = Image([Segment(0x100000, code, code=True), Segment(0x200000, data)])
  program = discover(image, [(0x100000, False)], isa.V6K)       entries: (address, thumb?)
  program.functions[(0x100000, False)]                          a Function, below

How it looks, in this order:
  1. From the entries, follow every jump and call.
  2. Values that code loads or data holds and that point into the code: if a function that makes
     sense starts there, it is one (function tables, callbacks, virtual methods).
  3. What still lies between functions is tried too, function by function.

Whether something "makes sense" is decided by the instructions themselves: every path must reach an
end without meeting a word that is no instruction or one no compiler writes (Insn.regular).

Switch tables aren't recognised by their looks. When a jump goes to a computed address and a
comparison before it limits a register, the instructions between the two are worked through once
for every value the register can have (_Tracer). That covers every compiler's way of writing a
switch, ARM or Thumb, tables of addresses, of bytes, and the library helper that reads a table behind
its own call.

A function here is everything reachable from its start by jumps, without crossing the start of
another. Two may share code; each then has its own copy, which is allowed.

  python tools/arm/flow.py --base 100000 [--entry ADDR[t]] [--arch v6k] FILE     lists what it finds
"""
import argparse
import bisect
import os
import sys
from dataclasses import dataclass, field

if __name__ == '__main__':
    sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from arm import isa  # noqa: E402
from arm.isa import ALWAYS, LR, PC  # noqa: E402

M32 = 0xFFFFFFFF
HISTORY = 24            # how many instructions before a computed jump are looked at
MAX_TABLE = 1024


@dataclass
class Segment:
    """A piece of the program in memory. constant: nothing writes to it while the program runs."""
    address: int
    data: bytes
    code: bool = False
    constant: bool = None

    def __post_init__(self):
        if self.constant is None:
            self.constant = self.code

    @property
    def end(self):
        return self.address + len(self.data)


class Image:
    """The program's memory as the file gives it. patched: addresses of words that a loader fills in
    while the program runs (another module's addresses); what the file has there means nothing."""

    def __init__(self, segments, patched=()):
        self.segments = sorted(segments, key=lambda s: s.address)
        self.patched = frozenset(patched)

    def segment(self, address):
        for s in self.segments:
            if s.address <= address < s.end:
                return s
        return None

    def read(self, address, size, code=False, constant=False):
        """An aligned or unaligned little-endian value, or None"""
        s = self.segment(address)
        if s is None or address + size > s.end or code and not s.code or constant and not s.constant:
            return None
        if constant and self.patched and not self.patched.isdisjoint(range(address & ~3, address + size, 4)):
            return None
        at = address - s.address
        return int.from_bytes(s.data[at:at + size], 'little')

    def is_code(self, address):
        s = self.segment(address)
        return s is not None and s.code


@dataclass
class Function:
    entry: int
    thumb: bool
    code: dict = field(default_factory=dict)        # address -> Insn
    labels: set = field(default_factory=set)        # addresses a jump inside the function goes to
    tables: dict = field(default_factory=dict)      # address of a computed jump (or of a call of the
                                                    # table helper) -> the addresses it can go to
    calls: dict = field(default_factory=dict)       # address of a call -> (address, thumb)
    tails: dict = field(default_factory=dict)       # address of a jump out of the function -> (address, thumb)
    falls: dict = field(default_factory=dict)       # address of an instruction that runs on into the next
                                                    # function -> (address, thumb)
    links: set = field(default_factory=set)         # computed jumps that are calls: the instruction before
                                                    # put the address behind them into LR
    unknown: set = field(default_factory=set)       # computed jumps whose targets nobody could tell
    bad: dict = field(default_factory=dict)         # address where a path met no instruction -> why
    literals: set = field(default_factory=set)      # addresses of the words the code loads by a fixed address
    made: set = field(default_factory=set)          # addresses it makes from PC
    doors: set = field(default_factory=set)         # instructions in its middle that somebody holds the address
                                                    # of, so that a computed jump may go there (longjmp)

    @property
    def key(self):
        return self.entry, self.thumb

    def leaves_to(self):
        """Every function it calls or goes on in"""
        return [*self.calls.values(), *self.tails.values(), *self.falls.values()]

    def next(self, at):
        """The address behind an instruction if the code goes on there, else None"""
        insn = self.code[at]
        ends = not isa.conditional(insn) and insn.flow in ('jump', 'return', 'computed', 'table') and at not in self.links
        if ends or insn.op in ('UNDEF', 'BKPT', 'COP', 'COP2') and insn.cond == ALWAYS or insn.flow in ('call', 'callx') and at in self.tables:
            return None
        return at + insn.size

    @property
    def end(self):
        last = max(self.code, default=None)
        return self.entry if last is None else last + self.code[last].size


@dataclass
class Program:
    image: Image
    arch: frozenset
    functions: dict = field(default_factory=dict)   # (address, thumb) -> Function
    found_by: dict = field(default_factory=dict)    # (address, thumb) -> entry, call, pointer or gap
    without_code: set = field(default_factory=set)  # (address, thumb) that something calls, but no instruction is there
    pointed: set = field(default_factory=set)       # values found that point into a known function's middle

    def bytes_of_code(self):
        seen = set()
        for f in self.functions.values():
            for a, i in f.code.items():
                seen.update(range(a, a + i.size, 2))
        return 2 * len(seen)


def _writes(insn):
    """The registers an instruction may write, as a bit mask (v5te.py's have no list of their own)"""
    if isinstance(insn, isa.Insn):
        return insn.writes
    return sum(1 << n for n in {insn.rd, insn.rn, None if insn.rd is None else insn.rd + 1} if n is not None and n < 15)


def _is_trap(insn):
    """The instructions ARM keeps undefined for good (UDF): a program stops itself with them"""
    return insn.op == 'UNDEF' and (insn.word & 0x0FF000F0 == 0x07F000F0 if insn.size == 4 else insn.word >> 8 == 0xDE)


class _Tracer:
    """Works through a few instructions with one register known. Everything else starts unknown (None)
    and stays so until something known is put there."""

    def __init__(self, image, arch):
        self.image, self.arch = image, arch
        self.r = [None] * 16
        self.same = list(range(16))     # registers holding the same unknown value have the same number here
        self.numbers = 16
        self.kept = {}                  # (base register, offset) -> the value stored there, or ('same', number): an
                                        # unknown one. Code compiled without optimisation keeps everything in memory
        self.flags = None               # (n, z, c, v) after a comparison of known values

    def know(self, n, value):
        """Register n turns out to hold this, and so does every register and place with a copy of it"""
        number = self.same[n]
        for m in range(15):
            if self.same[m] == number:
                self.r[m] = value
        for place, held in self.kept.items():
            if held == ('same', number):
                self.kept[place] = value

    def _changed(self, n):
        self.same[n] = self.numbers
        self.numbers += 1
        self.kept = {p: v for p, v in self.kept.items() if p[0] != n}

    def forget(self, n):
        self.r[n] = None
        self._changed(n)

    def holds(self, cond):
        if cond == ALWAYS:
            return True
        if self.flags is None:
            return None
        n, z, c, v = self.flags
        value = (z, c, n, v, c and not z, n == v, not z and n == v)[cond >> 1]
        return bool(value) != bool(cond & 1)

    def reg(self, n, at, thumb):
        return isa.reads_pc_as(at, thumb) if n == PC else self.r[n]

    def operand(self, i, at, thumb):
        if i.rm is None:
            return i.imm
        v = self.reg(i.rm, at, thumb)
        if v is None or not i.shift:
            return v
        kind, amount = i.shift
        if amount is None:
            amount = self.reg(i.rs, at, thumb)
            if amount is None:
                return None
            amount &= 0xFF
        if kind == 'lsl':
            return v << amount & M32 if amount < 32 else 0
        if kind == 'lsr':
            return v >> amount if amount < 32 else 0
        if kind == 'asr':
            return isa.signed(v, 32) >> min(amount, 31) & M32
        if kind == 'ror':
            amount &= 31
            return (v >> amount | v << (32 - amount)) & M32
        return None

    def step(self, i, at, thumb):
        """Runs one instruction whose condition holds. -> the address (and state) it jumps to, or None.
        ValueError: it goes somewhere unknown."""
        get = lambda n: self.reg(n, at, thumb)
        place = (i.rn, i.imm if i.mem.add else -i.imm) if i.op in ('LDR', 'STR') and i.rm is None and i.mem.index and not i.mem.writeback else None
        if i.op == 'STR' and place and i.mem.size == 4:
            self.kept[place] = self.r[i.rd] if self.r[i.rd] is not None else ('same', self.same[i.rd])
            return None
        if i.op == 'STR' and place:
            self.kept.pop(place, None)
        held = self.kept.get(place)
        kept = self.r[i.rd] if i.op == 'MOVT' else None
        for n in range(15):
            if _writes(i) >> n & 1:
                self._changed(n)
        if i.op in isa.DATA_OPS or i.op == 'ADR':
            b = self.operand(i, at, thumb) if i.op != 'ADR' else (isa.reads_pc_as(at, True) & ~3) + i.imm
            a = get(i.rn) if i.rn is not None else 0
            v = None
            if a is not None and b is not None:
                v = {'ADD': lambda: a + b, 'SUB': lambda: a - b, 'RSB': lambda: b - a, 'MOV': lambda: b, 'ADR': lambda: b, 'MVN': lambda: ~b,
                     'AND': lambda: a & b, 'ORR': lambda: a | b, 'EOR': lambda: a ^ b, 'BIC': lambda: a & ~b, 'CMP': lambda: a - b,
                     'CMN': lambda: a + b, 'TST': lambda: a & b, 'TEQ': lambda: a ^ b}.get(i.op, lambda: None)()
            if i.sets_flags:
                self.flags = None
                if v is not None and i.op in ('CMP', 'SUB'):
                    w = v & M32
                    self.flags = w >> 31, w == 0, a >= b, ((a ^ b) & (a ^ w)) >> 31
                elif v is not None and i.op in ('TST', 'AND', 'MOV', 'ORR'):
                    self.flags = None if i.rm is not None and i.shift else ((v & M32) >> 31, v & M32 == 0, 0, 0)
            if i.rd is not None:
                if i.rd == PC:
                    if v is None:
                        raise ValueError
                    return v & (~1 if thumb else ~3) & M32, thumb
                self.r[i.rd] = None if v is None else v & M32
                if i.op == 'MOV' and i.rm not in (None, PC) and not i.shift:
                    self.same[i.rd] = self.same[i.rm]
            return None
        if i.op == 'LDR':
            m = i.mem
            base = isa.reads_pc_as(at, thumb) & (~3 if thumb else ~0) if i.rn == PC else self.r[i.rn]
            offset = i.imm if i.rm is None else self.operand(i, at, thumb)
            v = held if isinstance(held, int) and m.size == 4 else None
            if v is None and base is not None and offset is not None:
                moved = base + (offset if m.add else -offset) & M32
                v = self.image.read(moved if m.index else base, m.size, constant=True)
                if v is not None and m.signed:
                    v = isa.signed(v, 8 * m.size) & M32
                if m.writeback:
                    self.r[i.rn] = moved
            elif m.writeback:
                self.r[i.rn] = None
            if i.rd == PC:
                if v is None:
                    raise ValueError
                return (v & ~1, True) if v & 1 else (v & ~3, False)
            self.r[i.rd] = v
            if isinstance(held, tuple) and m.size == 4:
                self.same[i.rd] = held[1]
            return None
        if i.op == 'MOVT':
            self.r[i.rd] = None if kept is None else kept & 0xFFFF | i.imm << 16
            return None
        if i.op in ('TBB', 'TBH'):              # Thumb-2: a table of distances, counted in halfwords from here
            base, k = get(i.rn), get(i.rm)
            v = None if base is None or k is None else self.image.read(base + k * i.mem.size & M32, i.mem.size, constant=True)
            if v is None:
                raise ValueError
            return at + 4 + 2 * v & M32, True
        if i.op == 'BX':
            v = get(i.rm)
            if v is None:
                raise ValueError
            return (v & ~1, True) if v & 1 else (v & ~3, False)
        if i.op in ('B', 'BL', 'BLX') and i.target is not None:
            if i.op != 'B':
                self.r[LR] = at + i.size | int(thumb)
            return isa.target_of(i, at, thumb)
        if i.flow and i.flow != 'exception':
            raise ValueError
        for n in range(15):
            if _writes(i) >> n & 1:
                self.r[n] = None
        self.flags = None
        return None


class Finder:
    def __init__(self, image, arch):
        self.image, self.arch = image, arch
        self.decoded = {}
        self.read16 = lambda a: image.read(a, 2, code=True)
        self.read32 = lambda a: image.read(a, 4, code=True)
        self.helpers = {}

    def at(self, address, thumb):
        key = address, thumb
        if key not in self.decoded:
            self.decoded[key] = isa.decode_at(self.read16, self.read32, address, thumb, self.arch)
        return self.decoded[key]

    def within(self, address, insn, cond):
        """The instruction under an IT condition. There Thumb's one-piece instructions leave the flags alone, except compares"""
        key = address, cond, 'it'
        if key not in self.decoded:
            quiet = getattr(insn, 'sets_flags', False) and insn.size == 2 and insn.op not in isa.COMPARES
            self.decoded[key] = isa.with_condition(insn, cond, False if quiet else None)
        return self.decoded[key]

    # ---- one function ----
    def walk(self, entry, thumb, starts=()):
        """Follows a function from its start. starts: the known starts of functions of the same state,
        sorted; a jump to or past one of them leaves this function."""
        f = Function(entry, thumb)
        todo = [(entry, ())]
        while todo:
            at, history = todo.pop()
            it = ()                 # Thumb-2's IT: the conditions of the next instructions. Nothing jumps into them
            while at not in f.code:
                if at != entry and self._is_start(starts, at):
                    f.falls[history[-1][0]] = at, thumb      # runs on into the next function
                    break
                insn = self.at(at, thumb)
                if it and insn is not None:
                    insn = self.within(at, insn, it[0])
                it = it[1:]
                if insn is None or not insn.regular and not _is_trap(insn):
                    f.bad[at] = 'no instruction' if insn is None else 'an instruction no compiler writes'
                    break
                f.code[at] = insn
                if insn.op == 'IT':
                    it = insn.it
                history = history[-HISTORY:] + ((at, insn, None),)
                self._literal(f, at, insn, thumb)
                after = at + insn.size
                flow = insn.flow
                if flow is None:
                    at = after
                    continue
                target = isa.target_of(insn, at, thumb)
                if flow == 'jump':
                    if self._leaves(starts, entry, target[0]):
                        f.tails[at] = target
                    else:
                        f.labels.add(target[0])
                        todo.append((target[0], history[:-1] + ((at, insn, True),)))
                elif flow in ('call', 'callx'):
                    f.calls[at] = target
                    if self._is_helper(target):
                        self._table(f, at, history, todo, starts, call=True)
                        break
                elif flow in ('computed', 'table') and self._links(history, after, thumb):
                    f.links.add(at)
                elif flow in ('computed', 'table') and not self._table(f, at, history, todo, starts):
                    f.unknown.add(at)
                elif flow == 'exception':
                    if insn.op in ('UNDEF', 'BKPT', 'COP', 'COP2') and insn.cond == ALWAYS:
                        break
                if not isa.conditional(insn) and flow not in ('call', 'callx', 'computed-call', 'exception') and at not in f.links:
                    break
                history = history[:-1] + ((at, insn, False),)
                at = after
        return f

    def _links(self, history, after, thumb):
        """MOV LR, PC (or ADD LR, PC, #n) right before a computed jump: that is a call"""
        if len(history) < 2:
            return False
        at, insn, _ = history[-2]
        if insn.rd != LR or insn.op not in ('MOV', 'ADD'):
            return False
        t = _Tracer(self.image, self.arch)
        t.step(insn, at, thumb)
        return t.r[LR] == after | int(thumb)

    def _literal(self, f, at, insn, thumb):
        if insn.op == 'ADR' or insn.op in ('ADD', 'SUB') and insn.rn == PC and insn.rm is None and insn.rd != PC:
            base = isa.reads_pc_as(at, thumb) & (~3 if thumb else ~0)
            f.made.add(base - insn.imm if insn.op == 'SUB' else base + insn.imm)
        mem = getattr(insn, 'mem', None)            # (v5te.py's LDRD isn't one a pointer is loaded with)
        if mem and insn.rn == PC and insn.rm is None and not mem.store:
            base = isa.reads_pc_as(at, thumb) & (~3 if thumb else ~0)
            offset = insn.imm or 0
            f.literals.add(base + (offset if mem.add else -offset))

    @staticmethod
    def _is_start(starts, address):
        k = bisect.bisect_left(starts, address)
        return k < len(starts) and starts[k] == address

    @staticmethod
    def _leaves(starts, entry, target):
        """A jump back before the start, or to or past another function's start, goes to another function"""
        if target < entry:
            return True
        k = bisect.bisect_right(starts, entry)
        return k < len(starts) and starts[k] <= target

    # ---- switches ----
    def _is_helper(self, target):
        """Whether a call's target reads the words behind the call (a switch table there): one of its
        first instructions loads through LR"""
        if target not in self.helpers:
            address, thumb = target
            found = False
            for _ in range(5):
                insn = self.at(address, thumb)
                if insn is None or not insn.regular:
                    break
                if insn.op == 'LDR' and insn.rn == LR:
                    found = True
                    break
                if insn.op == 'BX' and insn.rm == PC:            # (Thumb stepping over into ARM code)
                    address, thumb = isa.reads_pc_as(address, thumb) & ~3, False
                    continue
                if insn.flow or _writes(insn) >> LR & 1:
                    break
                address += insn.size
            self.helpers[target] = found
        return self.helpers[target]

    def _table(self, f, at, history, todo, starts, call=False):
        """Works out where a computed jump can go, and follows it. False if it can't be told."""
        to = None if call else self._trace(history)
        if to is not None and self.image.is_code(to[0]):
            f.tails[at] = to                    # always the same place: a jump too far for a branch
            return True
        limits = [limit for limit in (self._limit(history, call),) if limit]
        limits += [] if call else self._masked(history)
        for limit in limits:
            targets = self._targets(f, history, limit, starts)
            if targets:
                break
        else:
            return False
        f.tables[at] = targets
        for t in targets:
            f.labels.add(t)
            todo.append((t, ()))
        return True

    def _limit(self, history, call):
        """The comparison that limits a register before the jump -> (its place in history, register, count, False)"""
        jump_at, jump, _ = history[-1]
        if call:
            return -1, 3, 256, False    # (the helper limits r3 itself: past the end it takes the last entry)
        cond = None
        if jump.cond != ALWAYS:
            cond = jump.cond
        for k in range(len(history) - 2, -1, -1):
            _, insn, taken = history[k]
            if cond is None and insn.flow in ('jump', 'return') and insn.cond != ALWAYS and taken is not None:
                cond = insn.cond if taken else insn.cond ^ 1
            elif getattr(insn, 'sets_flags', False):
                if insn.op != 'CMP' or insn.imm is None or cond is None:
                    if cond is not None:
                        return None
                    continue
                count = {9: insn.imm + 1, 3: insn.imm}.get(cond)        # LS: up to and with it, CC: below it
                if count is None or not 0 < count <= MAX_TABLE:
                    return None
                return k, insn.rn, count, False
        return None

    def _masked(self, history):
        """Registers with few possible values and no comparison: the result of AND with 1, 3, 7..., or
        the top bits of a word. -> [(place in history, register, count, True)], the last one first"""
        out = []
        for k in range(len(history) - 2, -1, -1):
            _, insn, _ = history[k]
            count = None
            if insn.cond != ALWAYS or getattr(insn, 'rd', None) in (None, PC):
                continue
            if insn.op == 'AND' and insn.rm is None:
                count = insn.imm + 1
            elif insn.op == 'UBFX':
                count = 1 << insn.width
            elif insn.op == 'AND' and not insn.shift:
                # (Thumb has no AND with a number: it is in one of the two registers)
                before = self._run(history[:k], history[k][0])
                known = [v for v in (before.r[insn.rn], before.r[insn.rm]) if v is not None]
                count = known[0] + 1 if len(known) == 1 else None
            elif insn.op == 'MOV' and insn.shift and insn.shift[0] == 'lsr' and (insn.shift[1] or 0) > 21:
                count = 1 << (32 - insn.shift[1])
            if count and 1 < count <= MAX_TABLE and count & count - 1 == 0:
                out.append((k, insn.rd, count, True))
        return out

    def _run(self, history, at):
        """What is known after these instructions, whatever else holds"""
        t = _Tracer(self.image, self.arch)
        thumb = self._state_of(history) if history else False
        for a, insn, _ in history:
            if insn.flow or insn.cond != ALWAYS:
                for n in range(15):
                    if insn.flow in ('call', 'callx', 'computed-call') or _writes(insn) >> n & 1:
                        t.forget(n)
            else:
                t.step(insn, a, thumb)
        return t

    def _targets(self, f, history, limit, starts):
        """Where a jump goes for every value its register can have, or None"""
        where, register, count, after = limit
        targets, seen = [], set()
        for value in range(count):
            to = self._trace(history, where, register, value, after)
            if to is None or to[1] != f.thumb or not self.image.is_code(to[0]) or self._leaves(starts, f.entry, to[0]):
                return None                     # (a table of functions is no switch)
            if to[0] not in seen:
                seen.add(to[0])
                targets.append(to[0])
        return targets

    def _trace(self, history, where=None, register=None, value=None, after=False):
        """Works through the instructions before a jump. Before (or after) number `where` the register
        gets the value. -> (address, thumb) the jump goes to, or None if that can't be told"""
        t = _Tracer(self.image, self.arch)
        thumb = self._state_of(history)
        try:
            for k, (at, insn, taken) in enumerate(history):
                last = k == len(history) - 1
                if k == where and not after or where == -1 and last:
                    t.know(register, value)
                if insn.flow in ('jump', 'return') and not last:
                    continue                    # (the path is known already)
                if not last and insn.flow:
                    for n in (0, 1, 2, 3, 12, 14):      # a call before the switch: these are anybody's
                        t.forget(n)
                    t.flags = None
                    continue
                if not last and t.holds(insn.cond) is not True:
                    if t.holds(insn.cond) is None:
                        for n in range(15):
                            if _writes(insn) >> n & 1:
                                t.forget(n)
                    continue
                to = t.step(insn, at, thumb)
                if k == where and after:
                    t.know(register, value)
            for _ in range(16):                 # through a helper, until it jumps by what it computed
                if to is None:
                    return None
                at, thumb = to
                if history[-1][1].flow not in ('call', 'callx'):
                    return to
                while True:
                    insn = self.at(at, thumb)
                    if insn is None or not insn.regular:
                        return None
                    if t.holds(insn.cond) is None:
                        return None
                    known = insn.op == 'BX' and insn.rm != PC or insn.rd == PC
                    to = t.step(insn, at, thumb) if t.holds(insn.cond) else None
                    if to is not None:
                        if known:
                            return to
                        break
                    at += insn.size
        except ValueError:
            return None
        return None

    def _state_of(self, history):
        at, insn, _ = history[-1]
        return insn in (self.at(at, True), self.decoded.get((at, insn.cond, 'it')))

    # ---- is it code? ----
    def plausible(self, entry, thumb, starts=()):
        """A function at a place only a value points to, or None: every path has to end properly"""
        if entry & (1 if thumb else 3) or not self.image.is_code(entry):
            return None
        first = self.at(entry, thumb)
        if first is None or not first.regular or first.word == 0 or first.cond != ALWAYS:
            return None
        f = self.walk(entry, thumb, starts)
        if f.bad or len(f.code) < 1 or not self._ends(f):
            return None
        if any(not self.image.is_code(t[0]) for t in f.leaves_to()):
            return None
        return f

    @staticmethod
    def _ends(f):
        """Something in it returns or leaves (a run of data that happens to decode rarely does)"""
        return bool(f.tails or f.falls) or any(i.flow in ('return', 'computed') for i in f.code.values())


def discover(image, entries, arch, pointers=True, gaps=True, hints=(), progress=None):
    """-> Program with every function that can be found. entries are believed. hints are values that
    point to code (bit 0: Thumb), from a relocation table for instance: a function, or a place inside
    one. pointers: look at everything the code loads and the data holds; not for a module with
    a relocation table, where those are no addresses yet."""
    finder = Finder(image, arch)
    program = Program(image, arch)
    starts = {False: [], True: []}
    pending, added = [], []

    def add(key, why):
        if key in program.found_by or not image.is_code(key[0]) or key[0] & (1 if key[1] else 3):
            return
        program.found_by[key] = why
        added.append(key)
        bisect.insort(starts[key[1]], key[0])
        pending.append(key)

    def follow():
        while pending:
            key = pending.pop()
            f = finder.walk(*key, starts[key[1]])
            program.functions[key] = f
            for to in f.leaves_to():
                add(to, 'call')

    def settle():
        """Functions found later cut earlier ones shorter: walk those again until nothing changes"""
        while True:
            follow()
            changed = False
            for key, f in list(program.functions.items()):
                known = starts[key[1]]
                k = bisect.bisect_right(known, f.entry)
                if k < len(known) and known[k] < f.end:
                    fresh = finder.walk(*key, known)
                    if set(fresh.code) != set(f.code) or fresh.leaves_to() != f.leaves_to():
                        program.functions[key] = fresh
                        changed = True
                        for to in fresh.leaves_to():
                            add(to, 'call')
            if not changed and not pending:
                return

    for address, thumb in entries:
        add((address, thumb), 'entry')
    settle()

    def try_value(value):
        thumb = bool(value & 1)
        key = value & ~1, thumb
        if key in program.found_by or not image.is_code(key[0]) or 'THUMB' not in arch and thumb:
            return
        if key[0] in covered:       # inside a known function: a place to enter it, or no pointer at all
            if covered[key[0]] is thumb:
                program.pointed.add(value)
            return
        if finder.plausible(*key, starts[thumb]) is not None:
            add(key, 'pointer')

    covered = _covered(program)
    for value in hints:
        added.clear()
        try_value(value)
        if added:
            settle()
            for key in added:
                _cover(covered, program.functions[key])
    while pointers:
        before = len(program.found_by)
        covered = _covered(program)
        for f in list(program.functions.values()):
            for a in f.literals:
                value = image.read(a, 4)
                if value is not None:
                    try_value(value)
        for s in image.segments:
            if not s.code:
                for at in range(-s.address % 4, len(s.data) - 3, 4):
                    value = int.from_bytes(s.data[at:at + 4], 'little')
                    if value:
                        try_value(value)
        settle()
        if progress:
            progress(f'pointers: {len(program.found_by)} functions')
        if len(program.found_by) == before:
            break

    if gaps:
        _fill_gaps(program, finder, starts, add, settle)
    program.without_code = {key for key, f in program.functions.items() if not f.code}
    for key in program.without_code:
        del program.functions[key], program.found_by[key]
    _find_doors(program)
    return program


def _find_doors(program):
    """Addresses of instructions inside a function that the program makes or loads: a jump to where a
    pointer says may land there. (Between two instructions of the same kind: else it is a number.)"""
    values = set(program.pointed)
    for f in program.functions.values():
        values |= f.made | {v | 1 for v in f.made}
        values.update(program.image.read(a, 4) or 0 for a in f.literals)
    for f in program.functions.values():
        f.doors = {v & ~1 for v in values if v & 1 == f.thumb and v & ~1 in f.code and v & ~1 != f.entry}


def _covered(program):
    """Address -> which state's code covers it"""
    out = {}
    for f in program.functions.values():
        _cover(out, f)
    return out


def _cover(out, f):
    for a, i in f.code.items():
        for k in range(0, i.size, 2):
            out[a + k] = f.thumb
    for a in f.literals:
        out[a] = out[a + 2] = None


def _fill_gaps(program, finder, starts, add, settle):
    """What lies between known functions: whole functions nobody calls by a fixed address"""
    while True:
        covered = _covered(program)
        found = False
        for s in program.image.segments:
            if not s.code:
                continue
            at, state = s.address, False
            while at + 2 <= s.end:
                if at in covered:
                    if covered[at] is not None:
                        state = covered[at]
                    at += 2
                    continue
                first = at - 2 in covered or at == s.address
                for thumb in ((state, not state) if 'THUMB' in program.arch else (False,)):
                    if at & (1 if thumb else 3) or not first and not _starts_like_one(finder.at(at, thumb)):
                        continue
                    f = finder.plausible(at, thumb, starts[thumb])
                    if f is not None and first and len(f.code) < 3 and not _starts_like_one(finder.at(at, thumb)):
                        f = None        # (right behind a function another one may begin in any way, but not by chance)
                    if f is not None and not any(a in covered for a in f.code):
                        add((at, thumb), 'gap')
                        for a, i in f.code.items():
                            for k in range(0, i.size, 2):
                                covered[a + k] = thumb
                        for a in f.literals:
                            covered[a] = covered[a + 2] = None
                        found, state = True, thumb
                        break
                at += 2
        settle()
        if not found:
            return


def _starts_like_one(insn):
    """Between functions there is also data and filler; a function nobody points to is only believed
    when it saves its return address first, or is a one-step function"""
    if insn is None or not insn.regular or insn.cond != ALWAYS:
        return False
    if insn.op == 'STM' and insn.rn == isa.SP and insn.reglist >> LR & 1:
        return True
    return insn.op in ('BX',) and insn.rm == LR


def main():
    ap = argparse.ArgumentParser(description='Lists the functions found in a raw piece of ARM code.')
    ap.add_argument('file')
    ap.add_argument('--base', required=True, help='the address its first byte has, in hex')
    ap.add_argument('--entry', action='append', help='where it starts, in hex; a t behind it for Thumb (default: the base)')
    ap.add_argument('--arch', choices=sorted(isa.ARCHES), default='v6k')
    args = ap.parse_args()
    base = int(args.base, 16)
    with open(args.file, 'rb') as f:
        image = Image([Segment(base, f.read(), code=True)])
    entries = [(int(e.rstrip('t'), 16), e.endswith('t')) for e in args.entry or [args.base]]
    program = discover(image, entries, isa.ARCHES[args.arch])
    for key in sorted(program.functions):
        f = program.functions[key]
        print(f'{f.entry:08x}{"t" if f.thumb else " "} {len(f.code):5} instructions, {len(f.calls)} calls, {len(f.tables)} switches, '
              f'{len(f.unknown)} unknown jumps{", bad: " + str(len(f.bad)) if f.bad else ""}  ({program.found_by[key]})')
    print(f'{len(program.functions)} functions, {program.bytes_of_code()} bytes of code')


if __name__ == '__main__':
    main()
