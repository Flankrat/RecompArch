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
The tables for C++ exceptions, if there are any, name functions and places inside them (unwind.py).

Whether something "makes sense" is decided by the instructions themselves: every path must reach an
end without meeting a word that is no instruction or one no compiler writes (Insn.regular).

Switch tables aren't recognised by their looks. When a jump goes to a computed address and a
comparison before it limits a register, the instructions between the two are worked through once
for every value the register can have (_Tracer). That covers every compiler's way of writing a
switch, ARM or Thumb, tables of addresses, of bytes, and the library helpers that read a table behind
their own call (_helper).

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
from arm import isa, unwind  # noqa: E402
from arm.isa import ALWAYS, LR, PC  # noqa: E402

M32 = 0xFFFFFFFF
HISTORY = 24            # how many instructions before a computed jump are looked at
MAX_TABLE = 1024
PROLOGUE = 6            # how many instructions a function may begin with before it saves its return address
ROUNDS = 12             # how often discover() begins anew, at most


@dataclass
class Segment:
    """A piece of the program in memory. constant: nothing writes to it while the program runs. That is taken for granted for
    code, and is right where a program's code can't be written to (Nintendo 3DS, a Game Boy Advance cartridge). A program
    that runs in ordinary memory (Nintendo DS) may keep variables beside its code: discover() finds those that code writes by
    a fixed address (Program.written) and they are never read ahead of time, but not what is written through a pointer.
    Options.fold_constants=False of emit_functions.py reads every word while the program runs; the finder still uses the file's"""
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
    while the program runs (another module's addresses); what the file has there means nothing.
    written: the same for words the program itself writes (discover() fills it in)."""

    def __init__(self, segments, patched=()):
        self.segments = sorted(segments, key=lambda s: s.address)
        self.patched = frozenset(patched)
        self.written = frozenset()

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
        if constant and (self.patched or self.written):
            words = range(address & ~3, address + size, 4)
            if not self.patched.isdisjoint(words) or not self.written.isdisjoint(words):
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
    data: set = field(default_factory=set)          # addresses of switch tables' bytes, even ones
    made: set = field(default_factory=set)          # addresses it makes from PC
    fixed: dict = field(default_factory=dict)       # address of a computed jump that always goes to the same place
                                                    # (in tails), or to one of a few steps -> the addresses of the code that shows it
    lost: set = field(default_factory=set)          # calls that never come back: behind them is no code
    pads: set = field(default_factory=set)          # places only the unwinder of exceptions jumps to
    doors: set = field(default_factory=set)         # instructions in its middle that somebody holds the address
                                                    # of, so that a computed jump may go there (longjmp)
    cuts: dict = field(default_factory=dict)        # address of a computed jump (None: the unwinder) -> [(address, thumb)]:
                                                    # places it goes to that lie before this function or past another one's start.
                                                    # They become functions of their own
    far: set = field(default_factory=set)           # Thumb's BL used as a jump inside a function: a branch reaches 2 KB only (Finder._is_piece)
    backs: set = field(default_factory=set)         # returns by way of a register: POP {r1}; BX r1, as code for ARMv4T writes it
    guesses: dict = field(default_factory=dict)     # address -> what was decided there by how it looks, not by proof

    def __getattr__(self, name):
        """`code` of a function that the Blood program found (tools/blood_arm.py) is worked out when somebody asks for it"""
        lazy = self.__dict__.get('lazy_code')
        if name != 'code' or lazy is None:
            raise AttributeError(name)
        self.code = lazy.insns()
        return self.code

    def spans(self):
        """(address, size) of every instruction"""
        lazy = self.__dict__.get('lazy_code')
        return lazy.spans() if lazy is not None and 'code' not in self.__dict__ else ((a, i.size) for a, i in self.code.items())

    def size(self):
        """How many instructions it has"""
        return sum(1 for _ in self.spans())

    @property
    def key(self):
        return self.entry, self.thumb

    def leaves_to(self):
        """Every function it calls or goes on in"""
        return [*self.calls.values(), *self.tails.values(), *self.falls.values(), *(to for cut in self.cuts.values() for to in cut)]

    def next(self, at):
        """The address behind an instruction if the code goes on there, else None"""
        insn = self.code[at]
        ends = not isa.conditional(insn) and insn.flow in ('jump', 'return', 'computed', 'table') and at not in self.links
        traps = insn.op in ('UNDEF', 'BKPT', 'COP', 'COP2') and insn.cond == ALWAYS
        if ends or traps or insn.flow in ('call', 'callx') and at in self.tables or at in self.lost or at in self.far:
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
    found_by: dict = field(default_factory=dict)    # (address, thumb) -> entry, call, table, pointer or gap
    without_code: set = field(default_factory=set)  # (address, thumb) that something calls, but no instruction is there
    refused: set = field(default_factory=set)       # (address, thumb) that only a value or the exception table points to: begins like one, but
                                                    # not every path in it ends well; or all of it is code, but nothing in it ever
                                                    # ends. Not compiled. Data, or a fault of the finder
    missing: dict = field(default_factory=dict)     # (address, thumb) that code goes to, where instructions are,
                                                    # but that is no function -> who goes there. A fault of
                                                    # the finder's; nothing else tells of it
    written: dict = field(default_factory=dict)     # address of a word in a constant code segment that code writes to all the same -> who does:
                                                    # {addresses of instructions}. A variable beside the code
    pointed: set = field(default_factory=set)       # values found that point into a known function's middle

    def bytes_of_code(self):
        seen = set()
        for f in self.functions.values():
            for a, size in f.spans():
                seen.update(range(a, a + size, 2))
        return 2 * len(seen)


def _writes(insn):
    """The registers an instruction writes, as a bit mask. Too many are as bad as too few: a register that
    holds a table's address would be forgotten, and its switch not understood"""
    return insn.writes


def _moves_base(insn):
    """Whether a load or store changes its base register"""
    return insn.writeback if insn.op in ('LDRD', 'STRD') and insn.ext == 'v5te' else bool(getattr(insn, 'mem', None)) and insn.mem.writeback


def _stores(insn):
    return insn.op == 'STRD' if insn.ext == 'v5te' else bool(insn.mem) and insn.mem.store


def _is_ordinary(insn):
    """Something a compiler writes: no form ARM calls unpredictable, no half of a two-piece call alone"""
    return insn.regular and insn.op not in ('BL_PREFIX', 'BL_SUFFIX', 'BLX_PAIR') or _is_trap(insn)


def _is_filler(word):
    """NOPs that round functions up to a multiple of four bytes"""
    return word in (0, 0x46C0, 0xBF00, 0xE1A00000, 0xE320F000)


def _filler_at(image, at):
    """How many bytes of filler are here: 0, 2 or 4"""
    if at & 2 == 0 and image.read(at, 4) in (0, 0xE1A00000, 0xE320F000):
        return 4
    return 2 if image.read(at, 2) in (0x46C0, 0xBF00) or at & 2 and image.read(at, 2) == 0 else 0


def _is_trap(insn):
    """The instructions ARM keeps undefined for good (UDF): a program stops itself with them"""
    return insn.op == 'UNDEF' and (insn.word & 0x0FF000F0 == 0x07F000F0 if insn.size == 4 else insn.word >> 8 == 0xDE)


class _Tracer:
    """Works through a few instructions with one register known. Everything else starts unknown (None)
    and stays so until something known is put there."""

    def __init__(self, image, arch):
        self.image, self.arch = image, arch
        self.read = set()               # even addresses of the constants loaded since a register was given its value
        self.given = False
        self.r = [None] * 16
        self.same = list(range(16))     # registers holding the same unknown value have the same number here
        self.numbers = 16
        self.kept = {}                  # (base register, offset) -> the value stored there, or ('same', number): an
                                        # unknown one. Code compiled without optimisation keeps everything in memory
        self.flags = None               # (n, z, c, v) after a comparison of known values

    def know(self, n, value):
        """Register n turns out to hold this, and so does every register and place with a copy of it"""
        self.given = True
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

    def access(self, i, at, thumb):
        """Where a load or store goes -> (its lowest address, bytes, the base register afterwards or None), or None if that can't be told"""
        base = self.reg(i.rn, at, thumb)
        if base is None:
            return None
        if i.rn == PC and thumb:
            base &= ~3
        if i.ext == 'v5te':                         # LDRD, STRD
            offset = i.imm if i.rm is None else self.reg(i.rm, at, thumb)
            size, add, before = 8, i.up, i.pre
        else:
            m = i.mem
            size, add, before = m.size * m.count, m.add, m.index
            if getattr(i, 'vectors', None):         # NEON VLD1-4, VST1-4: always at the base; the base moves by the bytes (imm) or by rm
                size = max(o for _, o in i.vectors) + (1 << i.width)
                step = i.imm if i.rm is None else self.reg(i.rm, at, thumb)
                return base & M32, size, None if step is None else base + step & M32
            if i.reglist is not None or i.op in ('VLDM', 'VSTM'):
                move = size if i.reglist is not None else i.imm
                first = base + (4 if before and i.reglist is not None else 0) if add else base - move + (0 if before else 4)
                return first & M32, size, base + (move if add else -move) & M32
            # (rm is no offset in these: it's what is stored. Thumb-2's LDREX/STREX have an offset of their own in imm; ARM's have none)
            offset = (i.imm or 0) if m.exclusive or i.op in ('SWP', 'SWPB') or i.rm is None else self.operand(i, at, thumb)
        moved = None if offset is None else base + (offset if add else -offset) & M32
        return None if before and moved is None else (moved if before else base, size, moved)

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
                elif i.op == 'ADD' and i.imm == 0 and i.rn not in (None, PC, i.rd):     # (old Thumb code copies with ADDS r0, r1, #0)
                    self.same[i.rd] = self.same[i.rn]
            return None
        if i.op == 'LDR':
            m = i.mem
            base = isa.reads_pc_as(at, thumb) & (~3 if thumb else ~0) if i.rn == PC else self.r[i.rn]
            offset = i.imm if i.rm is None else self.operand(i, at, thumb)
            v = held if isinstance(held, int) and m.size == 4 else None
            if v is None and base is not None and offset is not None:
                moved = base + (offset if m.add else -offset) & M32
                v = self.image.read(moved if m.index else base, m.size, constant=True)
                if self.given and (i.rn != PC or i.rm is not None):
                    self.read.update(range((moved if m.index else base) & ~1, (moved if m.index else base) + m.size, 2))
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
            place = None if base is None or k is None else base + k * i.mem.size & M32
            v = None if place is None else self.image.read(place, i.mem.size, constant=True)
            if self.given and place is not None:
                self.read.update(range(place & ~1, place + i.mem.size, 2))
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
        reach = self.access(i, at, thumb) if _moves_base(i) else None
        for n in range(15):
            if _writes(i) >> n & 1:
                self.r[n] = None
        if reach:
            self.r[i.rn] = reach[2]
        self.flags = None
        return None


class Finder:
    def __init__(self, image, arch):
        self.image, self.arch = image, arch
        self.decoded = {}
        self.read16 = lambda a: image.read(a, 2, code=True)
        self.read32 = lambda a: image.read(a, 4, code=True)
        self.helpers = {}
        self.pads = {}                  # address of a function -> places inside it that only exceptions lead to
        self.labels = {}                # (address, thumb) of a function -> the places its table of labels names
        self.label_words = {}           # (address, thumb) of a function -> where that table's words are
        self.borrowed = set()           # those of them whose table is known to be another switch's
        self.borders = set()            # (address, thumb): where a function of that state certainly begins, right behind a call in
                                        # code of the other state (_borders)
        self.answers = {}               # (address, thumb) of a function -> _answers_in_flags()
        self.pieces = {}                # address in Thumb code -> _is_piece()
        self.endless = False            # what plausible() was asked about last is all code, but nothing in it ever ends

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
        barred = varied = frozenset()
        self.known = {}                 # address of a computed jump -> what _explain() found out for it
        while True:
            f = self._follow(entry, thumb, starts, barred, varied)
            # A register held a constant on the way that was followed first. If another way joins in after
            # the constant was made, the jump may go elsewhere
            joined = {at for at, shown in f.fixed.items() if not f.labels.isdisjoint(shown[1:])}
            if joined:
                varied |= joined
                continue
            # Constants that the code itself loads can't be code: a path that ran into them did so
            # behind a call that never comes back
            wrong = {a for a in f.literals if a in f.code or thumb and a + 2 in f.code} - barred
            if wrong:
                barred |= wrong
            elif not self._explain(f):
                return f

    def _explain(self, f):
        """Computed jumps that couldn't be told from the instructions right before them: a switch in a loop whose
        table's address was put into a register long before, for instance. For those it is worked out what the
        registers hold there, whichever way the function was gone through. True if that is something new for
        one of them: then the function is followed again. What was found in an earlier round is held
        against the code found since: a register that turns out to hold something else on another way isn't known."""
        jumps = {at: h for at, h in self.histories.items() if at in f.code and (at in f.unknown or at in self.known)}
        if not jumps:
            return False
        held = self._constants(f)
        news = False
        for at, history in jumps.items():
            now = held.get(history[0][0])
            if now is None:
                continue
            old = self.known.get(at)
            if old is not None:
                now = [v if v == o else None for v, o in zip(now, old)]
            elif not any(v is not None for v in now):
                continue
            if now != old:
                self.known[at] = now
                news = True
        return news

    def _constants(self, f):
        """What the registers hold before each instruction of a function: a number if it is the same on every
        way there, else None -> {address: [value or None] * 16}"""
        held = {at: [None] * 16 for at in (f.entry, *f.pads) if at in f.code}
        todo = list(held)
        while todo:
            at = todo.pop()
            insn = f.code[at]
            t = _Tracer(self.image, self.arch)
            t.r = list(held[at])
            if at in f.far:
                gone = [LR]
            elif insn.flow in ('call', 'callx', 'computed-call', 'exception') or at in f.links:
                gone = [0, 1, 2, 3, 12, LR]
            elif insn.flow or insn.cond != ALWAYS:
                gone = [n for n in range(15) if _writes(insn) >> n & 1]
            else:
                gone = []
                t.step(insn, at, f.thumb)
            for n in gone:
                t.r[n] = None
            onward = [f.next(at), *f.tables.get(at, ())]
            if insn.flow == 'jump' or at in f.far:
                onward.append(isa.target_of(insn, at, f.thumb)[0])
            for to in onward:
                if to not in f.code:
                    continue
                old = held.get(to)
                new = t.r if old is None else [a if a == b else None for a, b in zip(old, t.r)]
                if new != old:
                    held[to] = list(new)
                    todo.append(to)
        return held

    def _follow(self, entry, thumb, starts, barred, varied):
        f = Function(entry, thumb)
        self.varied = varied
        self.histories = {}             # address of a computed jump -> the instructions before it
        todo = [(entry, ())]
        for pad in self.pads.get(entry, ()):
            if not self._leaves(starts, entry, pad):
                f.pads.add(pad)
                f.labels.add(pad)
                todo.append((pad, ()))
            else:
                f.cuts.setdefault(None, []).append((pad, thumb))
        while todo:
            at, history = todo.pop()
            it = ()                 # Thumb-2's IT: the conditions of the next instructions. Nothing jumps into them
            while at not in f.code:
                if at != entry and self._is_start(starts, at):
                    f.falls[history[-1][0]] = at, thumb      # runs on into the next function
                    break
                insn = self.at(at, thumb)
                if it and insn is not None:
                    insn = self.within(at, insn, it[0])     # (before anything asks whether it is conditional)
                it = it[1:]
                # (behind a call only if the call was made: a jump written as BL leads here without one)
                before, behind = history[-1] if history and not history[-1][2] else None, at
                for a, i, _ in reversed(history if before else ()):         # (over filler, up to a call)
                    if a + i.size != behind or not (_is_filler(i.word) or i.flow):
                        break
                    before, behind = (a, i, None), a
                    if i.flow:
                        break
                if before and before[1].flow in ('call', 'callx', 'computed-call') and before[1].cond == ALWAYS and before[0] + before[1].size <= at and (
                        insn is None or not _is_ordinary(insn) or at in barred or self._other_begins(at, thumb) or
                        insn.size == 4 and insn.word >> 24 == 0 and not self._answers_in_flags(f.calls.get(before[0]))):
                    # (not after a call under a condition: when it isn't made, the code behind it runs)
                    f.guesses[before[0]] = 'a call that never comes back'
                    f.lost.add(before[0])       # (a word 00xxxxxx would be an ANDEQ and its like: the first thing after a call
                    break                       # only where that call's answer is in the flags)
                if insn is None or not _is_ordinary(insn):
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
                if flow == 'call' and thumb and not self._helper(target) and self._is_piece(target[0]):
                    f.far.add(at)
                if flow == 'jump' or at in f.far:
                    if self._leaves(starts, entry, target[0]):
                        f.tails[at] = target
                    else:
                        f.labels.add(target[0])
                        todo.append((target[0], history[:-1] + ((at, insn, True),)))
                    if at in f.far:
                        break
                elif flow in ('call', 'callx'):
                    f.calls[at] = target
                    helper = self._helper(target)
                    if helper:
                        if not self._table(f, at, history, todo, starts, helper):
                            f.unknown.add(at)
                        break
                elif flow in ('computed', 'table') and self._links(history, after, thumb):
                    f.links.add(at)
                elif flow == 'computed' and self._from_stack(history):
                    f.backs.add(at)
                elif flow in ('computed', 'table') and not self._table(f, at, history, todo, starts):
                    f.unknown.add(at)
                elif flow == 'exception':
                    if insn.op in ('UNDEF', 'BKPT', 'COP', 'COP2') and insn.cond == ALWAYS:
                        break
                if not isa.conditional(insn) and flow not in ('call', 'callx', 'computed-call', 'exception') and at not in f.links:
                    break
                history = history[:-1] + ((at, insn, False),)
                at = after
            else:
                self._second_way(f, at, history, todo, starts)
        return f

    def _second_way(self, f, at, history, todo, starts):
        """A computed jump that was reached first on a way without the comparison: CMP r0, #90; BLS 1f; BL abort; 1: BL helper,
        where nobody knew that the first call never comes back. The branch, which comes later, says how many values there are"""
        for _ in range(HISTORY):
            insn = f.code[at]
            history = history[-HISTORY:] + ((at, insn, None),)
            if insn.flow:
                break
            at += insn.size
            if at not in f.code:
                return
        if at in f.unknown and self._table(f, at, history, todo, starts, self._helper(f.calls[at]) if at in f.calls else None):
            f.unknown.discard(at)

    @staticmethod
    def _from_stack(history):
        """Whether a BX goes where a word just taken from the stack says: a return, as far as anybody can tell. (If it is
        none, nothing is lost: the function is left, and whoever called it sees that the program is elsewhere)"""
        jump = history[-1][1]
        if jump.op != 'BX' or jump.rm in (PC, isa.SP):
            return False
        for _, insn, _ in reversed(history[:-1]):
            if insn.flow:
                return False
            if _writes(insn) >> jump.rm & 1:
                return insn.op == 'LDM' and insn.rn == isa.SP and insn.mem.writeback and insn.cond == ALWAYS
        return False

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

    def _is_piece(self, start):
        """Whether a place that Thumb code goes to with BL lies inside a function, so that the BL is a jump. Thumb's branch reaches
        2 KB, and in longer functions compilers write BL instead: they have saved LR before, so it may be lost. Such a place either
        gives back more of the stack than it took (its function's own frame) and leaves, or it loses LR without having saved it and
        never returns to it. A function can do neither. If one did, the jump would still be right: LR is set, and
        nothing comes back."""
        if 'THUMB2' in self.arch:               # (a branch reaches 16 MB there)
            return False
        if start not in self.pieces:
            self.pieces[start] = not self.begins(start, True) and self._gives_back(start)
        return self.pieces[start]

    def _gives_back(self, start):
        todo, seen, lost, returns = [(start, False, 0, 0)], set(), False, False
        while todo and len(seen) < 20000:
            # gone: LR was overwritten by a call; depth: bytes of stack given back since the start, None: unknown;
            # popped: registers with a word from the stack (bits 0-15), with a word from the literal pool (bits 16-31)
            at, gone, depth, popped = place = todo.pop()
            insn = self.at(at, True) if place not in seen else None
            seen.add(place)
            if insn is None or not _is_ordinary(insn):
                continue
            above = depth is None or depth > 0
            if insn.flow == 'computed' and insn.op in ('BX', 'MOV'):
                if above and popped >> insn.rm & 1:         # (pop {r1}; bx r1)
                    return True
                # (ldr r3, =g; bx r3: a tail call to a fixed place, which comes back to LR as it is: so may a function. A switch's
                # jump takes its register from a table, not from the literal pool, and stays what it was)
                returns |= not gone and bool(popped >> 16 + insn.rm & 1)
                continue
            if insn.flow == 'return':
                if insn.rn == isa.SP:
                    if depth is None or depth + 4 * insn.mem.count > 0:
                        return True
                else:
                    returns |= not gone
                continue
            if getattr(insn, 'reads', 0) >> LR & 1 or insn.op == 'STM' and insn.reglist >> LR & 1:     # (LR is kept: a function)
                returns |= not gone
                continue
            if insn.rn == isa.SP and insn.op in ('STM', 'LDM'):
                depth = None if depth is None else depth + (4 if insn.op == 'LDM' else -4) * insn.mem.count
            elif insn.op in ('ADD', 'SUB') and insn.rd == insn.rn == isa.SP and insn.imm is not None:
                depth = None if depth is None else depth + (insn.imm if insn.op == 'ADD' else -insn.imm)
            elif _writes(insn) >> isa.SP & 1:
                depth = None
            written = _writes(insn) & 0xFFFF
            popped = popped & ~(written << 16) | insn.reglist if insn.op == 'LDM' and insn.rn == isa.SP else popped & ~(written | written << 16)
            if insn.op == 'LDR' and insn.rn == PC and insn.rm is None and insn.rd is not None:
                popped |= 1 << 16 + insn.rd
            if insn.flow in ('call', 'callx', 'computed-call'):
                lost |= not gone
                gone, popped = True, popped & 0xFF00FF0
                if insn.flow == 'call' and not self.begins(isa.target_of(insn, at, True)[0], True):      # (that may be a jump, too)
                    todo.append((isa.target_of(insn, at, True)[0], gone, depth, popped))
            elif insn.flow == 'jump':
                todo.append((isa.target_of(insn, at, True)[0], gone, depth, popped))
            elif insn.flow not in (None, 'exception') or insn.op in ('UNDEF', 'BKPT', 'COP', 'COP2'):
                continue
            if insn.flow != 'jump' or insn.cond != ALWAYS:
                todo.append((at + insn.size, gone, depth, popped))
        return lost and not returns and len(seen) < 20000

    # ---- switches ----
    def _helper(self, target):
        """Whether a call's target reads the words behind the call (a switch table there) -> None, 'limits' or 'limited'.
        limits: one of its first instructions loads through LR. The number is in r3, and past the table's end it takes
        the last entry (armcc). limited: it copies LR and drops the lowest bit or two, loads through the copy, and
        writes LR anew: GCC's __gnu_thumb1_case_uqi and its like. The number is in r0, and the program has compared it before"""
        if target not in self.helpers:
            address, thumb = target
            found, held, number = None, {LR}, {0}       # (registers with the address behind the call; with the number or a multiple of it)
            for _ in range(12):
                insn = self.at(address, thumb)
                if insn is None or not insn.regular:
                    break
                if insn.op == 'LDR' and insn.rn == LR:
                    found = 'limits'
                    break
                if insn.op == 'BX' and insn.rm == PC:            # (Thumb stepping over into ARM code)
                    address, thumb = isa.reads_pc_as(address, thumb) & ~3, False
                    continue
                if insn.op == 'LDR' and not found and insn.rm is not None and (insn.rn in held and insn.rm in number or insn.rn in number and insn.rm in held):
                    found = 'reads'
                elif insn.flow or _writes(insn) >> LR & 1:
                    found = 'limited' if found and insn.op in ('ADD', 'MOV') and insn.rd == LR else None
                    break
                elif insn.op == 'STM' and insn.reglist >> LR & 1:      # (an ordinary function that saves it)
                    break
                gone = {n for n in range(15) if _writes(insn) >> n & 1}
                kept = insn.op in ('MOV', 'ADD', 'SUB', 'BIC') and (insn.rm if insn.op == 'MOV' else insn.rn) in held and (insn.op == 'MOV' or insn.rm is None)
                held = held | gone if kept else held - gone
                number = number | gone if insn.op == 'MOV' and insn.rm in number else number - gone
                address += insn.size
            self.helpers[target] = found if found != 'reads' else None
        return self.helpers[target]

    def _other_begins(self, at, thumb):
        """Whether a function in the other state (ARM code behind Thumb code, or Thumb behind ARM) begins here: one that is
        known, or a PUSH with the return address where the same bytes make no sense for the state we are in"""
        if 'THUMB' not in self.arch:
            return False
        if (at, not thumb) in self.borders:
            return True
        if thumb:
            behind = self.at(at + 2, True)
            return at & 3 == 0 and _saves_return(self.at(at, False)) and (behind is None or not _is_ordinary(behind))
        # (as an ARM instruction this would need a condition, and a call leaves the flags to anybody)
        return self.read16(at) is not None and self.read16(at) >> 8 == 0xB5 and (self.read16(at + 2) or 0) >> 12 < 14

    def _answers_in_flags(self, target):
        """Whether a function gives its answer in the flags, as ARM's __aeabi_cdcmpeq does: on some way through it the
        last thing to set them is a comparison that nothing in it asks about any more"""
        if target is None or target in self.answers:
            return self.answers.get(target, False)
        todo, seen, found = [(target, False)], set(), False
        while todo and not found and len(seen) < 500:
            (at, thumb), asked = place = todo.pop()         # (asked: such a comparison is waiting)
            insn = self.at(at, thumb) if place not in seen else None
            seen.add(place)
            if insn is None or not _is_ordinary(insn):
                continue
            if insn.flow == 'return' and insn.cond == ALWAYS:
                found = asked
                continue
            if insn.op in isa.COMPARES or insn.op == 'MSR':
                asked = True
            elif insn.cond != ALWAYS or getattr(insn, 'sets_flags', False) or insn.flow in ('call', 'callx', 'computed-call'):
                asked = False
            if insn.flow == 'jump':
                todo.append((isa.target_of(insn, at, thumb), asked))
            if insn.cond != ALWAYS or insn.flow in (None, 'call', 'callx', 'computed-call'):
                todo.append(((at + insn.size, thumb), asked))
        self.answers[target] = found
        return found

    def _table(self, f, at, history, todo, starts, call=None):
        """Works out where a computed jump can go, and follows it. call: what _helper() says of a call that reads a
        table. False if it can't be told."""
        to = None if call or at in self.varied else self._trace(history)
        if to is not None and self.image.is_code(to[0]):
            f.tails[at] = to                    # always the same place: a jump too far for a branch
            for n in range(1, len(history) + 1):
                if self._trace(history[-n:]) == to:
                    f.fixed[at] = [a for a, _, _ in history[-n:]]
                    break
            return True
        self.histories[at] = history
        limited = self._limit(history, call == 'limits')
        limits = [limited] if limited else []
        limits += [] if call == 'limits' else self._masked(history)
        for limit in limits:
            if isinstance(limit[2], list):
                targets, cut = None if at in self.varied else self._steps(f, at, history, limit, starts), []
                if targets:
                    break
                continue
            targets, cut = self._targets(f, history, limit, starts, self.known.get(at))
            if targets:
                break
            if cut and history[-1][1].op in ('TBB', 'TBH'):         # (all of its places lie behind another function's start)
                f.cuts[at] = [(t, f.thumb) for t in cut]
                return True
        else:
            if call:
                return False
            guess = 'a switch without a limit'
            targets, cut = self._unlimited(f, history, starts)
            if not targets:
                guess = 'a jump into a row of steps'
                targets, cut = self._parted(f, self._row(f, history, starts, limited) or (), starts)
            if not targets and f.key in self.labels:
                guess = 'a table of labels'
                if f.key in self.borrowed:      # (its places are followed, but this jump's own table hasn't been found)
                    f.unknown.add(at)
                targets, cut = self._parted(f, self.labels[f.key], starts)
            if targets:
                f.guesses[at] = guess
        if cut:
            f.cuts[at] = [(t, f.thumb) for t in cut]
        if not targets:
            return False
        f.tables[at] = targets
        for t in targets:
            f.labels.add(t)
            todo.append((t, ()))
        return True

    def _parted(self, f, targets, starts):
        """Places a jump goes to -> (those in this function, those before its start or past another function's), each once.
        The start of another function may be one only because a number somewhere looks like a pointer"""
        inside, cut = {}, {}
        for t in targets:
            if not self._leaves(starts, f.entry, t):
                inside[t] = None
            else:
                cut[t] = None
        return list(inside), list(cut)

    def _limit(self, history, helped):
        """The comparison that limits a register before the jump -> (its place in history, register, the values, False)"""
        jump_at, jump, _ = history[-1]
        if helped:
            return -1, 3, range(256), False    # (the helper limits r3 itself: past the end it takes the last entry)
        cond = None
        if jump.cond != ALWAYS:
            cond = jump.cond
        for k in range(len(history) - 2, -1, -1):
            _, insn, taken = history[k]
            if cond is None and insn.flow in ('jump', 'return') and insn.cond != ALWAYS and taken is not None:
                cond = insn.cond if taken else insn.cond ^ 1
            elif getattr(insn, 'sets_flags', False):
                if cond is None:
                    continue
                most = insn.imm if insn.op == 'CMP' else None
                if insn.op == 'CMP' and most is None and insn.rm is not None and not getattr(insn, 'shift', None):
                    # (a number that doesn't fit into the instruction: MOVW r5, #1003; CMP r0, r5)
                    most = self._run(history[:k], history[k][0]).r[insn.rm]
                if most is None:
                    return None
                count = {9: most + 1, 3: most}.get(cond)        # LS: up to and with it, CC: below it
                if count is None or not 0 < count <= MAX_TABLE:
                    return None
                return k, insn.rn, range(count), False
        return None

    def _masked(self, history):
        """Registers with few possible values and no comparison: the result of AND with 1, 3, 7..., or the top
        bits of a word -> [(place in history, register, the values, True)], the last one first. AND with any other
        number of ten bits or fewer comes with them, but only _steps() may use it: see there"""
        out = []
        for k in range(len(history) - 2, -1, -1):
            _, insn, _ = history[k]
            count = mask = None
            if insn.cond != ALWAYS or getattr(insn, 'rd', None) in (None, PC):
                continue
            if insn.op == 'AND' and insn.rm is None:
                mask = insn.imm
            elif insn.op == 'UBFX':
                count = 1 << insn.width
            elif insn.op == 'AND' and not insn.shift:
                # (Thumb has no AND with a number: it is in one of the two registers)
                before = self._run(history[:k], history[k][0])
                known = [v for v in (before.r[insn.rn], before.r[insn.rm]) if v is not None]
                mask = known[0] if len(known) == 1 else None
            elif insn.op == 'MOV' and insn.shift and insn.shift[0] == 'lsr' and (insn.shift[1] or 0) > 21:
                count = 1 << (32 - insn.shift[1])
            if mask and mask & mask + 1:
                bits = [1 << b for b in range(32) if mask >> b & 1]
                if len(bits) <= MAX_TABLE.bit_length() - 1:
                    out.append((k, insn.rd, [sum(b for n, b in enumerate(bits) if v >> n & 1) for v in range(1 << len(bits))], True))
                continue
            count = count or mask and mask + 1
            if count and 1 < count <= MAX_TABLE and count & count - 1 == 0:
                out.append((k, insn.rd, range(count), True))
        return out

    def _run(self, history, at):
        """What is known after these instructions, whatever else holds"""
        t = _Tracer(self.image, self.arch)
        thumb = self._state_of(history) if history else False
        for a, insn, taken in history:
            if insn.flow or insn.cond != ALWAYS:
                for n in range(15):
                    if insn.flow in ('call', 'callx', 'computed-call') and not taken or _writes(insn) >> n & 1:
                        t.forget(n)
            else:
                t.step(insn, a, thumb)
        return t

    def _targets(self, f, history, limit, starts, known=None):
        """Where a jump goes for every value its register can have -> as _parted(), or (None, [])"""
        where, register, values, after = limit
        targets, read = [], set()
        for value in values:
            to = self._trace(history, where, register, value, after, known)
            if to is None or to[1] != f.thumb or not self.image.is_code(to[0]):
                return None, []
            read |= self.tables_read
            targets.append(to[0])
        inside, cut = self._parted(f, targets, starts)
        # (else a table of functions, which is no switch. TBB and TBH go by distances, so theirs is one wherever a function seems to begin)
        if inside or cut and history[-1][1].op in ('TBB', 'TBH'):
            f.data |= read
        return inside, cut

    def _steps(self, f, at, history, limit, starts):
        """A jump into written-out steps by some bits of a number: newlib's memcpy for ARMv7 copies its last bytes with
        AND r3, r2, #56; RSB r3, r3, #52; ADD PC, PC, r3. The places, or None.
        Not for a switch with a table. There the code before the jump may have sent some of the values elsewhere, and
        for those nothing is in the table: what is read is another table's, and its places would cut other functions in
        pieces. So: no table read, every place behind the jump and in this function, and no other way joins in between."""
        where, register, values, after = limit
        places = set()
        for value in values:
            to = self._trace(history, where, register, value, after)
            if to is None or to[1] != f.thumb or self.tables_read or not self.image.is_code(to[0]) or to[0] <= at or self._leaves(starts, f.entry, to[0]):
                return None
            places.add(to[0])
        f.fixed[at] = [a for a, _, _ in history[where:]]    # (walk() looks whether another way joins in)
        return sorted(places)

    def _row(self, f, history, starts, limited):
        """ADD PC, PC, r, LSL #n without a limit: a jump into a row of steps written out one after the other
        (a division bit by bit, a copy loop), further in for fewer steps. Every step up to the row's end."""
        at, jump, _ = history[-1]
        if jump.op == 'MOV':
            return self._far_row(f, history, starts)
        if f.thumb or jump.op != 'ADD' or jump.rn != PC or jump.rm in (None, PC) or jump.shift and (jump.shift[0] != 'lsl' or jump.shift[1] is None):
            return None
        size = 1 << jump.shift[1] if jump.shift else 4
        register, first_look = jump.rm, True
        for _, insn, _ in reversed(history[:-1]):           # (a step of three instructions: r + r * 2 before it)
            if limited and register == limited[1]:
                return None                                 # (a limit, and still no targets: that isn't understood)
            if not _writes(insn) >> register & 1:
                continue
            if insn.op == 'LDR' and not (insn.rn == isa.SP and insn.rm is None):
                return None                                 # (a number out of a table: a switch that isn't understood)
            if first_look and insn.op == 'ADD' and insn.rn == insn.rm and insn.shift and insn.shift[0] == 'lsl' and insn.shift[1]:
                size *= 1 + (1 << insn.shift[1])
            first_look = False
            made_of = {n for n in (insn.rn, insn.rm) if n is not None}
            if insn.op not in isa.DATA_OPS or len(made_of) != 1 or PC in made_of:
                break
            register, = made_of
        if size & 3:
            return None
        first = to = at + 8
        end = first + 4 * MAX_TABLE
        kind = getattr(self.at(first, False), 'flow', None)
        while to < end and not self._leaves(starts, f.entry, to):
            insn = self.at(to, False)
            if insn is None or not _is_ordinary(insn) or kind and insn.flow != kind:
                break
            to += 4
            if not kind and insn.flow:                      # (the row ends in a jump or return, which is the last target)
                break
        return list(range(first, to, size)) if to - first >= 2 * size else None

    def _far_row(self, f, history, starts):
        """The same by way of a register, as libgcc divides in Thumb: ADR r2, first; ADD r3, r2, r3, LSL #4; MOV PC, r3. The
        number of the step comes from arithmetic, not from memory; its steps go on to the first jump or return.
        In a large program some number looks like a pointer into the row, and a function seems to begin there. A row whose
        32 steps are all alike goes on all the same: the places behind such a start are given back too (_parted())"""
        jump = history[-1][1]
        if jump.rm in (None, PC) or jump.shift or jump.cond != ALWAYS:
            return None
        k = next((k for k in range(len(history) - 2, -1, -1) if _writes(history[k][1]) >> jump.rm & 1), None)
        add = history[k][1] if k is not None else None
        if not add or add.op != 'ADD' or add.cond != ALWAYS or add.rm in (None, PC) or not add.shift or add.shift[0] != 'lsl' or not 1 < (add.shift[1] or 0) < 8:
            return None
        first = self._run(history[:k], history[k][0]).r[add.rn] if add.rn not in (None, PC) else None
        made = next((i for _, i, _ in reversed(history[:k]) if _writes(i) >> add.rm & 1), None)
        if first is None or made is None or made.op == 'LDR' or first <= history[-1][0] or self._leaves(starts, f.entry, first):
            return None
        # (a step for each bit of a number, at most, and behind the last one what brings the result back)
        to, end, size = first, first + (32 << add.shift[1]) + 16, 1 << add.shift[1]
        step, alike, parted = {}, True, False
        while to <= end:
            insn = self.at(to, f.thumb)
            if insn is None or not _is_ordinary(insn):
                return None
            place = to - first
            if place < size:
                step[place] = insn.op
            elif place < 32 * size:
                alike = alike and step.get(place % size) == insn.op
            parted = parted or self._leaves(starts, f.entry, to)
            to += insn.size
            if insn.flow:
                break
        else:
            return None
        if parted and (not alike or to - first <= 32 * size):
            return None
        return [t for t in range(first, to, size)] if to - first >= 2 * size else None

    def _unlimited(self, f, history, starts):
        """A switch whose other cases the program's author ruled out has no comparison, only a table
        behind the jump. It ends where the first of its targets begins, or with the first entry that leads nowhere."""
        after = history[-1][0] + history[-1][1].size
        for k in range(len(history) - 1, -1, -1):
            _, insn, _ = history[k]
            if insn.op == 'LDR' and insn.rn != PC and insn.cond == ALWAYS or insn.op in ('TBB', 'TBH') and insn.rn == PC:
                break
        else:
            return None, []
        where, register, step = k, insn.rm, 1 if insn.shift or insn.op in ('TBB', 'TBH') else insn.mem.size
        if insn.rm is None:         # (Thumb: ADD r, PC; LDRH r, [r, #n]: the register before the ADD counts the table's bytes)
            for where in range(k - 1, -1, -1):
                add = history[where][1]
                if add.op == 'ADD' and add.rd == insn.rn and add.rm == PC:
                    break
            else:
                return None, []
            register, step = add.rn, insn.mem.size
        if k < len(history) - 1 and any(i.flow for _, i, _ in history[k:-1]):
            return None, []
        targets, read = [], set()
        for value in range(MAX_TABLE):
            to = self._trace(history, where, register, value * step)
            at = min(self.tables_read, default=None)
            if at is None or at > after + 4:            # (a table elsewhere: nothing says where it ends)
                if not targets:
                    return None, []
            if at < after:
                continue                                # (the first case isn't 0, and the table's address allows for that)
            if at >= min((t for t in targets if t > after), default=at + 1) or to is None or to[1] != f.thumb or not self.image.is_code(to[0]):
                break
            first = self.at(*to)
            if first is None or not first.regular or after <= to[0] <= at:
                break
            read |= self.tables_read
            # (a case that can't happen may lead to the function's end, which is the next one's start)
            if to[0] not in targets and (to[0] == f.entry or not self._is_start(starts, to[0])):
                targets.append(to[0])
        inside, cut = self._parted(f, targets, starts)
        if len(inside) < 2:
            return None, []
        f.data |= read
        return inside, cut

    def _trace(self, history, where=None, register=None, value=None, after=False, known=None):
        """Works through the instructions before a jump. Before (or after) number `where` the register
        gets the value. known: what the registers hold before the first of them. -> (address, thumb) the
        jump goes to, or None if that can't be told"""
        t = _Tracer(self.image, self.arch)
        t.r = list(known or t.r)
        self.tables_read = t.read
        thumb = self._state_of(history)
        try:
            for k, (at, insn, taken) in enumerate(history):
                last = k == len(history) - 1
                if k == where and not after or where == -1 and last:
                    t.know(register, value)
                if not last and (insn.flow in ('jump', 'return') or taken):
                    if insn.flow in ('call', 'callx'):
                        t.forget(LR)            # (a jump written as BL)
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

    # ---- tables of labels ----
    def pointer_runs(self):
        """Rows of four or more words in the program that all point into code -> [[(where it is, value)]]"""
        runs = []
        for s in self.image.segments:
            row = []
            for at in range(-s.address % 4, len(s.data) - 3, 4):
                value = int.from_bytes(s.data[at:at + 4], 'little')
                if value and self.image.is_code(value & ~1):
                    row.append((s.address + at, value))
                    continue
                if len(row) > 3:
                    runs.append(row)
                row = []
            if len(row) > 3:
                runs.append(row)
        return runs

    def find_labels(self, f, starts, runs):
        """An interpreter's main loop often jumps by a table of its own labels ("computed goto"). The table may
        lie anywhere, but it is a row of addresses that all lie inside this function, and none of them looks
        like a function's start. True if there is one that wasn't known."""
        k = bisect.bisect_right(starts, f.entry)
        end = starts[k] if k < len(starts) else self.image.segment(f.entry).end
        found, words = set(), set()
        for run in runs:
            row, places = [], []
            # (GCC gives Thumb labels without bit 0, and functions with it: a table of functions may follow directly)
            run = [(at, v if n == 0 or v & 1 == run[n - 1][1] & 1 else -v) for n, (at, v) in enumerate(run)] + [(0, 0)]
            for at, value in run:
                inside = f.entry < abs(value) & ~1 < end
                if inside and value > 0:
                    row.append(value & ~1)
                    places.append(at)
                    continue
                if len(row) > 3:
                    firsts = [self.at(t, f.thumb) for t in set(row)]
                    if all(i is not None and _is_ordinary(i) and (i.op == 'BX' or not _starts_like_one(i)) for i in firsts):
                        found.update(row)
                        words.update(places)
                row, places = [abs(value) & ~1] * inside, [at] * inside
        if not found or found <= set(self.labels.get(f.key, ())):
            return False
        self.labels[f.key] = sorted(found)
        self.label_words[f.key] = words
        return True

    # ---- is it code? ----
    def plausible(self, entry, thumb, starts=()):
        """A function at a place only a value points to, or None: every path has to end properly"""
        self.endless = False
        if entry & (1 if thumb else 3) or not self.image.is_code(entry):
            return None
        first = self.at(entry, thumb)
        if first is None or not first.regular or _is_filler(first.word) or first.cond != ALWAYS:
            return None
        f = self.walk(entry, thumb, starts)
        if f.bad or len(f.code) < 1 or any(not self.image.is_code(t[0]) for t in f.leaves_to()):
            return None
        # (one that saves its return address may also go round for ever, as a thread's function does: every
        # path in it still has to come back to code, which a run of data doesn't. One that doesn't save it is
        # left out, but discover() says so)
        if not self._ends(f) and not self.begins(entry, thumb):
            self.endless = True
            return None
        return f

    def begins(self, entry, thumb):
        """Whether a function's beginning is here: it saves its return address, if not at once, then after a few
        instructions (GCC likes to put MOVS r1, #3 before the PUSH)"""
        at = entry
        for _ in range(PROLOGUE):
            insn = self.at(at, thumb)
            if insn is None or not _is_ordinary(insn) or insn.cond != ALWAYS:
                return False
            if _saves_return(insn):
                return True
            if insn.flow or _writes(insn) >> LR & 1:
                return False
            at += insn.size
        return False

    @staticmethod
    def _ends(f):
        """Something in it returns or leaves (a run of data that happens to decode rarely does). A call that never
        comes back is an end too: a thread's function, or one that switches to another stack for good"""
        return bool(f.tails or f.falls or f.lost) or any(i.flow in ('return', 'computed') for i in f.code.values())


def discover(image, entries, arch, pointers=True, gaps=True, hints=(), progress=None):
    """-> Program with every function that can be found. entries are believed. hints are values that
    point to code (bit 0: Thumb), from a relocation table for instance: a function, or a place inside
    one. pointers: look at everything the code loads and the data holds; not for a module with
    a relocation table, where those are no addresses yet.
    The Blood program does this work where it can (tools/blood_arm.py); what is below is what it is tested against."""
    import blood_arm
    python = lambda: python_discover(image, entries, arch, pointers, gaps, hints, progress)
    return blood_arm.discover(image, entries, arch, pointers, gaps, hints, progress, python) or python()


def python_discover(image, entries, arch, pointers=True, gaps=True, hints=(), progress=None):
    """discover(), all of it in Python"""
    borders = set()
    image.written = frozenset()
    for _ in range(ROUNDS):     # (what was found by following one state's code into the other's is all wrong: so from the beginning)
        program, more = _discover(image, entries, arch, pointers, gaps, hints, progress, borders)
        # (a variable read as a constant may have led anywhere, too)
        written = frozenset(program.written) | image.written
        if more <= borders and written == image.written:
            break
        borders |= more
        image.written = written
    return program


def _find_written(program, finder):
    """Words in constant code segments that the program writes to by a fixed address -> {address: {who}}. Fixed: the registers of
    the one function that writes tell it. An address handed over by a caller, or taken from data, isn't"""
    image, out = program.image, {}
    fixed = lambda v: v is not None and (s := image.segment(v)) is not None and s.code and s.constant
    for f in program.functions.values():
        stores = [a for a, i in f.code.items() if _stores(i)]
        if not stores:
            continue
        held = finder._constants(f)
        t = _Tracer(image, program.arch)
        for a in stores:
            if a not in held:
                continue
            t.r = held[a]
            reach = t.access(f.code[a], a, f.thumb)
            if reach is None:
                continue
            at, size, _ = reach
            for word in range(at & ~3, at + size, 4):
                if fixed(word):
                    out.setdefault(word, set()).add(a)
    return out


def _borders(program, finder, starts):
    """Functions that met words which are no code, or what was refused as one (it may have jumped to nowhere, too), and in which the
    place right behind a call is the known start of a function of the other state: that call never comes back -> {(address, thumb)}"""
    out = set()
    for key in {key for key, f in program.functions.items() if f.bad} | program.refused:
        f = program.functions.get(key) or finder.walk(*key, starts[key[1]])
        for a, i in f.code.items():
            if (f.bad or key in program.refused) and a not in f.far and i.flow in ('call', 'callx', 'computed-call') and i.cond == ALWAYS and (
                    finder._is_start(starts[not f.thumb], a + i.size)):
                out.add((a + i.size, not f.thumb))
    return out


def _discover(image, entries, arch, pointers, gaps, hints, progress, borders):
    """discover() with what is known so far of places where the state changes -> (Program, more such places)"""
    finder = Finder(image, arch)
    finder.borders, more = borders, set()
    program = Program(image, arch)
    starts = {False: [], True: []}
    pending, added = [], []
    fresh = []          # starts since settle() last ended: what they may have cut short is to be walked again
    open_jumps = {}     # functions with a computed jump nobody could explain that follow_labels() is still to ask about

    def put(key, f):
        program.functions[key] = f
        open_jumps.pop(key, None)
        if f.unknown:
            open_jumps[key] = None

    def add(key, why):
        if key in program.found_by or not image.is_code(key[0]) or key[0] & (1 if key[1] else 3):
            return
        program.found_by[key] = why
        added.append(key)
        bisect.insort(starts[key[1]], key[0])
        pending.append(key)
        fresh.append(key)

    def follow():
        while pending:
            key = pending.pop()
            f = finder.walk(*key, starts[key[1]])
            put(key, f)
            for to in f.leaves_to():
                add(to, 'call')

    def settle():
        """Functions found later cut earlier ones shorter: walk those again until nothing changes.
        No function reaches past the next start, so a new start can cut only the one before it."""
        while True:
            follow()
            if not fresh:
                return
            address, thumb = fresh.pop(0)
            known = starts[thumb]
            k = bisect.bisect_left(known, address)
            f = program.functions.get((known[k - 1], thumb)) if k else None
            if f and address < f.end:
                again = finder.walk(*f.key, known)
                if set(again.code) != set(f.code) or again.leaves_to() != f.leaves_to():
                    put(f.key, again)
                    for to in again.leaves_to():
                        add(to, 'call')

    def follow_labels(everything=True):
        """Functions with a computed jump nobody could explain: is there a table of labels?
        everything: ask again for those that were asked before, too (their bounds may have moved)"""
        if everything:
            open_jumps.update((key, None) for key, f in program.functions.items() if f.unknown)
        while open_jumps:
            keys = list(open_jumps)
            open_jumps.clear()
            for key in keys:
                f = program.functions.get(key)
                if f and finder.find_labels(f, starts[key[1]], runs):
                    again = finder.walk(*key, starts[key[1]])
                    put(key, again)
                    for to in again.leaves_to():
                        add(to, 'call')
            settle()

    runs = finder.pointer_runs()
    tables = unwind.read(image)
    finder.pads = tables.pads
    for address, thumb in entries:
        add((address, thumb), 'entry')
    settle()
    follow_labels()
    for address in tables.starts:
        if (address, False) not in program.found_by and (address, True) not in program.found_by:
            # The table doesn't say ARM or Thumb. Read the wrong way, a function's first word can be a call into nowhere with no
            # instruction behind it, which passes for one that never comes back: a way that returns goes first. (Not one that only
            # jumps away: half of nearly every ARM instruction is a jump in Thumb)
            ways = [(thumb, finder.plausible(address, thumb, starts[thumb])) for thumb in ((False, True) if 'THUMB' in arch and starts[True] else (False,))]
            ways = [(thumb, f) for thumb, f in ways if f is not None]
            if ways:
                add((address, next((thumb for thumb, f in ways if f.backs or any(i.flow == 'return' for i in f.code.values())), ways[0][0])), 'table')
            elif not _filler_at(image, address):        # (zeros in front of the list look like more of its rows)
                # Its last call may never come back, with a function of the other state behind it: _borders() looks at these
                program.refused.add((address, 'THUMB' in arch and finder.begins(address, True) and not finder.begins(address, False)))
    settle()
    follow_labels()

    def try_value(value, certain=False):
        thumb = bool(value & 1)
        key = value & ~1, thumb
        if key in program.found_by or not image.is_code(key[0]) or 'THUMB' not in arch and thumb:
            return
        if key[0] in covered:       # inside a known function: a place to enter it, or no pointer at all
            if covered[key[0]] is thumb:
                program.pointed.add(value)
            elif covered[key[0]] is not None:       # (one of the two is wrong)
                if key[0] in behind_calls() and finder.plausible(*key, starts[thumb]) is not None:
                    more.add(key)
                elif finder.begins(*key):
                    program.refused.add(key)
            return
        like_one = _starts_like_one(finder.at(*key)) or finder.begins(*key)
        if certain or starts[thumb] or like_one:
            if finder.plausible(*key, starts[thumb]) is not None:
                add(key, 'pointer')
            elif certain or like_one or finder.endless:
                program.refused.add(key)

    behind = {}
    def behind_calls():
        """The places right behind a call, in functions that met words which are no code"""
        if behind.get('functions') != len(program.functions):
            behind.update(functions=len(program.functions), places={a + i.size for f in program.functions.values() if f.bad for a, i in f.code.items() if a not in f.far
                                                                    if i.flow in ('call', 'callx', 'computed-call') and i.cond == ALWAYS})
        return behind['places']

    covered = _covered(program)
    for value in hints:
        added.clear()
        try_value(value, True)
        if added:               # (thousands of them in a big module: no look at every function for each)
            settle()
            follow_labels(everything=False)
            for key in added:
                _cover(covered, program.functions[key])
    follow_labels()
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
        follow_labels()
        if progress:
            progress(f'pointers: {len(program.found_by)} functions')
        if len(program.found_by) == before:
            break

    if gaps:
        _fill_gaps(program, finder, starts, add, settle)
    _join(program, finder, starts, settle)
    used = set().union(*(f.data for f in program.functions.values()))
    for key in [key for key, words in finder.label_words.items() if words <= used]:
        finder.borrowed.add(key)
        if key in program.functions:
            put(key, finder.walk(*key, starts[key[1]]))
            for to in program.functions[key].leaves_to():
                add(to, 'call')
    follow_labels()
    while True:                 # (whatever the steps above did: what code goes to is a function)
        for key in _missing(program):
            program.found_by.pop(key, None)
            add(key, 'call')
        if not pending:
            break
        settle()
    program.without_code = {key for key, f in program.functions.items() if not f.code}
    for key in program.without_code:
        del program.functions[key], program.found_by[key]
    program.missing = _missing(program)
    more |= _borders(program, finder, starts)
    covered = _covered(program)
    program.refused = {key for key in program.refused if key not in program.functions and covered.get(key[0]) is not key[1]}
    _find_doors(program)
    program.written = _find_written(program, finder)
    return program, more


def _missing(program):
    """Where calls and jumps go to that is no function, though the program has code there -> from where"""
    out = {}
    for key, f in program.functions.items():
        for to in f.leaves_to():
            if to not in program.functions and to not in program.without_code and program.image.is_code(to[0]) and not (
                    to[0] & (1 if to[1] else 3)):
                out.setdefault(to, []).append(key)
    return out


def _join(program, finder, starts, settle):
    """A number that happens to look like a pointer can put a start into a function's middle; a jump back from
    there makes another one, and so on, until the function lies there in pieces, its switches
    unexplained. So in the end every function that is certainly one (called, or named by a table) is followed once
    more past the starts that only a jump or a pointer speaks for. What turns out to be its own code is given back."""
    # (a function only a pointer names, but which begins as one does, is believed as well: every virtual method is one.
    # Nothing is lost if a true function ends up inside another: its address stays a place to enter that one)
    certain = {key for key, why in program.found_by.items() if why in ('entry', 'table') or _starts_like_one(finder.at(*key))}
    for f in program.functions.values():
        certain.update(f.calls.values())
    came_from = {}
    for key, f in program.functions.items():
        for to in [*f.tails.values(), *f.falls.values(), *(to for cut in f.cuts.values() for to in cut)]:
            came_from.setdefault(to, set()).add(key)
    for thumb in (False, True):
        sure = sorted(a for a, t in certain if t is thumb and (a, t) in program.functions)
        doubtful = {}
        for a, t in program.functions:
            if t is thumb and (a, t) not in certain:
                k = bisect.bisect_right(sure, a) - 1
                if k >= 0:
                    doubtful.setdefault(sure[k], set()).add((a, t))
        for entry, pieces in doubtful.items():
            whole = finder.walk(entry, thumb, sure)
            own = {p for p in pieces if p[0] in whole.code}
            joined = None
            while own:
                apart = {p for p in own if came_from.get(p, set()) - own - {(entry, thumb)}}
                if not apart:       # (what others jump to as well stays a function)
                    # So does what the function doesn't reach by itself: a start that stays between the two
                    # still ends it there, and its jump past that start goes to another function
                    joined = finder.walk(entry, thumb, [a for a in starts[thumb] if (a, thumb) not in own])
                    apart = {p for p in own if p[0] not in joined.code}
                if not apart:
                    break
                own -= apart
            if not own:
                continue
            for p in own:
                if program.found_by.pop(p) == 'pointer':
                    program.pointed.add(p[0] | int(thumb))
                del program.functions[p]
            starts[thumb][:] = [a for a in starts[thumb] if (a, thumb) not in own]
            program.functions[entry, thumb] = joined
    settle()


def _find_doors(program):
    """Addresses of instructions inside a function that the program makes or loads: a jump to where a
    pointer says may land there. (Between two instructions of the same kind: else it is a number.)"""
    values = set(program.pointed)
    for f in program.functions.values():
        values |= f.made | {v | 1 for v in f.made}
        values.update(program.image.read(a, 4) or 0 for a in f.literals)
    places = {thumb: {v & ~1 for v in values if v & 1 == thumb} for thumb in (False, True)}
    for f in program.functions.values():    # (a function's few instructions among the values: a big game has a hundred thousand of those)
        f.doors = {a for a in f.code if a in places[f.thumb] and a != f.entry} | f.pads & f.code.keys()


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
    for a in f.data:
        out[a] = None


def _fill_gaps(program, finder, starts, add, settle):
    """What lies between known functions: whole functions nobody calls by a fixed address"""
    while True:
        covered = _covered(program)
        found = False
        for s in program.image.segments:
            if not s.code:
                continue
            at, start, state = s.address, s.address, False
            while at + 2 <= s.end:
                if at in covered:
                    if covered[at] is not None:
                        state = covered[at]
                    at += 2
                    start = at
                    continue
                filler = _filler_at(program.image, at)
                if filler:                              # (what is behind it is still the first thing in the gap)
                    start += filler if at == start else 0
                    at += filler
                    continue
                first = at == start
                for thumb in ((state, not state) if 'THUMB' in program.arch else (False,)):
                    if at & (1 if thumb else 3) or not starts[thumb] or not first and not _starts_like_one(finder.at(at, thumb)):
                        continue
                    f = finder.plausible(at, thumb, starts[thumb])
                    if f is not None and first and len(f.code) < 2 and not _starts_like_one(finder.at(at, thumb)):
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
    return _saves_return(insn) or insn.op == 'BX' and insn.rm == LR


def _saves_return(insn):
    """PUSH with LR in it, or STR LR, [SP, #-4]!, which is how ARM code saves LR alone"""
    if insn is None or insn.rn != isa.SP or insn.cond != ALWAYS or not insn.regular:
        return False
    if insn.op == 'STM':
        return bool(insn.reglist >> LR & 1)
    return insn.op == 'STR' and insn.rd == LR and insn.mem.size == 4 and insn.mem.writeback and not insn.mem.add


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
    for address, thumb in sorted(program.refused):
        print(f'  {address:08x} looks like the start of a function{" (Thumb)" if thumb else ""}, but not all of it like code, or it never ends: left out')
    for (address, thumb), who in sorted(program.missing.items()):
        print(f'{address:08x}{"t" if thumb else " "} is no function, but {len(who)} go there')
    for address, who in sorted(program.written.items()):
        print(f'{address:08x} lies among the code, but {", ".join(f"{a:08x}" for a in sorted(who))} write to it')
    print(f'{len(program.functions)} functions, {program.bytes_of_code()} bytes of code, '
          f'{sum(len(f.guesses) for f in program.functions.values())} places decided by their looks')


if __name__ == '__main__':
    main()
