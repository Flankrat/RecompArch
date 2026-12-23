# SPDX-License-Identifier: GPL-3.0-or-later
"""Finds V30MZ code: starts at known entry points and follows every jump and call.

    code = find_code(read_byte, entries)

read_byte(20-bit address) returns the byte there, or None where there is no (fixed) code. Entries and all places in
the result are pairs (segment, offset): the same bytes can be reached with several, and the offset matters to the code.

Known are jumps and calls that carry their target, near or far, and the switch: a jump or call through a table in the
program's own segment (CS: prefix, a constant for the table's place). Its entries are read for as long as they look
like code near by. What only a register, the stack or another segment's memory leads to is listed in `computed`: it
runs in the interpreter until a later build is told of it. A wrong guess does no harm: recompiled code is only
entered where the program really arrives.
"""

from dataclasses import dataclass, field

from v30mz.isa import CS, decode

NEAR = 0x4000      # how far from the jump a switch's targets may lie
MOST_CASES = 512


@dataclass
class Code:
    insns: dict = field(default_factory=dict)     # (segment, offset) -> Insn
    leaders: set = field(default_factory=set)     # places execution can arrive at from elsewhere
    calls: set = field(default_factory=set)       # those that are called
    tables: dict = field(default_factory=dict)    # place of a switch's table -> the offsets in it
    computed: list = field(default_factory=list)  # jumps and calls whose target isn't known


def fetch(read_byte, segment, offset):
    """The instruction at a place, or None. Offsets start again at 0 behind 0xFFFF; instructions that lie across that
    edge are left to the interpreter."""
    base = segment << 4
    insn = decode(lambda at: read_byte((base + at) & 0xFFFFF) if at <= 0xFFFF else None, offset)
    return insn


def _table(read_byte, segment, at, jump):
    found, end = [], None
    while at + 1 <= 0xFFFF and len(found) < MOST_CASES and (end is None or at < end):
        low, high = (read_byte(((segment << 4) + at + k) & 0xFFFFF) for k in (0, 1))
        if low is None or high is None:
            break
        to = low | high << 8
        if abs(to - jump) > NEAR or fetch(read_byte, segment, to) is None:
            break
        if to > at:  # code follows the table: it can't be longer than that
            end = min(end or to, to)
        found.append(to)
        at += 2
    return found


def find_code(read_byte, entries) -> Code:
    code, todo = Code(), []

    def arrive(segment, offset):
        place = (segment, offset & 0xFFFF)
        if place not in code.leaders and fetch(read_byte, *place):
            code.leaders.add(place)
            todo.append(place)

    def go(insn, segment, offset):  # where a jump or call leads
        if insn.calls:
            code.calls.add((segment, offset & 0xFFFF))
        arrive(segment, offset)

    for entry in entries:
        arrive(*entry)
    while todo:
        segment, offset = todo.pop()
        while (segment, offset) not in code.insns:
            insn = fetch(read_byte, segment, offset)
            if insn is None:
                break
            code.insns[segment, offset] = insn
            after = offset + insn.size
            if insn.near is not None:
                go(insn, segment, after + insn.near)
            elif insn.far:
                go(insn, *insn.far)
            elif insn.op in (0xFE, 0xFF) and 2 <= insn.field <= 5:
                table = insn.constant(2) if insn.over == CS and insn.field in (2, 4) and (
                    insn.modrm >> 6 == 2 or insn.modrm & 0xC7 == 6) else None
                cases = _table(read_byte, segment, table, offset) if table is not None else []
                if insn.modrm >> 6 == 0:
                    cases = cases[:1]  # no index: one pointer, not a table
                if cases:
                    code.tables[segment, table] = cases
                    for case in cases:
                        go(insn, segment, case)
                else:
                    code.computed.append((segment, offset))
            # places the program comes back to by itself: from calls and interrupts; behind a repeated instruction, which
            # the interpreter may have had to finish; behind MOV CS, which recompiled code leaves
            if insn.comes_back or (insn.rep and insn.string) or insn.moves_cs:
                if after <= 0xFFFF:
                    arrive(segment, after)
            if insn.ends or insn.moves_cs or after > 0xFFFF:
                break
            offset = after
    return code
