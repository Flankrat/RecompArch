# SPDX-License-Identifier: GPL-3.0-or-later
"""Finds Z80 code: starts at known entry points and follows every jump and call.

    code = find_code(read_byte, entries)

read_byte(address) returns the byte there, or None where there is no (fixed) code. What only a
JP (HL) or a pushed address leads to is not found here (`computed` lists such places): it runs in
the interpreter until a later build is told of it.
"""

from dataclasses import dataclass, field

from z80.isa import decode


@dataclass
class Code:
    insns: dict = field(default_factory=dict)     # address -> (Insn, length)
    leaders: set = field(default_factory=set)     # addresses execution can arrive at from elsewhere
    calls: set = field(default_factory=set)       # those that are called
    computed: list = field(default_factory=list)  # addresses of jumps whose target isn't known


def known_target(read_byte, addr, insn):
    """Where a jump, branch, call or RST goes, or None."""
    behind = addr + insn.length
    if insn.flow == "rst":
        return insn.op & 0x38
    if insn.prefix == "ED" and insn.flow == "branch":
        return addr  # LDIR and its kin start again
    if insn.flow not in ("jump", "branch", "call", "call?"):
        return None
    if insn.op < 0x40:  # JR, DJNZ
        d = read_byte(behind - 1 & 0xFFFF)
        return (behind + d - (0x100 if d & 0x80 else 0)) & 0xFFFF
    return read_byte(behind - 2 & 0xFFFF) | read_byte(behind - 1 & 0xFFFF) << 8


def find_code(read_byte, entries) -> Code:
    code, todo = Code(), []

    def arrive(addr):
        addr &= 0xFFFF
        if addr not in code.leaders and read_byte(addr) is not None:
            code.leaders.add(addr)
            todo.append(addr)

    for e in entries:
        arrive(e)
    while todo:
        addr = todo.pop()
        while addr not in code.insns:
            insn = decode(read_byte, addr)
            if insn is None or addr + insn.length > 0x10000:
                break
            code.insns[addr] = (insn, insn.length)
            behind = addr + insn.length
            to = known_target(read_byte, addr, insn)
            if to is not None:
                arrive(to)
            if insn.flow in ("call", "call?", "rst"):
                code.calls.add(to)
                arrive(behind)  # the call comes back here
            if insn.flow == "computed":
                code.computed.append(addr)
            if insn.flow == "halt":
                arrive(behind)  # an interrupt wakes it
            if insn.flow in ("jump", "call", "rst", "ret", "computed", "halt"):
                break
            addr = behind
    return code
