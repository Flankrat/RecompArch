# SPDX-License-Identifier: GPL-3.0-or-later
"""Finds SPC700 code: starts at known entry points and follows every jump and call.

    code = find_code(read_byte, entries)

read_byte(address) returns the byte there, or None where there is no (fixed) code. Sound programs
are copied into the SPC700's RAM by the game, so "the program" is what lies there after the copy.
Where a TCALL or a JMP [!a+X] goes is read from memory while running, so it isn't found here
(`computed` lists such places): it runs in the interpreter until a later build is told of it.
"""

import sys
from dataclasses import dataclass, field
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from cpu8.text import signed8  # noqa: E402

from spc700.isa import decode  # noqa: E402


@dataclass
class Code:
    insns: dict = field(default_factory=dict)     # address -> (Insn, length)
    leaders: set = field(default_factory=set)     # addresses execution can arrive at from elsewhere
    calls: set = field(default_factory=set)       # those that are called
    computed: list = field(default_factory=list)  # addresses of jumps whose target isn't known


def known_target(read_byte, addr, insn):
    """Where a jump, branch or call goes, or None."""
    behind = addr + insn.length
    if insn.flow not in ("jump", "branch", "call"):
        return None
    last = read_byte(behind - 1 & 0xFFFF)
    if insn.op == 0x4F:                       # PCALL
        return 0xFF00 | last
    if insn.op in (0x3F, 0x5F):               # CALL, JMP
        return read_byte(behind - 2 & 0xFFFF) | last << 8
    return behind + signed8(last) & 0xFFFF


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
            if insn.flow == "call":
                code.calls.add(to)
            if insn.flow in ("call", "tcall") or insn.op == 0x0F:
                arrive(behind)  # the call comes back here; so does RETI after BRK
            if insn.flow in ("computed", "tcall"):
                code.computed.append(addr)
            if insn.flow not in ("next", "branch"):
                break
            addr = behind
    return code
