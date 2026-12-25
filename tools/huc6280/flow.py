# SPDX-License-Identifier: GPL-3.0-or-later
"""Finds HuC6280 code: starts at known entry points and follows every jump and call.

    code = find_code(card, entries)

The processor sees 64 KB in eight windows of 8 KB, and the program says which bank of 8 KB each window shows (TAM). So an
address alone doesn't name an instruction: what counts is the address AND the place in the card whose byte is there. Inside a
window "place minus address" is always the same number; it is called `shift` here, and an instruction's name is (shift, address).
card: card.bytes, and card.place(bank), where a bank's first byte is, or None if the card doesn't answer there.

What a window shows is known where the program has just mapped it with a fixed number (LDA #bank, TAM #windows), as nearly all
do. Elsewhere every bank is tried that the program maps to that window somewhere, if they are few. Being wrong costs only
space: compiled code is entered only where the console says that this place of the card is mapped there now
(runtime/huc6280/huc6280_blocks.h).

What only a computed jump leads to is looked for in the shapes most programs use:
    JMP (table,X)                                 a table of addresses
    LDA high,X  PHA  LDA low,X  PHA  RTS          addresses minus 1
    LDA low,X  STA p  LDA high,X  STA p+1  JMP (p)
(also with Y, and with fixed numbers instead of a table). The others are listed in `computed`; they
run in the interpreter until a later build is told of them.
"""

from dataclasses import dataclass, field

from huc6280.isa import TABLE, decode

BANK = 0x2000
MAX_TABLE = 128
MAX_TRIED = 4  # banks for a window nothing is known of


@dataclass
class Code:
    insns: dict = field(default_factory=dict)     # (shift, address) -> (Insn, length)
    leaders: set = field(default_factory=set)     # (shift, address) execution can arrive at from elsewhere
    computed: list = field(default_factory=list)  # jumps whose targets weren't found
    tables: dict = field(default_factory=dict)    # a computed jump -> how many targets were found
    unknown: set = field(default_factory=set)     # jumps into a window that shows nobody knows what
    mapped: dict = field(default_factory=dict)    # window -> the places of the banks the program maps there


def reader(card, shift, addr):
    """Reads the window `addr` is in: address -> byte, or None outside of it."""
    window, data = addr >> 13, card.bytes
    return lambda a: data[a + shift] if a >> 13 == window and 0 <= a + shift < len(data) else None


def known_target(read, addr, insn):
    """Where a branch, jump or call goes, or None."""
    if insn.mode in ("rel", "zprel"):
        d = read(addr + insn.length - 1)
        return addr + insn.length + d - (0x100 if d & 0x80 else 0) & 0xFFFF
    if insn.mode == "abs" and insn.flow in ("jump", "call"):
        return read(addr + 1) | read(addr + 2) << 8
    return None


class _Values:
    """What is known about the registers, memory and the stack along a straight piece of code: a number, or
    ("table", address, index register)."""

    def __init__(self):
        self.forget()

    def forget(self):
        self.a = self.x = self.y = None
        self.memory, self.pushed = {}, []

    def step(self, insn, operand):
        name, mode = insn.name, insn.mode
        if mode in ("zp", "zpx", "zpy") and operand is not None:
            operand |= BANK  # the zero page's address
        if name == "LDA":
            self.a = operand if mode == "#" else ("table", operand, mode[3]) if mode in ("absx", "absy") else self.memory.get(operand) \
                if mode in ("zp", "abs") else None
        elif name in ("LDX", "LDY"):
            setattr(self, name[2].lower(), operand if mode == "#" else None)
        elif name in ("CLA", "CLX", "CLY"):
            setattr(self, name[2].lower(), 0)
        elif name in ("STA", "STX", "STY", "STZ") and mode in ("zp", "abs"):
            self.memory[operand] = 0 if name == "STZ" else getattr(self, name[2].lower())
        elif name in ("TAX", "TAY", "TXA", "TYA"):
            setattr(self, name[2].lower(), getattr(self, name[1].lower()))
        elif name in ("INC", "INX", "INY", "DEC", "DEX", "DEY") and (mode == "a" or not mode):
            r = "a" if mode == "a" else name[2].lower()
            v = getattr(self, r)
            setattr(self, r, v + (1 if name[0] == "I" else -1) & 0xFF if isinstance(v, int) else None)
        elif name in ("PHA", "PHX", "PHY"):
            self.pushed.append(getattr(self, name[2].lower()))
        elif name == "PHP":
            self.pushed.append(None)
        elif name in ("PLA", "PLX", "PLY", "PLP"):
            v = self.pushed.pop() if self.pushed else None
            if name != "PLP":
                setattr(self, name[2].lower(), v)
        elif name in ("SAX", "SAY", "SXY"):
            p, q = name[1].lower(), name[2].lower()
            v, w = getattr(self, p), getattr(self, q)
            setattr(self, p, w)
            setattr(self, q, v)
        elif name == "TSX":
            self.x = None
        elif name == "TXS":
            self.pushed = []
        elif mode == "a" or name in ("ORA", "AND", "EOR", "ADC", "SBC", "TMA"):
            self.a = None
        elif name in ("INC", "DEC", "ASL", "LSR", "ROL", "ROR", "TSB", "TRB", "RMB", "SMB"):
            self.memory.pop(operand, None)
        elif mode == "block":
            self.memory = {}


def _operand(read, addr, insn):
    if insn.length == 2:
        return read(addr + 1)
    return read(addr + 1) | read(addr + 2) << 8 if insn.length == 3 else None


def _find(card, entries, tried):
    code, todo = Code(), []

    def arrive(shift, addr, shown):
        if (shift, addr) not in code.leaders and reader(card, shift, addr)(addr) is not None:
            code.leaders.add((shift, addr))
            todo.append((shift, addr, {**shown, addr >> 13: shift + (addr & 0xE000)}))

    def places(shown, to):
        """The places of the banks that can be in `to`'s window; an empty list: none, or nobody knows."""
        window = to >> 13
        if shown.get(window) is not None:
            return [shown[window]] if shown[window] >= 0 else []
        found = tried.get(window, ())
        return sorted(found) if len(found) <= MAX_TRIED else []

    def table(shown, lo, hi, step, plus):
        """The addresses in a table whose halves begin at lo and hi, as far as they lead to code."""
        found, first = [], 0x10000
        most = MAX_TABLE if step == 2 else min(MAX_TABLE, abs(hi - lo) or MAX_TABLE)  # (a table for each half)
        for place in places(shown, lo)[:1]:
            read = reader(card, place - (lo & 0xE000), lo)
            for k in range(most):
                a, b = read(lo + k * step), read(hi + k * step)
                if a is None or b is None or lo + k * step >= first:  # out of the window, or where the code it names begins
                    break
                to = (b << 8 | a) + plus & 0xFFFF
                there = [p for p in places(shown, to) if _begins(card, p, to)]
                if not there:
                    break
                found.append(to)
                if to > lo:
                    first = min(first, to)
        return found

    waiting = list(reversed(entries))  # one after the other: the first ones know most about the windows
    while todo or waiting:
        if not todo:
            arrive(*waiting.pop())
            continue
        shift, addr, shown = todo.pop()
        read, known = reader(card, shift, addr), _Values()

        def go(to, at):
            there = places(shown, to)
            if not there and shown.get(to >> 13) is None:
                code.unknown.add((shift, at))
            for place in there:
                arrive(place - (to & 0xE000), to, shown)

        while (shift, addr) not in code.insns:
            insn = decode(read, addr)
            if insn is None:
                break
            code.insns[shift, addr] = (insn, insn.length)
            behind, operand = addr + insn.length, _operand(read, addr, insn)
            if insn.flow in ("ret", "computed"):
                targets = []
                if insn.mode == "(absx)":
                    targets = table(shown, operand, operand + 1, 2, 0)
                elif insn.flow == "computed" or insn.name == "RTS" and len(known.pushed) >= 2:
                    lo, hi = (known.memory.get(operand), known.memory.get(operand + 1)) if insn.flow == "computed" else (known.pushed[-1], known.pushed[-2])
                    plus = insn.name == "RTS"
                    if insn.flow == "computed" and lo is None and hi is None:  # a pointer in the card itself
                        for place in places(shown, operand)[:1]:
                            at = reader(card, place - (operand & 0xE000), operand)
                            lo, hi = at(operand), at(operand + 1)
                    if isinstance(lo, int) and isinstance(hi, int):
                        targets = [(hi << 8 | lo) + plus & 0xFFFF]
                    elif isinstance(lo, tuple) and isinstance(hi, tuple) and lo[2] == hi[2]:
                        targets = table(shown, lo[1], hi[1], 2 if abs(hi[1] - lo[1]) == 1 else 1, plus)
                for t in targets:
                    go(t, addr)
                if targets:
                    code.tables[shift, addr] = len(targets)
                elif insn.flow == "computed":
                    code.computed.append((shift, addr))
                break
            to = known_target(read, addr, insn)
            if to is not None:
                go(to, addr)
            if insn.flow == "call" and read(behind) is not None:
                arrive(shift, behind, shown)  # it comes back here
            if insn.flow in ("jump", "call", "break"):
                break
            if insn.name == "TAM":
                place = card.place(known.a) if isinstance(known.a, int) else None
                shown = dict(shown)
                for w in range(8):
                    if operand >> w & 1:
                        shown[w] = None if not isinstance(known.a, int) else -1 if place is None else place
                        if place is not None:
                            code.mapped.setdefault(w, set()).add(place)
                if operand >> (addr >> 13) & 1:  # the ground it stands on
                    if place is not None:
                        arrive(place - (behind & 0xE000), behind & 0xFFFF, shown)
                    break
            known.step(insn, operand)
            addr = behind
    return code


def _begins(card, place, to):
    """Could an instruction begin there? Not behind a table's end, mostly."""
    at = place + (to & 0x1FFF)
    return at < len(card.bytes) and card.bytes[at] != 0 and TABLE[card.bytes[at]].documented


def find_code(card, entries) -> Code:
    """entries: (shift, address, what is known of the windows: window -> place of its bank, or -1: none of the card's)."""
    tried = {}
    for _ in range(6):  # each round knows of the banks the one before saw being mapped
        code = _find(card, entries, tried)
        if code.mapped == tried:
            break
        tried = {w: tried.get(w, set()) | code.mapped.get(w, set()) for w in {*tried, *code.mapped}}
    return code
