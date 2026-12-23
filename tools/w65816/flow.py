# SPDX-License-Identifier: GPL-3.0-or-later
"""Finds 65816 code: starts at known entry points and follows every jump and call.

    code = find_code(read_byte, entries)

read_byte(address) returns the byte at a 24-bit address, or None where there is no (fixed) code. A place in
a program is a key: the mode (isa.py) << 24 | address, because the same bytes mean other instructions in another mode.

How wide the registers are is carried along: REP and SEP say it themselves, a function is followed to its
returns to learn how it leaves them, PLP gives back what the last PHP on the way kept (else what the function began
with), and XCE behind CLC or SEC is plain. All but the first are guesses. A wrong one costs speed and
nothing else: recompiled code asks behind PLP and XCE, and wherever it is entered from outside the mode is
part of the key, so the interpreter takes over.
"""

import sys
from dataclasses import dataclass, field
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from cpu8.text import signed8  # noqa: E402

from w65816.isa import EMULATION, decode  # noqa: E402


@dataclass
class Code:
    insns: dict = field(default_factory=dict)     # key -> (Insn, length)
    next: dict = field(default_factory=dict)      # key -> the key behind it, where execution can go on there
    leaders: set = field(default_factory=set)     # keys execution can arrive at from elsewhere
    calls: set = field(default_factory=set)       # those that are called
    computed: list = field(default_factory=list)  # keys of jumps and calls whose targets aren't all known


def _operand(read_byte, addr, insn):
    """The operand bytes as a number."""
    bank = addr & 0xFF0000
    return sum(read_byte(bank | (addr + 1 + k & 0xFFFF)) << 8 * k for k in range(insn.length - 1))


def known_target(read_byte, addr, insn):
    """Where a jump, branch or call goes (24 bits), or None."""
    if insn.flow not in ("jump", "branch", "call") or insn.operand not in ("r", "rl", "a", "al"):
        return None
    v, bank = _operand(read_byte, addr, insn), addr & 0xFF0000
    if insn.operand == "al":
        return v
    if insn.operand == "a":
        return bank | v
    return bank | (addr + insn.length + (signed8(v) if insn.operand == "r" else v) & 0xFFFF)


def table_targets(read_byte, addr, insn, most=256):
    """JMP (a,X) and JSR (a,X): the addresses in the table, as far as it looks like one: it ends where there is no
    program, where an entry leads nowhere, or where the code it leads to begins."""
    bank, at = addr & 0xFF0000, _operand(read_byte, addr, insn)
    start, end, found = at, 0xFFFF, []
    while at < end and len(found) < most:
        lo, hi = read_byte(bank | at), read_byte(bank | at + 1)
        if lo is None or hi is None or read_byte(bank | hi << 8 | lo) is None:
            break
        to = hi << 8 | lo
        found.append(bank | to)
        if to > start:
            end = min(end, to)
        at += 2
    return found


def _mode_behind(insn, value, before, pushed, first):
    """The mode behind an instruction. value: its operand; before: the name of the instruction before it; pushed:
    the modes PHP has kept; first: the mode the function began in."""
    mode = insn.mode
    if insn.name == "XCE":
        return {"CLC": mode & 3, "SEC": 7}.get(before, mode)
    if mode & EMULATION:
        return mode
    if insn.name == "REP":
        return mode & ~(value >> 4 & 3)
    if insn.name == "SEP":
        return mode | value >> 4 & 3
    if insn.name == "PLP":
        return pushed.pop() if pushed else first & 3
    return mode


def find_code(read_byte, entries) -> Code:
    code, todo, seen = Code(), [], set()
    exits, waiting = {}, {}   # function -> modes it returns in; function -> (caller's function, address behind the call)

    def arrive(func, key):
        if read_byte(key & 0xFFFFFF) is not None:
            code.leaders.add(key)
            if (func, key) not in seen:
                todo.append((func, key))

    def call(func, target, behind):
        code.calls.add(target)
        arrive(target, target)
        waiting.setdefault(target, []).append((func, behind))
        for mode in tuple(exits.get(target, ())):
            arrive(func, mode << 24 | behind)

    def walk(func, key):
        pushed, before = [], ""
        while (func, key) not in seen:
            seen.add((func, key))
            mode, addr = key & 0x7000000, key & 0xFFFFFF
            insn = decode(read_byte, addr, key >> 24)
            if insn is None or (addr & 0xFFFF) + insn.length > 0x10000:
                return
            code.insns[key] = (insn, insn.length)
            behind = addr & 0xFF0000 | addr + insn.length & 0xFFFF
            to = known_target(read_byte, addr, insn)
            if insn.flow == "call" and to is not None:
                call(func, mode | to, behind)
            elif to is not None:
                arrive(func, mode | to)
            elif insn.operand == "(a,X)" and insn.flow in ("call", "computed"):
                for t in table_targets(read_byte, addr, insn):
                    if insn.flow == "call":
                        call(func, mode | t, behind)
                    else:
                        arrive(func, mode | t)
            if insn.flow == "computed" or insn.flow == "call" and to is None:
                code.computed.append(key)
            if insn.flow == "call" and to is None:
                arrive(func, mode | behind)     # BRK and COP come back with RTI, a computed call most likely so
            if insn.name in ("RTS", "RTL") and key >> 24 not in exits.setdefault(func, set()):
                exits[func].add(key >> 24)
                for caller, at in waiting.get(func, ()):
                    arrive(caller, mode | at)
            if insn.flow not in ("next", "branch", "block"):
                return
            if insn.name == "PHP":
                pushed.append(key >> 24)
            value = _operand(read_byte, addr, insn)
            succ = _mode_behind(insn, value, before, pushed, func >> 24) << 24 | behind
            if code.next.setdefault(key, succ) != succ or insn.name == "WAI":
                code.leaders.add(succ)          # entered from outside
            if insn.flow == "block":
                code.leaders.add(key)
            key, before = succ, insn.name

    for e in entries:
        arrive(e, e)
    while todo:
        while todo:
            walk(*todo.pop())
        for target, callers in waiting.items():  # functions never seen to return: they leave the widths alone
            if not exits.get(target):
                for caller, at in callers:
                    arrive(caller, target & 0x7000000 | at)
    return code
