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
    """A place is walked once for each mode a function around it can have begun in (that is all PLP asks of the function),
    never once for each function: a console's list can name thousands of places, and from most of them half the program
    can be reached. How a function returns is found by going back from its RTS and RTL to its start.

    So functions that began in the same mode share each place's walk: behind a PLP the widths the first walk to get there
    kept with PHP count for all of them. A wrong guess costs speed only (recompiled code asks behind PLP).

    Nothing recurses with the program: a return found late can reach a long chain of callers, and each step back to a
    caller goes on a list (`back`) that the loops below work off, so 2,000 nested calls need no deeper Python stack than one."""
    code, todo = Code(), []       # a node: the mode the function began in << 27 | a key
    back = []                     # (node, the node before it): ways back from a called function, still to be entered
    walked = {}                   # node -> the node before it in the walk that found it, or -1
    came = {}                     # node -> nodes that jump or branch to it, or fall into a walk that was there first
    exits = {}                    # node -> the modes, a bit for each, in which RTS and RTL are reached from it
    waiting = {}                  # a function's first node -> {(the call's node, the address behind the call)}

    def arrive(node, before):
        key = node & 0x7FFFFFF
        if read_byte(key & 0xFFFFFF) is not None:
            code.leaders.add(key)
            if before >= 0:
                enter(node, before)
            if node not in walked:
                todo.append(node)

    def enter(node, before):
        """Execution goes from `before` to `node`, so it returns from there however it returns from here."""
        if before not in came.setdefault(node, set()):
            came[node].add(before)
            returns(before, exits.get(node, 0))

    def call(node, target, behind):
        first = target & 0x7000000 | target >> 24 << 27 | target & 0xFFFFFF
        code.calls.add(target)
        arrive(first, -1)
        waiting.setdefault(first, set()).add((node, behind))
        come_back(first, (node, behind), exits.get(first, 0))

    def come_back(first, caller, modes):
        """The called function returns in these modes: the caller goes on behind the call. Only noted here; arriving there
        can find the caller's own returns, and so on up the chain, which would recurse once per level."""
        node, behind = caller
        for mode in range(8):
            if modes >> mode & 1:
                back.append((node & 0x38000000 | mode << 24 | behind, node))

    def returns(node, modes):
        """RTS or RTL is reached from `node` in these modes: tell everything before it, and the callers."""
        up = [(node, modes)]
        while up:
            node, modes = up.pop()
            new = modes & ~exits.get(node, 0)
            if not new:
                continue
            exits[node] = exits.get(node, 0) | new
            if walked.get(node, -1) >= 0:
                up.append((walked[node], new))
            up += [(b, new) for b in came.get(node, ())]
            for caller in tuple(waiting.get(node, ())):
                come_back(node, caller, new)

    def walk(node):
        first, last = node & 0x38000000, -1
        pushed, before = [], ""
        while node not in walked:
            walked[node] = last
            key = node & 0x7FFFFFF
            mode, addr = key & 0x7000000, key & 0xFFFFFF
            insn = decode(read_byte, addr, key >> 24)
            if insn is None or (addr & 0xFFFF) + insn.length > 0x10000:
                return
            new = key not in code.insns
            code.insns[key] = (insn, insn.length)
            behind = addr & 0xFF0000 | addr + insn.length & 0xFFFF
            to = known_target(read_byte, addr, insn)
            if insn.flow == "call" and to is not None:
                call(node, mode | to, behind)
            elif to is not None:
                arrive(first | mode | to, node)
            elif insn.operand == "(a,X)" and insn.flow in ("call", "computed"):
                for t in table_targets(read_byte, addr, insn):
                    if insn.flow == "call":
                        call(node, mode | t, behind)
                    else:
                        arrive(first | mode | t, node)
            if new and (insn.flow == "computed" or insn.flow == "call" and to is None):
                code.computed.append(key)
            if insn.flow == "call" and to is None:
                arrive(first | mode | behind, node)     # BRK and COP come back with RTI, a computed call most likely so
            if insn.name in ("RTS", "RTL"):
                returns(node, 1 << (key >> 24))
            if insn.flow not in ("next", "branch", "block"):
                return
            if insn.name == "PHP":
                pushed.append(key >> 24)
            value = _operand(read_byte, addr, insn)
            succ = _mode_behind(insn, value, before, pushed, first >> 27) << 24 | behind
            if code.next.setdefault(key, succ) != succ or insn.name == "WAI":
                code.leaders.add(succ)          # entered from outside
            if insn.flow == "block":
                code.leaders.add(key)
            node, last, before = first | succ, node, insn.name
        if last >= 0:
            enter(node, last)

    for e in entries:
        arrive(e >> 24 << 27 | e, -1)
    while todo or back:
        while todo or back:
            while back:
                arrive(*back.pop())
            if todo:
                walk(todo.pop())
        # functions never seen to return: they leave the widths alone
        for target, callers in [(t, c) for t, c in waiting.items() if not exits.get(t)]:
            for caller, at in callers:
                arrive(caller & 0x38000000 | target & 0x7000000 | at, caller)
    return code
