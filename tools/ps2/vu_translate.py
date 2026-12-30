# Copyright 2002-2026 PCSX2 Dev Team
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Modified for RecompArch: what waits for what follows PCSX2's vector unit interpreter (pcsx2/VUops.cpp,
# VU1microInterp.cpp at commit af2896354507, GPL-3.0+); building a block once per state of the pipeline is the
# idea of its recompiler (pcsx2/x86/microVU_Compile.inl). Rewritten.
"""Translates programs of the PlayStation 2's vector units into C++.

A vector unit runs small programs that the game puts into its program memory, two instructions side by side
(a "pair"). Give this the memory as it is when a program starts, and where it starts:

  python tools/ps2/vu_translate.py MEMORY.BIN out.cpp --unit 1 --start 0 [--start 0x200 ...] [--name NAME] [--report]

or a folder of such memories, each named uUNIT_START_ANYTHING.bin (START in hexadecimal), as
`recomparch_ps2_test --vu-programs` writes them for every program that was started:

  python tools/ps2/vu_translate.py --started FOLDER out.cpp [--name NAME] [--report]

What comes out is one function per start address, for runtime/ps2/vu_built.h (read its beginning first), and a
vu::Library of them all with the name NAME (default: vu_programs).

What a block does is one C++ function, a "body". A game sends many variants of the same program, and one stretch of code is often entered in several
states, so the same body turns up again and again (in the first fight we looked at, 4,534 blocks were 802 bodies): each is written once, whatever
program it belongs to and wherever it lies. A program itself is only a table that says which body comes when, and after how many cycles
(vu::Built), and one loop in vu_built.h goes through it.

How it works. The pairs are followed from the start address on, through every branch. The code is cut into
blocks where a branch lands. Then each block is gone through with what is on its way when it is entered
("State" below; at the start: nothing), exactly as the stepper in runtime/ps2/vu.cpp does it, but counting
cycles instead of calculating. That says in which cycle each pair runs, which flags can be seen there, and
what is on its way at the block's end, which is the state the next one is entered in. Each block is written
once per state, at most MAX_STATES times.

What isn't translated is left to the stepper: a pair that is no instruction, a branch or an end bit in the pair
behind another one, states beyond MAX_STATES, and register jumps to a place no call of the program comes
back to and nobody has seen them go (`jumps`: where they went while the game was played).

The files hold the program itself, translated: they are for the player who owns it, not to publish.
"""
import argparse
import hashlib
import os
import re
import struct
import sys
from collections import deque, namedtuple

ISA = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), "runtime", "ps2", "vu_isa.inc")
CALC = 4          # vu_built.h, CALC_CYCLES
MAX_STATES = 8    # how often one block is written at most
MAC, STATUS, CLIP = 1, 2, 4
LONGEST = 12      # pairs of a block: it only runs when all of it fits into the time that is left, and the main
                  # processor may look at a unit after a few cycles; from a block's start on the rest runs built again
SIZES = {0: 0x1000, 1: 0x4000}

Op = namedtuple("Op", "name pipe fs ft writes flags cycles")
# What is on its way between two pairs. late: ((register, lane), cycles) and flags: (cycles, which), sorted;
# q, p: cycles, 0 for nothing; old: (register, cycles) whose old value a branch still sees, or None.
State = namedtuple("State", "late flags q p old")
Block = namedtuple("Block", "lines pairs cycles last keep state to kind behind hand jumps")
NOTHING = State((), (), 0, 0, None)

CALCS = re.compile(r"(madd|msub|add|sub|mul)(a?)([xyzwiq]?)")  # and opmula, opmsub: the instructions with exact numbers
READS_FLAGS = {"fsand", "fseq", "fsor", "fmand", "fmeq", "fmor"}
BRANCHES = {"b", "bal", "jr", "jalr", "ibeq", "ibne", "ibltz", "ibgtz", "iblez", "ibgez"}
# Whole-number instructions after which the next branch still sees the old value, and which field names the
# register (runtime/ps2/vu_ops.h: the ones that call SetVI).
SETS_VI = dict.fromkeys("iadd isub iand ior".split(), "ID") | dict.fromkeys("iaddi iaddiu isubiu mtir xtop xitop sqd sqi".split(), "IT") \
    | dict.fromkeys("lqd lqi".split(), "IS")


class VuError(Exception):
    pass


def _table():
    special, lower = {}, {}
    with open(ISA, encoding="utf-8") as f:
        for kind, number, rest in re.findall(r"^VU_(SPECIAL|LOWER)\((0x[0-9A-F]+), (.*)\)", f.read(), re.M):
            name, pipe, fs, ft, writes, flags, cycles = rest.split(", ")
            bits = {"0": 0, "SETS_MAC": MAC, "SETS_STATUS": STATUS, "SETS_CLIP": CLIP}[flags]
            (special if kind == "SPECIAL" else lower)[int(number, 16)] = Op(name, pipe, fs, ft, writes, bits, int(cycles))
    return special, lower


SPECIAL, LOWER = _table()


def _special_number(w):
    f = w & 63
    return f if f < 0x3C else 0x40 + (w & 3 | w >> 4 & 0x7C)


def upper(w):
    """The upper instruction a word is, or None. C++ twin: vu::FindUpper."""
    n = _special_number(w)
    return SPECIAL.get(n) if n < 0x30 or 0x40 <= n < 0x70 else None


def lower(w):
    main, n = w >> 25, _special_number(w)
    if main < 0x40:
        return LOWER.get(main)
    return SPECIAL.get(n) if main == 0x40 and (n >= 0x70 or 0x30 <= n < 0x40) else None


def FT(w): return w >> 16 & 31
def FS(w): return w >> 11 & 31
def FD(w): return w >> 6 & 31


def _lanes(kind, w):
    """The lanes of a register an instruction reads, x in bit 3. C++ twin: LaneMask in vu.cpp."""
    dest = w >> 21 & 15
    return {"NONE": 0, "DEST": dest, "BC": 8 >> (w & 3), "FSF": 8 >> (w >> 21 & 3), "FTF": 8 >> (w >> 23 & 3), "XYZ": 14, "XY": 12, "XZ": 10,
            "ALL": 15, "W": 1, "TURNED": (dest >> 1 | dest << 3) & 15}[kind]


def _written(op, w):
    return {"NONE": 0, "FD": FD(w), "FT": FT(w)}[op.writes]


class Pair:
    """Two instructions side by side."""

    def __init__(self, at, lo, up):
        self.at, self.lo, self.up = at, lo, up
        self.end, self.hand, self.number = bool(up & 1 << 30), bool(up & 1 << 29), bool(up & 1 << 31)
        self.u, self.l = upper(up), None if self.number else lower(lo)
        self.fine = bool(self.u and (self.number or self.l))
        self.branch = self.l.name if self.l and self.l.name in BRANCHES else None
        if self.fine:
            self.into = _written(self.u, up)
            # Both write the same register: the upper one's result counts, the lower one doesn't run.
            self.loses = bool(self.l and self.into and _written(self.l, lo) == self.into)
            self.lower_runs = bool(self.l) and not self.loses and not (self.u.flags & self.l.flags & CLIP)

    def target(self, mask):
        imm = (self.lo & 0x7FF) - (self.lo << 1 & 0x800)
        return self.at + 8 + imm * 8 & mask


class Flow:
    """What is on its way, pair by pair: the stepper of runtime/ps2/vu.cpp without the numbers."""

    def __init__(self, state, head=0, mask=0x3FFF):
        self.head, self.mask = head, mask   # where the block begins
        self.now = 0
        self.late = dict(state.late)   # (register, lane) -> cycle; whole-number registers: (32 + n, 0)
        # (cycle, which, the C++ names of: the calculation's flags, FSSET's number, the clip judgements)
        self.flags = [(at, which, f"calc{n}", f"set{n}", f"clip{n}") for n, (at, which) in enumerate(state.flags)]
        self.unseen = []        # calculations' flags that are shown, and nobody has looked yet
        self.last = "b.last"    # the latest calculation's flags
        self.wide = {}          # vector register -> the C++ name of its widened numbers
        self.names = 0
        self.q, self.p = state.q or None, state.p or None
        self.old = list(state.old) if state.old else [0, 0]

    def state(self):
        late = tuple(sorted((k, at - self.now) for k, at in self.late.items() if at > self.now + 1))
        flags = tuple((f[0] - self.now, f[1]) for f in self.flags)
        return State(late, flags, 0 if self.q is None else self.q - self.now, 0 if self.p is None else self.p - self.now,
                     tuple(self.old) if self.old[1] > 1 else None)

    def _wait(self, reg, lanes):
        if reg:
            for n in range(4):
                if lanes >> (3 - n) & 1:
                    self.now = max(self.now, self.late.get((reg, n), 0))

    def _show(self, everything=False):
        shown = []
        while self.flags and (everything or self.flags[0][0] <= self.now):
            at, which, calc, status, clip = self.flags.pop(0)
            self.now = max(self.now, at)
            if which & CLIP:
                shown.append(f"m.clip = {clip};")
            if which & STATUS:
                shown += self._look() + [f"ShowFlags(m, MacBits({calc}), {status}, 0, {which & ~CLIP});"]
            elif which & MAC:
                self.unseen.append(calc)
        if self.q is not None and (everything or self.q <= self.now):
            self.now, self.q = max(self.now, self.q), None
            shown.append("ShowQ(m);")
        if self.p is not None and (everything or self.p <= self.now):
            self.now, self.p = max(self.now, self.p), None
            shown.append("ShowP(m);")
        return shown

    def _look(self):
        """Somebody can read the status and MAC flags now."""
        if not self.unseen:
            return []
        every = self.unseen[0]
        for name in self.unseen[1:]:
            every = f"Together({every}, {name})"
        last, self.unseen = self.unseen[-1], []
        return [f"ShowCalcs(m, {every}, {last});"]

    def _name(self, kind):
        self.names += 1
        return f"{kind}{self.names}"

    def _numbers(self, reg, out):
        """The name of a register's widened numbers."""
        if reg not in self.wide:
            self.wide[reg] = name = self._name("w")
            out.append(f"const Num {name} = Widen({'U4{0, 0, 0, 0x3F800000}' if reg == 0 else f'm.vf[{reg}].v'});")
        return self.wide[reg]

    def _calculation(self, u, up):
        """An instruction with exact numbers: its lines that calculate, and the ones that write its result."""
        out, dest = [], up >> 21 & 15
        if u.name in ("opmula", "opmsub"):  # half a cross product: fs.yzx * ft.zxy
            dest, to_acc = 14, u.name == "opmula"
            a, b = f"Turn<1, 2, 0>({self._numbers(FS(up), out)})", f"Turn<2, 0, 1>({self._numbers(FT(up), out)})"
            do = f"Mul({a}, {b})" if to_acc else f"MulAdd<true>(b.acc, {a}, {b})"
        else:
            base, to_acc, by = CALCS.fullmatch(u.name).groups()
            a = self._numbers(FS(up), out)
            constant = by in tuple("xyzw") and FT(up) == 0  # vf0 is 0 0 0 1
            if by in ("i", "q"):
                b = f"Every(m.{by})"
            elif by and not constant:
                b = f"Splat<{'xyzw'.index(by)}>({self._numbers(FT(up), out)})"
            elif not constant:
                b = self._numbers(FT(up), out)
            else:
                b = f"Every({'0x3F800000' if by == 'w' else '0'})"
            if constant and by == "w" and base in ("mul", "madd", "msub"):
                do = f"MulByOne({a})" if base == "mul" else f"MulAddOne<{'true' if base == 'msub' else 'false'}>(b.acc, {a})"
            elif constant and by != "w" and base in ("add", "sub"):
                do = f"{base.capitalize()}Zero({a})"
            else:
                do = {"add": "Add(", "sub": "Sub(", "mul": "Mul(", "madd": "MulAdd<false>(b.acc, ", "msub": "MulAdd<true>(b.acc, "}[base] + f"{a}, {b})"
        r, f = self._name("r"), self._name("f")
        out += [f"const Out {r} = {do};", f"const CalcFlags {f} = FlagsOf<{dest}>({r});"]
        self.last, write = f, []
        if to_acc:
            write.append(f"b.acc = BlendAcc<{dest}>(b.acc, {r});")
        elif FD(up) and dest:
            d = FD(up)
            if dest == 15:
                write.append(f"m.vf[{d}].v = Narrow({r}.v);")
                self.after_pair[d] = f"{r}.v"
            else:
                w = self._name("w")
                write.append(f"const Num {w} = Blend<{dest}>({self.wide.get(d) or f'Widen(m.vf[{d}].v)'}, {r}.v);")
                write.append(f"m.vf[{d}].v = ee::Pick4(Lanes4({dest}u << 21), Narrow({r}.v), m.vf[{d}].v);")
                self.after_pair[d] = w
        return out, write

    def pair(self, p):
        """The C++ lines of one pair. Sets now to the cycle it runs in."""
        began, u, l, lo, up = self.now, p.u, p.l, p.lo, p.up
        self.now += 1
        self._wait(FS(up), _lanes(u.fs, up))
        self._wait(FT(up), _lanes(u.ft, up))
        if l:
            self._wait(FS(lo), _lanes(l.fs, lo))
            self._wait(FT(lo), _lanes(l.ft, lo))
            if l.pipe == "FDIV" and self.q is not None:
                self.now = max(self.now, self.q)
            if l.pipe == "EFU" and self.p is not None:
                self.p -= 1
                self.now = max(self.now, self.p)
            if l.pipe == "BRANCH":
                self.now = max(self.now, self.late.get((32 + (FS(lo) & 15), 0), 0))
                if l.name in ("ibeq", "ibne"):
                    self.now = max(self.now, self.late.get((32 + (FT(lo) & 15), 0), 0))
        out = self._show()
        self.old[1] -= min(self.now - began, self.old[1])

        self.after_pair = {}
        if u.flags & MAC:
            first, write = self._calculation(u, up)
            calc = ""
        else:
            first, write = [], []
            calc = f"op_{u.name}(m, 0x{up:08X});" if u.name != "nop" else ""
        out += first
        if p.number:
            out += [calc, f"m.i = 0x{lo:08X};"]
        elif not p.lower_runs:
            out.append(calc)
        else:
            sets = SETS_VI.get(l.name)
            before = ""
            if l.name in READS_FLAGS:
                out += self._look()
            if sets or p.branch:
                before = f"m.old_left = {self.old[1]};" + (f" m.old_reg = {self.old[0]};" if self.old[1] else "")
            if p.branch:
                before += f" m.pc = (pc + {p.at - self.head & self.mask} & m.code_mask) + 8; m.branch = 0;"  # (not the address itself: the same code elsewhere is the same text)
            if l.pipe == "KICK":  # (whoever takes the list may look at the clock)
                before += f" m.cycles += {self.now};"
            do = f"{before} op_{l.name}(m, 0x{lo:08X});".strip()
            if l.pipe == "KICK":
                do += f" m.cycles -= {self.now};"
            reads = p.into and ((l.fs != "NONE" and FS(lo) == p.into) or (l.ft != "NONE" and FT(lo) == p.into))
            if reads and calc:  # both read before either writes (a calculation writes last anyway)
                out.append(f"{{ const Vec before = m.vf[{p.into}]; {calc} const Vec result = m.vf[{p.into}]; "
                           f"m.vf[{p.into}] = before; {do} m.vf[{p.into}] = result; }}")
            else:
                out += [calc, do]
            if sets:
                self.old = [{"ID": FD(lo), "IS": FS(lo), "IT": FT(lo)}[sets] & 15, 2]

        out += write
        for op, w in ((l, lo), (u, up)):  # what the numbers in memory's form have changed under
            if op:
                self.wide.pop(_written(op, w), None) if _written(op, w) else None
        self.wide.update(self.after_pair)

        flags = u.flags | (l.flags if l else 0)
        if flags:
            clip = "0"
            if flags & CLIP:
                clip = self._name("clip_")
                out.append(f"const uint32_t {clip} = m.clip_new;")
            self.flags.append((self.now + CALC, flags, self.last, f"0x{((lo >> 10 & 0x800) | (lo & 0x7FF)) & 0xFC0:X}", clip))
        self._write(p.into, up)
        if l:
            if not p.loses:
                self._write(_written(l, lo), lo)
            if l.pipe == "FDIV" and l.cycles:
                self.q = self.now + l.cycles
            if l.pipe == "EFU" and l.cycles:
                self.p = self.now + l.cycles
            if l.pipe == "IALU" and l.cycles:
                self.late[32 + (FT(lo) & 15), 0] = self.now + l.cycles
        return [line for line in out if line]

    def _write(self, reg, w):
        for n in range(4):
            if reg and w >> (24 - n) & 1:
                self.late[reg, n] = self.now + CALC

    def end(self):
        """The program is over: everything on its way arrives first."""
        shown = self._show(everything=True) + self._look()
        self.old = [0, 0]
        return shown


class Program:
    """Everything that can be reached from one start address."""

    def __init__(self, memory, unit, start, jumps=()):
        size = SIZES[unit]
        if len(memory) > size:
            raise VuError(f"vector unit {unit} has {size} bytes of program memory, not {len(memory)}")
        if start < 0 or start >= size or start & 7:
            raise VuError(f"0x{start:x} is no start address")
        self.unit, self.start, self.mask = unit, start, size - 1
        self.jumps = sorted({at for at in jumps if 0 <= at < size and not at & 7})  # where jumps by a register were seen to go
        words = struct.unpack(f"<{size // 4}I", bytes(memory) + bytes(size - len(memory)))
        self.pairs = [Pair(n * 8, words[2 * n], words[2 * n + 1]) for n in range(size // 8)]
        self._find()
        if not self.built(start):
            raise VuError(f"there is no program at 0x{start:x}")
        self._build()

    def after(self, at):
        return at + 8 & self.mask

    def built(self, at):
        """Can the pair be translated, with the one behind it if that belongs to it?"""
        p = self.pairs[at >> 3]
        if not p.fine or (p.branch or p.end) and p.hand or p.branch and p.end:
            return False
        slot = self.pairs[self.after(at) >> 3]
        return not (p.branch or p.end) or slot.fine and not slot.branch and not slot.end

    def _next(self, at):
        """Where the program can go on after the pair (and its slot), and whether a block ends there."""
        p, slot = self.pairs[at >> 3], self.after(at)
        if p.end:
            return [], True
        if not p.branch:
            return [slot], p.hand
        behind = self.after(slot)
        if p.branch in ("jr", "jalr"):
            return [], True
        return ([p.target(self.mask)] if p.branch in ("b", "bal") else [p.target(self.mask), behind]), True

    def _find(self):
        self.jumps = [at for at in self.jumps if self.built(at)]
        self.heads, self.reached, self.returns = {self.start, *self.jumps}, set(), set(self.jumps)
        todo = [self.start, *self.jumps]
        while todo:
            at = todo.pop()
            if at in self.reached or not self.built(at):
                continue
            self.reached.add(at)
            p = self.pairs[at >> 3]
            to, ends = self._next(at)
            if p.branch in ("bal", "jalr"):
                back = self.after(self.after(at))
                self.returns.add(back)
                to = to + [back]
            if ends:
                self.heads.update(to)
            todo += to
        self.returns = sorted(self.returns)

    def _build(self):
        """The blocks, once for each state: self.blocks[(address, state)] = lines and numbers."""
        self.blocks, self.left_out = {}, set()
        states = {}
        todo = deque([(self.start, NOTHING)])
        states[self.start] = {NOTHING}
        def go(at, state):
            if not self.built(at):
                return
            known = states.setdefault(at, set())
            if state not in known:
                if len(known) == MAX_STATES:
                    self.left_out.add((at, state))
                    return
                known.add(state)
                todo.append((at, state))
        while todo:
            at, state = todo.popleft()
            self.blocks[at, state] = block = self._block(at, state)
            for to in block.to:
                go(to, block.state)
        # The same once more in single pairs (a branch or an end with the pair behind it), for the last cycles of a slice in which no whole block
        # fits, and for the way on from there to the next block's start.
        self.singles = {}
        for (at, state), block in self.blocks.items():
            left = block.pairs
            while (at, state) not in self.singles:
                one = self._block(at, state, 1)
                if one.pairs == block.pairs:
                    break
                self.singles[at, state] = one
                left -= one.pairs
                if not left:
                    break
                at, state = one.behind, one.state

    def _block(self, head, state, longest=None):
        longest = longest or LONGEST
        flow, lines, n, at = Flow(state, head, self.mask), [], 0, head
        while True:
            p, last = self.pairs[at >> 3], flow.now
            lines += flow.pair(p)
            n += 1
            behind = self.after(at)
            if p.branch or p.end:
                slot = self.pairs[behind >> 3]
                if p.branch and p.branch not in ("b", "bal", "jr", "jalr"):
                    lines.append("const bool go = m.branch != 0;")
                last = flow.now
                lines += flow.pair(slot)
                n += 1
                if p.end:
                    lines += flow.end()
                if slot.hand:
                    lines.append("m.handover = true;")
                behind = self.after(behind)
                hand = slot.hand
                break
            hand = p.hand
            if hand:
                lines.append("m.handover = true;")
            if hand or n >= longest or behind in self.heads or not self.built(behind):
                break
            at = behind
        if p.end:
            to, kind = [], "end"
        elif p.branch in ("jr", "jalr"):
            to, kind = self.returns, "register"
        elif p.branch in ("b", "bal"):
            to, kind = [p.target(self.mask)], "go"
        elif p.branch:
            to, kind = [p.target(self.mask), behind], "either"
        else:
            to, kind = [behind], "go"
        lines += flow._look()
        keep = []
        for k, (_, which, calc, status, clip) in enumerate(flow.flags):
            keep += [f"b.calc[{k}] = {calc};"] * bool(which & (MAC | STATUS)) + [f"b.status_set[{k}] = {status};"] * bool(which & STATUS)
            keep += [f"b.clip[{k}] = {clip};"] * bool(which & CLIP)
        if flow.last != "b.last":
            keep.append(f"b.last = {flow.last};")
        return Block(lines, n, flow.now, last, keep, flow.state(), to, kind, behind, hand, bool(p.branch))

    def read(self):
        """The address of every pair it was built from, the slots too."""
        slots = {self.after(at) for at in self.reached if self.pairs[at >> 3].branch or self.pairs[at >> 3].end}
        return sorted(self.reached | slots)

    def key(self):
        """The same for two programs that are built the same."""
        return self.unit, self.start, tuple(self.jumps), tuple((at, self.pairs[at >> 3].lo, self.pairs[at >> 3].up) for at in self.read())

    # --- writing ---
    def body(self, at, state, b=None):
        """What a block does, as the text of a C++ function without its name. The text is what two blocks are compared by, so everything that decides
        what the function does stands in it: the unit, the instruction words, which flags are on their way and which are looked at, the cycle of a
        list's handing over. What differs without changing it is in the table (vu::Built) or comes in as `pc`: where the block lies, how many cycles it takes."""
        b, out = b or self.blocks[at, state], []
        for n, (_, which) in enumerate(state.flags):
            out += [f"const CalcFlags calc{n} = b.calc[{n}];"] * bool(which & (MAC | STATUS))
            out += [f"const uint32_t set{n} = b.status_set[{n}];"] * bool(which & STATUS)
            out += [f"const uint32_t clip{n} = b.clip[{n}];"] * bool(which & CLIP)
        out += [*b.lines, *b.keep, f"return {'go' if b.kind == 'either' else 'false'};"]
        return f"(Machine& __restrict m, void* beside, [[maybe_unused]] uint32_t pc) // unit {self.unit}, {b.pairs} pairs\n{{\n    BODY({self.unit})\n    " + "\n    ".join(out) + "\n}\n"

    def write(self, name, where):
        """The table. where: {a body's text: the C++ expression that points to it}"""
        entries = sorted([*self.blocks, *(k for k in self.singles if k not in self.blocks)], key=lambda k: (k[0], k[1] != NOTHING))  # (stable: found first, first)
        moments = {k: n for n, k in enumerate(entries)}
        def moment(at, state):
            return moments.setdefault((at, state), len(moments))
        ways, singles = [], []
        def row(at, state, b, single):
            if b.kind == "end":
                to, behind = moment(b.behind, b.state), 0
            elif b.kind == "register":
                to, there = len(ways), [k for k in b.to if (k, b.state) in self.blocks]
                ways.extend([f"{{Moment::ANYWHERE, {moment(None, b.state)}}}"] + [f"{{0x{k:04X}, {moments[k, b.state]}}}" for k in there])
                behind = len(there)
            else:
                to, behind = moment(b.to[0], b.state), moment(b.to[-1], b.state)
            return f"    {{{where[self.body(at, state, b)]}, {single}, {to}, {behind}, {b.last}, {b.cycles}, {b.pairs}, Built::{b.kind.upper()}, {int(b.hand)}, {int(b.jumps)}}}, // 0x{at:04X}"
        built = []
        for k in entries:
            if k not in self.blocks:
                built.append(row(*k, self.singles[k], "Built::NONE"))
            elif k not in self.singles:
                built.append(row(*k, self.blocks[k], "Built::NONE"))
            else:
                built.append(row(*k, self.blocks[k], len(singles)))
                singles.append(row(*k, self.singles[k], "Built::NONE"))
        rows, table = [], []
        for (at, state), _ in sorted(moments.items(), key=lambda x: x[1]):
            regs = {}
            for (reg, lane), cycles in state.late:
                regs[reg, cycles] = regs.get((reg, cycles), 0) | 8 >> lane
            flags = list(state.flags) + [(0, 0)] * (4 - len(state.flags))
            old = state.old or (0, 0)
            table.append(f"    {{{'Moment::ANYWHERE' if at is None else f'0x{at:04X}'}, {len(rows)}, {len(regs)}, {len(state.late)}, {len(state.flags)}, "
                         f"{{{', '.join(str(f[0]) for f in flags)}}}, {{{', '.join(str(f[1]) for f in flags)}}}, {state.q}, {state.p}, {old[0]}, {old[1]}, {int((at, state) in self.blocks)}}},")
            rows += [f"{{{reg}, {lanes}, {cycles}}}" for (reg, cycles), lanes in regs.items()]
        first = entries[0][0] >> 3
        entry_at = ["Piece::NONE"] * ((entries[-1][0] >> 3) - first + 1)
        for number, (at, _) in reversed(list(enumerate(entries))):
            entry_at[(at >> 3) - first] = str(number)
        stretches, run = [], []
        for at in self.read():
            if run and at != run[-1] + 8:
                stretches.append(run)
                run = []
            run.append(at)
        stretches.append(run)
        out = [f"// Unit {self.unit}, start 0x{self.start:04X}: {len(self.reached)} pairs, {len(self.blocks)} blocks"]
        for n, run in enumerate(stretches):
            words = [f"0x{w:08X}" for at in run for w in (self.pairs[at >> 3].lo, self.pairs[at >> 3].up)]
            out.append(f"const uint32_t {name}_words{n}[] = {{{_wrap(words)}}};")
        out.append(f"const Stretch {name}_code[] = {{" + ", ".join(f"{{0x{run[0]:04X}, {len(run) * 8}, {name}_words{n}}}" for n, run in enumerate(stretches)) + "};")
        out.append(f"const Late {name}_late[] = {{{_wrap(rows or ['{}'])}}};")
        out += [f"const Moment {name}_moments[] = {{", *table, "};"]
        out.append(f"const uint16_t {name}_entry[] = {{{_wrap(entry_at)}}};")
        out.append(f"const Way {name}_ways[] = {{{_wrap(ways or ['{}'])}}};")
        out += [f"const Built {name}_blocks[] = {{", *built, "};", f"const Built {name}_singles[] = {{", *(singles or ["{}"]), "};"]
        out.append(f"const Piece {name} = {{{self.unit}, 0x{self.start:04X}, {name}_code, {len(stretches)}, {name}_moments, {len(entries)}, "
                   f"{name}_entry, {first}, {len(entry_at)}, {name}_late, {name}_blocks, {name}_singles, {name}_ways, RunBlocks}};")
        return out


def _wrap(items):
    lines = [", ".join(items[n:n + 12]) for n in range(0, len(items), 12)]
    return lines[0] if len(lines) == 1 else "\n    " + ",\n    ".join(lines)


HEAD = ["// Made by tools/ps2/vu_translate.py from the player's own game. Not to be published.", '#include "ps2/vu_built.h"', "", "using namespace vu;"]


def bodies(programs):
    """{text of a body: pairs in it}: what the blocks of [Program] do, each once, in the order they are met."""
    out = {}
    for p in programs:
        for (at, state), b in [*p.blocks.items(), *p.singles.items()]:
            out.setdefault(p.body(at, state, b), b.pairs)
    return out


def write_bodies(some, name, parts=1):
    """C++ text: bodies as an array `name`. With parts it can be compiled with -DVU_PARTS=n, a bit for each part: the bodies of the others are missing then
    (their blocks are stepped). For a compiler that can't do all of it."""
    if not some:
        return f"extern const Body {name}[];\nconst Body {name}[] = {{nullptr}};\n"
    out, table, each = [], [], -(-len(some) // parts)
    for part in range(0, len(some), each):
        texts = some[part:part + each]
        names = [f"{name}_{hashlib.sha1(t.encode()).hexdigest()[:16]}" for t in texts]
        code = "".join(f"static bool {n}{t}" for n, t in zip(names, texts))
        row = _wrap(names)
        if parts > 1:
            when = f"#if !defined(VU_PARTS) || (VU_PARTS & {1 << part // each})\n"
            code, row = f"{when}{code}#endif\n", f"\n{when}{row}\n#else\n{_wrap(['nullptr'] * len(texts))}\n#endif\n"
        out.append(code)
        table.append(row)
    return "".join(out) + f"extern const Body {name}[];\nconst Body {name}[] = {{{', '.join(table)}}};\n"


def write_library(programs, name, where):
    """C++ text: the programs' tables as a vu::Library `name`. where: as in Program.write"""
    if not re.fullmatch(r"[A-Za-z_]\w*", name):
        raise VuError(f"{name} is no name")
    out, names = ["namespace", "{"], []
    for n, p in enumerate(programs):
        names.append(f"p{n}_u{p.unit}_{p.start:04x}")
        out += p.write(names[-1], where) + [""]
    out += [f"const Piece* const pieces[] = {{{', '.join('&' + n for n in names)}}};", "} // namespace",
            f"extern const vu::Library {name};", f"const vu::Library {name} = {{pieces, {len(names)}}};"]
    return "\n".join(out) + "\n"


def translate(programs, name="vu_programs"):
    """C++ text of [Program], as one vu::Library in one file."""
    some = list(bodies(programs))
    library = write_library(programs, name, {t: f"&bodies[{n}]" for n, t in enumerate(some)})
    return "\n".join(HEAD) + "\nnamespace\n{\n" + write_bodies(some, "bodies").replace("extern const Body bodies[];\n", "") + "} // namespace\n" + library


def read_memory(path, unit):
    with open(path, "rb") as f:
        return f.read(SIZES[unit] + 1)


def read_folder(folder):
    """The programs of a folder, each once: what else lies in the memory doesn't matter."""
    programs = {}
    for name in sorted(os.listdir(folder)):
        m = re.fullmatch(r"u([01])_([0-9a-f]+)_.*\.bin", name)
        if not m:
            continue
        unit = int(m[1])
        try:
            p = Program(read_memory(os.path.join(folder, name), unit), unit, int(m[2], 16))
        except VuError as e:
            print(f"{name}: left to the stepper: {e}", file=sys.stderr)
            continue
        programs.setdefault(p.key(), p)
    return list(programs.values())


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("memory", help="the unit's program memory, from address 0 on; with --started the folder")
    ap.add_argument("out")
    ap.add_argument("--started", action="store_true", help="translate a folder of programs that were started")
    ap.add_argument("--unit", type=int, choices=(0, 1), default=1)
    ap.add_argument("--start", type=lambda s: int(s, 0), action="append", default=[], help="in bytes; may be given several times")
    ap.add_argument("--name", default="vu_programs")
    ap.add_argument("--report", action="store_true", help="say how much was found")
    a = ap.parse_args()
    try:
        if a.started:
            programs = read_folder(a.memory)
        else:
            memory = read_memory(a.memory, a.unit)
            programs = [Program(memory, a.unit, s) for s in dict.fromkeys(a.start or [0])]
        text = translate(programs, a.name)
    except (OSError, VuError) as e:
        print(f"{a.memory}: {e}", file=sys.stderr)
        return 1
    with open(a.out, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    if a.report:
        for p in programs:
            print(f"0x{p.start:04x}: {len(p.reached)} pairs, {len(p.blocks)} blocks, {len(p.left_out)} states left to the stepper")
    return 0


if __name__ == "__main__":
    sys.exit(main())
