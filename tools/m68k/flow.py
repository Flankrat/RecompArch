# SPDX-License-Identifier: GPL-3.0-or-later
"""Finds 68000 code: starts at known entry points and follows every branch, call and jump.

    code = find_code(read_word, entries)

read_word(address) returns the program word there, or None where there is no (fixed) code. The
result lists every instruction found, the addresses something jumps to, and the places where the
way on is only known while playing (a jump through a register, a return). Code only such a
place leads to is not found here: it runs in the interpreter until a later build is told of it.

Two kinds of jump through registers are followed all the same:
- an address register that was last given a constant (lea f,a2 ... jsr (a2));
- tables of jumps: of distances (move.w table(pc,d0.w),d0; jmp base(pc,d0.w)), of addresses
  (movea.l table(pc,d0.w),a0; jmp (a0)) and of branches (jmp table(pc,d0.w) into a row of bra).
A guess that is wrong costs nothing but a few functions nobody enters: compiled code only runs
where the processor really is.
"""

from dataclasses import dataclass, field

from m68k.isa import (ABSL, ABSW, AN, D16, DN, IDX, IMM, IND, PCD16, PCIDX, POST, PRE, Insn, decode,
                      extension_words)

MAX_TABLE = 1024  # entries


@dataclass
class Code:
    insns: dict = field(default_factory=dict)      # address -> (Insn, [extension words])
    leaders: set = field(default_factory=set)      # addresses execution can arrive at from elsewhere
    calls: set = field(default_factory=set)        # those that are called
    computed: list = field(default_factory=list)   # (address, "jump" / "call"): target not known
    tables: list = field(default_factory=list)     # (address of the jump, of its table, entries)


def _s8(v):
    v &= 0xFF
    return v - 0x100 if v & 0x80 else v


def _s16(v):
    return v - 0x10000 if v & 0x8000 else v


def known_target(addr, insn, words):
    """Where a jump, branch or call goes, if the program words alone tell; else None."""
    if insn.name in ("BRA", "BSR", "Bcc", "DBcc"):
        disp = _s8(insn.data.value) if insn.data is not None else _s16(words[0])
        return (addr + 2 + disp) & 0xFFFFFFFF
    if insn.name in ("JMP", "JSR"):
        return _constant(insn.src, words, addr + 2, {})
    return None


def _constant(ea, words, at, regs):
    """The address an operand names, if it is always the same. at: where its words lie; regs: the
    address registers whose contents are known."""
    if ea.mode == ABSW:
        return _s16(words[0]) & 0xFFFFFFFF
    if ea.mode == ABSL:
        return words[0] << 16 | words[1]
    if ea.mode == PCD16:
        return (at + _s16(words[0])) & 0xFFFFFFFF
    if ea.mode == IND:
        return regs.get(ea.reg.value)
    if ea.mode == D16 and ea.reg.value in regs:
        return (regs[ea.reg.value] + _s16(words[0])) & 0xFFFFFFFF
    return None


def _indexed(ea, words, at, regs):
    """(base address, index register: 0-7 d, 8-15 a) of d8(PC,Xn) or of d8(An,Xn) with a known An."""
    if ea is None or ea.mode not in (IDX, PCIDX):
        return None
    base = at if ea.mode == PCIDX else regs.get(ea.reg.value)
    return None if base is None else ((base + _s8(words[0])) & 0xFFFFFFFF, words[0] >> 12)


def _changes(insn, words):
    """The address registers an instruction gives another value."""
    out = {ea.reg.value for ea in (insn.src, insn.dst) if ea is not None and ea.mode in (POST, PRE)}
    if insn.dst is not None and insn.dst.mode == AN:
        out.add(insn.dst.reg.value)
    if insn.name in ("LEA", "ADDA", "SUBA"):
        out.add(insn.rx.value)
    elif insn.name in ("LINK", "UNLK") or (insn.name == "MOVE_USP" and insn.variant == "from_usp"):
        out.add(insn.ry.value)
    elif insn.name == "EXG":
        if insn.variant == "aa":
            out.add(insn.rx.value)
        if insn.variant != "dd":
            out.add(insn.ry.value)
    elif insn.name == "CMPM" or insn.variant == "mem" and insn.rx is not None:
        out |= {insn.rx.value, insn.ry.value}
    elif insn.name == "MOVEM" and insn.variant == "to_reg":
        out |= {n for n in range(8) if words[0] >> (8 + n) & 1}
    return out


def _loaded_from(line, reg):
    """The instruction that gave the index register `reg` its value, from the few before: a load out
    of a table. (Insn, its (base, index), its size) or None."""
    for insn, words, regs, addr in reversed(line[-6:]):
        if insn.name == "MOVE" and insn.dst.mode == DN and insn.dst.reg.value == reg or \
                insn.name == "MOVEA" and insn.dst.reg.value == reg - 8:
            table = _indexed(insn.src, words, addr + 2, regs)
            return table and (insn, table, insn.size)
        if insn.name == "ADDA" and insn.rx.value == reg - 8:
            table = _indexed(insn.src, words, addr + 2, regs)
            return table and (insn, table, insn.size)
    return None


def _table_targets(read_word, table, size, target_of):
    """The targets in a table: it ends where something isn't one, or where the first target begins."""
    out, addr, end = [], table, None
    while len(out) < MAX_TABLE and (end is None or addr < end):
        hi, lo = read_word(addr), read_word(addr + 2) if size == 4 else 0
        if hi is None or lo is None:
            break
        to = target_of(hi << 16 | lo if size == 4 else _s16(hi)) & 0xFFFFFFFF
        op = None if to & 1 else read_word(to)
        if op is None or decode(op) is None or table <= to < addr + size:
            break
        if to > addr:
            end = to if end is None else min(end, to)
        out.append(to)
        addr += size
    return out


def _jump_table(read_word, addr, insn, words, regs, line):
    """(table, targets) of a jump or call through a table, or None."""
    ea = insn.src
    if ea.mode == IND:  # jmp (a0) behind movea.l table(..),a0 or adda.w table(..),a0
        found = _loaded_from(line, 8 + ea.reg.value)
        if found is None:
            return None
        load, (table, _), size = found
        if load.name == "MOVEA" and size == 4:
            return table, _table_targets(read_word, table, 4, lambda v: v)
        base = next((r.get(ea.reg.value) for i, w, r, a in reversed(line) if i is load), None)
        if load.name == "ADDA" and size == 2 and base is not None:
            return table, _table_targets(read_word, table, 2, lambda v: base + v)
        return None
    where = _indexed(ea, words, addr + 2, regs)
    if where is None:
        return None
    base, index = where
    found = _loaded_from(line, index)
    if found is not None and found[0].name != "ADDA" and found[2] == 2:
        return found[1][0], _table_targets(read_word, found[1][0], 2, lambda v: base + v)
    rows, at = [], base  # a row of bra.w or jmp
    while len(rows) < MAX_TABLE:
        op = read_word(at)
        row = decode(op) if op is not None else None
        if row is None or row.name not in ("BRA", "JMP") or row.name == "BRA" and row.size != 2 or \
                (rows and op != read_word(base)):
            break
        rows.append(at)
        at += 2 + 2 * extension_words(row)
    return (base, rows) if len(rows) > 1 else None


# After these the next instruction isn't reached, or only through the exception's handler.
ENDS = frozenset(("BRA", "JMP", "RTS", "RTE", "RTR", "ILLEGAL", "LINE_A", "LINE_F", "STOP"))


def find_code(read_word, entries, code=None) -> Code:
    """code: what an earlier call found, to be added to; else a new one."""
    code, todo = Code() if code is None else code, []

    def arrive(addr, regs=None):
        if addr is not None and not addr & 1 and read_word(addr) is not None and addr not in code.leaders:
            code.leaders.add(addr)
            todo.append((addr, regs or {}))

    for e in entries:
        arrive(e)
    while todo:
        addr, regs = todo.pop()
        line = []  # the instructions before, each with the registers known when it began
        while addr not in code.insns:
            op = read_word(addr)
            if op is None:
                break
            insn = decode(op) or Insn(op, "ILLEGAL")
            n = extension_words(insn)
            # one word more than the instruction has: the 68000 reads ahead
            words = [read_word(addr + 2 + 2 * k) for k in range(n + 1)]
            if None in words:
                break
            code.insns[addr] = (insn, words)
            behind = addr + 2 + 2 * n
            to = known_target(addr, insn, words)
            if insn.name in ("JMP", "JSR", "BSR"):
                if to is None:
                    to = _constant(insn.src, words, addr + 2, regs)
                if to is None:
                    table = _jump_table(read_word, addr, insn, words, regs, line)
                    if table and table[1]:
                        code.tables.append((addr, table[0], len(table[1])))
                        for t in table[1]:
                            arrive(t, regs)
                            if insn.name == "JSR":
                                code.calls.add(t)
                    else:
                        code.computed.append((addr, "jump" if insn.name == "JMP" else "call"))
            arrive(to, regs)
            line.append((insn, words, regs, addr))
            changed = _changes(insn, words)
            if changed:
                regs = {r: v for r, v in regs.items() if r not in changed}
            if insn.name == "LEA":
                value = _constant(insn.src, words, addr + 2, line[-1][2])
                if value is not None:
                    regs = {**regs, insn.rx.value: value}
            elif insn.name == "MOVEA" and insn.size == 4 and insn.src.mode == IMM:
                regs = {**regs, insn.dst.reg.value: words[0] << 16 | words[1]}
            if insn.name in ("JSR", "BSR"):
                code.calls.add(to)
                arrive(behind, regs)  # the call comes back here
            if insn.name in ENDS:
                if insn.name == "STOP":
                    arrive(behind, regs)
                break
            if insn.name in ("TRAP", "TRAPV", "CHK", "DIVU", "DIVS"):
                arrive(behind, regs)  # a handler may come back here
            addr = behind
    code.calls.discard(None)
    return code
