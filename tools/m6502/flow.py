# SPDX-License-Identifier: GPL-3.0-or-later
"""Finds 6502 code: starts at known entry points and follows every jump and call.

    code = find_code(space, entries)

A 6502 sees 64 KB. Cartridges hold more and show it in pieces (banks), so an address alone doesn't
name an instruction: what counts is the address AND the place in the cartridge whose byte is there.
Inside a bank "place minus address" is always the same number; it is called `shift` here, and an
instruction's name is (shift, address). A console describes its cartridge as a `space`:

    space.reader(shift, addr)        a function that reads the bank `addr` is in: address -> byte, or
                                     None outside of it
    space.shift_at(shift, addr, to, chosen)   the shift that belongs to address `to` while code at
                                     (shift, addr) runs, or None: not known, or no code there
    space.chooses(addr, value)       what storing a known number does: (first address of a bank's
                                     window, its new shift), or None

Being wrong costs only space: compiled code is entered only where the console says that this place
of the cartridge is mapped there now (runtime/m6502/m6502_blocks.h).

What only a computed jump leads to is looked for in the two shapes most programs use:
    LDA high,X  PHA  LDA low,X  PHA  RTS          a table of addresses minus 1
    LDA low,X  STA p  LDA high,X  STA p+1  JMP (p)
(also with Y, and with fixed numbers instead of a table). The others are listed in `computed`; they
run in the interpreter until a later build is told of them.
"""

from dataclasses import dataclass, field

from m6502.isa import TABLE, decode

MAX_TABLE = 128


class Plain:
    """64 KB (or a part) without banks: read_byte(addr) -> byte or None."""

    def __init__(self, read_byte):
        self.read_byte = read_byte

    def reader(self, shift, addr):
        return self.read_byte

    def shift_at(self, shift, addr, to, chosen):
        return 0 if self.read_byte(to) is not None else None

    def chooses(self, addr, value):
        return None


@dataclass
class Code:
    insns: dict = field(default_factory=dict)     # (shift, address) -> (Insn, length)
    leaders: set = field(default_factory=set)     # (shift, address) execution can arrive at from elsewhere
    calls: set = field(default_factory=set)       # those that are called
    computed: list = field(default_factory=list)  # jumps whose targets weren't found
    tables: dict = field(default_factory=dict)    # a computed jump -> how many targets were found
    unknown: set = field(default_factory=set)     # jumps into a bank not known here


def known_target(read, addr, insn):
    """Where a branch, jump or call goes, or None."""
    if insn.flow == "branch":
        d = read(addr + 1 & 0xFFFF)
        return addr + 2 + d - (0x100 if d & 0x80 else 0) & 0xFFFF
    if insn.flow in ("jump", "call"):
        return read(addr + 1 & 0xFFFF) | read(addr + 2 & 0xFFFF) << 8
    return None


class _Values:
    """What is known about A, the zero page and the stack along a straight piece of code: a number, or
    ("table", address, index register)."""

    def __init__(self):
        self.forget()

    def forget(self):
        self.a, self.memory, self.pushed = None, {}, []

    def step(self, insn, operand):
        name, mode = insn.name, insn.mode
        if name == "LDA":
            self.a = operand if mode == "#" else ("table", operand, mode[3]) if mode in ("absx", "absy") else None
        elif name == "STA" and mode in ("zp", "abs"):
            self.memory[operand] = self.a
        elif name == "PHA":
            self.pushed.append(self.a)
        elif name in ("PLA", "PLP", "TXS"):
            self.a, self.pushed = None, []
        elif name == "PHP":
            self.pushed.append(None)
        elif mode == "a" or name in ("TXA", "TYA", "ORA", "AND", "EOR", "ADC", "SBC") or not insn.documented:
            self.a = None
        elif name in ("STX", "STY", "INC", "DEC", "ASL", "LSR", "ROL", "ROR"):
            self.memory.pop(operand, None)


def _targets(space, shift, addr, lo, hi, plus, chosen):
    """The addresses a computed jump can go to, from what is known of its two halves."""
    if isinstance(lo, int) and isinstance(hi, int):
        return [(hi << 8 | lo) + plus & 0xFFFF]
    if not isinstance(lo, tuple) or not isinstance(hi, tuple) or lo[2] != hi[2]:
        return []
    found = []
    # one table of whole addresses (halves next to each other) or a table for each half
    step, most = (2, MAX_TABLE) if abs(hi[1] - lo[1]) == 1 else (1, min(MAX_TABLE, abs(hi[1] - lo[1]) or MAX_TABLE))
    shift_of_table = space.shift_at(shift, addr, lo[1], chosen)
    if shift_of_table is None or space.shift_at(shift, addr, hi[1], chosen) != shift_of_table:
        return []
    read = space.reader(shift_of_table, lo[1])
    for k in range(most):
        a, b = read(lo[1] + k * step & 0xFFFF), read(hi[1] + k * step & 0xFFFF)
        if a is None or b is None:
            break
        to = (b << 8 | a) + plus & 0xFFFF
        there = space.shift_at(shift, addr, to, chosen)
        op = None if there is None else space.reader(there, to)(to)
        if op is None or not TABLE[op].documented or op == 0:  # behind the table's end
            break
        found.append(to)
    return found


def find_code(space, entries) -> Code:
    """entries: (shift, address) pairs."""
    code, todo = Code(), []

    def arrive(shift, addr, chosen):
        if (shift, addr) not in code.leaders and space.reader(shift, addr)(addr) is not None:
            code.leaders.add((shift, addr))
            todo.append((shift, addr, chosen))

    for shift, addr in entries:
        arrive(shift, addr & 0xFFFF, {})
    while todo:
        shift, addr, chosen = todo.pop()
        read, known = space.reader(shift, addr), _Values()

        def go(to, addr=addr):
            """An arrival at `to` from the instruction at hand."""
            there = space.shift_at(shift, addr, to, chosen)
            if there is None:
                if to >= 0x8000:
                    code.unknown.add((shift, addr))
                return None
            arrive(there, to, chosen)
            return there, to

        while (shift, addr) not in code.insns:
            insn = decode(read, addr)
            if insn is None or addr + insn.length > 0x10000:
                break
            code.insns[shift, addr] = (insn, insn.length)
            behind = addr + insn.length
            operand = None if insn.length == 1 else read(addr + 1) if insn.length == 2 else read(addr + 1) | read(addr + 2) << 8
            if insn.flow in ("ret", "computed"):
                targets = []
                if insn.flow == "computed":
                    after = operand & 0xFF00 | operand + 1 & 0xFF
                    targets = _targets(space, shift, addr, known.memory.get(operand), known.memory.get(after), 0, chosen)
                elif insn.name == "RTS" and len(known.pushed) >= 2:
                    targets = _targets(space, shift, addr, known.pushed[-1], known.pushed[-2], 1, chosen)
                for t in targets:
                    go(t, addr)
                if targets:
                    code.tables[shift, addr] = len(targets)
                elif insn.flow == "computed":
                    code.computed.append((shift, addr))
                break
            to = known_target(read, addr, insn)
            if to is not None:
                there = go(to, addr)
                if insn.flow == "call":
                    if there:
                        code.calls.add(there)
                    arrive(shift, behind & 0xFFFF, chosen)  # the call comes back here
            if insn.flow in ("jump", "call", "stop", "break"):
                break
            if insn.name == "STA" and insn.mode == "abs" and isinstance(known.a, int):
                chosen_now = space.chooses(operand, known.a)
                if chosen_now:
                    chosen = {**chosen, chosen_now[0]: chosen_now[1]}
            known.step(insn, operand)
            addr = behind
    return code
