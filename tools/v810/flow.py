# SPDX-License-Identifier: GPL-3.0-or-later
"""Finds V810 code: starts at known entry points and follows every branch, call and jump.

    code = find_code(read_half, entries)

read_half(address) returns the program's halfword there, or None where there is no (fixed) code.

A V810 program makes an address out of two constants (MOVHI, then MOVEA) and jumps through a
register; its start-up code and far calls all look like that. So along each straight piece of code
the finder keeps note of registers whose value it knows. It also knows the shape of a switch: a table
address plus something unknown, a load from there, a jump to what was loaded. It then reads the
table for as long as the entries look like code near by.

A wrong guess does no harm: recompiled code is only entered where the program really arrives. What
is missed runs in the interpreter until a later build is told of it.
"""

from dataclasses import dataclass, field

if __package__:
    from .isa import decode, is_long
else:
    from isa import decode, is_long

NEAR = 0x10000      # how far from the jump a switch's targets may lie
MOST_CASES = 1024

# What the finder can know about a register: ("is", n), ("near", n) = n plus something unknown,
# ("from", n) = loaded from a table at n; nothing otherwise.


@dataclass
class Code:
    insns: dict = field(default_factory=dict)      # address -> (Insn, [halfwords])
    leaders: set = field(default_factory=set)      # addresses execution can arrive at from elsewhere
    calls: set = field(default_factory=set)        # those that are called
    tables: dict = field(default_factory=dict)     # address of a switch's table -> its targets
    computed: list = field(default_factory=list)   # addresses of jumps whose target isn't known
    returns: list = field(default_factory=list)    # jumps through r31: the way back from a call
    constants: set = field(default_factory=set)    # addresses of the program that the code puts together (functions, data)


ENDS = frozenset(("JR", "JAL", "JMP", "RETI", "ILLEGAL", "HALT", "TRAP"))
WRITES_NOTHING = frozenset(("CMP", "Bcond", "ST.B", "ST.H", "ST.W", "OUT.B", "OUT.H", "OUT.W", "LDSR", "CLI", "SEI",
                            "CMPF.S"))


def _step(insn, known):
    """What is known about the registers after one instruction."""
    a, b, k = known.get(insn.reg1), known.get(insn.reg2), insn.imm
    new = None
    if insn.name in ("MOVHI", "MOVEA", "ADDI") and a:
        new = (a[0], (a[1] + (k << 16 if insn.name == "MOVHI" else k)) & 0xFFFFFFFF) if a[0] != "from" else None
    elif insn.name == "MOVHI":
        new = ("near", k << 16)          # the table's upper half added to an index
    elif insn.name == "MOV":
        new = ("is", k) if k is not None else a
    elif insn.name == "ADD":
        if k is not None:
            new = (b[0], (b[1] + k) & 0xFFFFFFFF) if b and b[0] != "from" else None
        elif a and b and a[0] == b[0] == "is":
            new = ("is", (a[1] + b[1]) & 0xFFFFFFFF)
        else:
            one = [v for v in (a, b) if v and v[0] == "is" and v[1] > 0xFFFF]
            new = ("near", one[0][1]) if len(one) == 1 else None
    elif insn.name == "LD.W" and a and a[0] != "from":
        new = ("from", (a[1] + k) & 0xFFFFFFFF)
    if insn.name in WRITES_NOTHING:
        return
    if insn.name in ("MUL", "MULU", "DIV", "DIVU"):
        known.pop(30, None)
    if insn.name.endswith(("BSU", "BSD")):
        for r in range(26, 31):
            known.pop(r, None)
        return
    if insn.reg2:
        if new:
            known[insn.reg2] = new
        else:
            known.pop(insn.reg2, None)


def _word(read_half, addr):
    lo, hi = read_half(addr), read_half(addr + 2)
    return None if lo is None or hi is None else lo | hi << 16


def _table(read_half, at, jump):
    """The targets of the switch whose table lies at `at`."""
    found, end = [], None
    while not at & 3 and len(found) < MOST_CASES:
        to = _word(read_half, at) if end is None or at < end else None
        if to is None or to & 1 or abs(to - jump) > NEAR or read_half(to) is None:
            break
        if to > at:  # code follows the table: it can't be longer than that
            end = min(end or to, to)
        found.append(to)
        at += 4
    return found


def find_code(read_half, entries) -> Code:
    code, todo, seen = Code(), [], {}

    def arrive(addr, known=None):
        if addr is None or addr & 1 or read_half(addr) is None:
            return
        code.leaders.add(addr)
        if addr not in seen:
            seen[addr] = True
            todo.append((addr, dict(known or {})))

    for e in entries:
        arrive(e)
    while todo:
        addr, known = todo.pop()
        known[0] = ("is", 0)
        while addr not in code.insns:
            h0 = read_half(addr)
            h1 = read_half(addr + 2) if h0 is not None and is_long(h0) else 0
            if h0 is None or h1 is None or h0 == h1 == 0xFFFF:  # (FFFF FFFF: empty cartridge memory behind the code)
                break
            insn = decode(h0, h1)
            after = (addr + insn.size) & 0xFFFFFFFF
            code.insns[addr] = (insn, [h0, h1][:insn.size // 2])
            if insn.name in ("Bcond", "JR", "JAL"):
                to = (addr + insn.imm) & 0xFFFFFFFF
                if insn.name == "JAL" and to == after:
                    known[31] = ("is", after)  # "where am I", the first half of a call through a register
                    arrive(after, known)
                elif insn.name == "JAL":
                    code.calls.add(to)
                    arrive(to)
                    arrive(after)
                elif insn.cond != 13:
                    arrive(to, known)
                if insn.cond == 5:
                    break
            elif insn.name == "JMP":
                to = known.get(insn.reg1)
                if insn.reg1 == 31 and not to:
                    code.returns.append(addr)
                elif to and to[0] == "is":
                    arrive(to[1] & ~1)
                    if known.get(31, (0, 0))[0] == "is" and insn.reg1 != 31:
                        code.calls.add(to[1] & ~1)
                elif to and to[0] == "from" and (cases := _table(read_half, to[1], addr)):
                    code.tables[to[1]] = cases
                    for case in cases:
                        arrive(case)
                else:
                    code.computed.append(addr)
                back = known.get(31)
                if insn.reg1 != 31 and back and back[0] == "is":
                    arrive(back[1] & ~1)  # r31 was set by hand: the call comes back there
            elif insn.name in ("TRAP", "HALT"):
                arrive(after)
            if insn.name in ENDS:
                break
            _step(insn, known)
            made = known.get(insn.reg2) if insn.name in ("MOVEA", "ADDI") else None
            if made and made[0] == "is" and not made[1] & 1 and read_half(made[1]) is not None:
                code.constants.add(made[1])
            addr = after
    return code
