# SPDX-License-Identifier: GPL-3.0-or-later
"""Finds Z80 code in a cartridge with banks: starts at known entry points and follows every jump and call.

    code = find_code(cart, entries)

An address alone doesn't name an instruction, since a cartridge shows other banks at the same addresses: what counts is the address
AND the place in the file whose byte is there. "Place minus address" is called `shift` here, and an instruction's name is
(shift, address). cart: tools/sms/cart.py.

What a window shows is known where the program has just chosen it with a fixed number (LD A,bank; LD (FFFFh),A). Elsewhere every bank
is tried that the program chooses for that window somewhere, if they are few. Being wrong costs only space: compiled code is entered
only where the console says that this place of the file is there now (runtime/retro_mesen/sms_machine.cpp SmsCpu::Fits).

What only a computed jump leads to is looked for in two shapes: a table of addresses, or of JP instructions, whose own address was
loaded shortly before the JP (HL). A call with a bank's number in E and an address in HL is how the SDCC compiler calls into other
banks. The rest is listed in `computed`; it runs in the interpreter until a later build is told of it.
"""

from dataclasses import dataclass, field

from z80.flow import known_target
from z80.isa import decode

MAX_TABLE = 128
MAX_TRIED = 4  # banks for a window nothing is known of
REGS = ("b", "c", "d", "e", "h", "l", None, "a")
PAIRS = ("bc", "de", "hl")


@dataclass
class Code:
    insns: dict = field(default_factory=dict)     # (shift, address) -> (Insn, length)
    leaders: set = field(default_factory=set)     # (shift, address) execution can arrive at from elsewhere
    computed: list = field(default_factory=list)  # jumps whose targets weren't found
    unknown: set = field(default_factory=set)     # jumps into a window that shows nobody knows what
    chosen: dict = field(default_factory=dict)    # window -> the banks the program chooses for it


class _Values:
    """The registers' values along a straight piece of code, as far as they are fixed numbers."""

    def __init__(self):
        self.r, self.addresses, self.pushed = {}, [], []

    def pair(self, name):
        hi, lo = self.r.get(name[0]), self.r.get(name[1])
        return None if hi is None or lo is None else hi << 8 | lo

    def step(self, insn, n, nn):
        """n, nn: the instruction's last byte and its last two."""
        op, r = insn.op, self.r
        x, y, z = op >> 6, op >> 3 & 7, op & 7
        if insn.prefix == "CB":
            if x == 1:  # BIT
                return
            r.pop(REGS[z], None)
        elif insn.prefix == "ED":
            if x == 1 and (z in (1, 6) or z == 3 and not y & 1 or op in (0x47, 0x4F)):
                return
            self.forget()
        elif insn.prefix:  # IX and IY aren't followed, but what is loaded from them is
            if x == 1 and y != 6 and REGS[y]:
                r.pop(REGS[y], None)
            elif x == 2:
                r.pop("a", None)
            elif op == 0xE3 or op == 0xE5 or op == 0xE1:
                self.pushed = []
        elif x == 0:
            if z == 1 and not y & 1 and y >> 1 < 3:
                r[PAIRS[y >> 1][0]], r[PAIRS[y >> 1][1]] = nn >> 8, nn & 0xFF
                self.addresses.append(nn)
            elif z == 1 and y & 1:
                r.pop("h", None), r.pop("l", None)
            elif z == 2:
                if op == 0x2A:
                    r.pop("h", None), r.pop("l", None)
                elif y & 1:
                    r.pop("a", None)
            elif z == 3 and y >> 1 < 3:
                p = PAIRS[y >> 1]
                v = self.pair(p)
                if v is None:
                    r.pop(p[0], None), r.pop(p[1], None)
                else:
                    v = v + (-1 if y & 1 else 1) & 0xFFFF
                    r[p[0]], r[p[1]] = v >> 8, v & 0xFF
            elif z in (4, 5) and y != 6:
                if REGS[y] in r:
                    r[REGS[y]] = r[REGS[y]] + (1 if z == 4 else -1) & 0xFF
            elif z == 6 and y != 6:
                r[REGS[y]] = n
            elif z == 7 and y < 6:
                r.pop("a", None)
            elif z == 0 and y in (1, 2):  # EX AF,AF'; DJNZ
                r.pop("a" if y == 1 else "b", None)
        elif x == 1:
            if y != 6:
                if z != 6 and REGS[z] in r:
                    r[REGS[y]] = r[REGS[z]]
                else:
                    r.pop(REGS[y], None)
        elif x == 2 and y != 7 or x == 3 and z == 6 and y != 7:
            if op == 0xAF or op == 0x97:  # XOR A, SUB A
                r["a"] = 0
            else:
                r.pop("a", None)
        elif x == 3:
            if z == 5 and not y & 1:
                self.pushed.append(self.pair(PAIRS[y >> 1]) if y >> 1 < 3 else None)
            elif z == 1 and not y & 1:
                v = self.pushed.pop() if self.pushed else None
                for half, name in enumerate(PAIRS[y >> 1] if y >> 1 < 3 else ("a",)):
                    if v is None or y >> 1 == 3:
                        r.pop(name, None)
                    else:
                        r[name] = v >> 8 if half == 0 else v & 0xFF
            elif op == 0xEB:
                de, hl = (r.pop("d", None), r.pop("e", None)), (r.pop("h", None), r.pop("l", None))
                for names, values in (("de", hl), ("hl", de)):
                    for name, v in zip(names, values):
                        if v is not None:
                            r[name] = v
            elif op in (0xD9, 0xE3):  # EXX; EX (SP),HL
                self.forget()
            elif op == 0xDB:
                r.pop("a", None)

    def forget(self):
        self.r, self.pushed = {}, []


def _find(cart, entries, tried):
    code, todo, data = Code(), [], cart.bytes

    def reader(shift, addr, shown):
        """address -> byte, as long as the bytes there lie in the file as they do around `addr`."""
        window = cart.window(addr)

        def read(a):
            if cart.window(a) is None or not 0 <= a + shift < len(data):
                return None
            return data[a + shift] if cart.window(a) == window or cart.place(shown, a) == a + shift else None
        return read

    def arrive(place, addr, shown):
        shift = place - addr
        if (shift, addr) not in code.leaders:
            code.leaders.add((shift, addr))
            todo.append((shift, addr, shown))

    def shows(shown, to):
        """The ways the windows can be when `to` is reached: an empty list when nobody knows, or it isn't in the file."""
        k = cart.window(to)
        if k is None:
            return []
        if cart.place(shown, to) is not None:
            return [shown]
        found = tried.get(k, ())
        return [shown[:k] + (b,) + shown[k + 1:] for b in sorted(found)] if len(found) <= MAX_TRIED else []

    def go(shown, to, at):
        there = shows(shown, to)
        if not there and cart.window(to) is not None:
            code.unknown.add(at)
        for s in there:
            arrive(cart.place(s, to), to, s)
        return bool(there)

    def begins(shown, to):
        return any(data[cart.place(s, to)] not in (0x00, 0xFF) for s in shows(shown, to))

    def table(shown, at):
        """What a table at `at` leads to: a row of JP instructions, or of addresses."""
        place = cart.place(shown, at)
        if place is None:
            return []
        if data[place] == 0xC3:
            found = []
            while len(found) < MAX_TABLE and place + 3 * len(found) < len(data) and data[place + 3 * len(found)] == 0xC3:
                found.append(at + 3 * len(found) & 0xFFFF)
            return found
        found, first = [], 0x10000
        for k in range(MAX_TABLE):
            if place + 2 * k + 1 >= len(data) or at + 2 * k >= first:
                break
            to = data[place + 2 * k] | data[place + 2 * k + 1] << 8
            if not begins(shown, to):
                break
            found.append(to)
            if to > at:
                first = min(first, to)
        return found if len(found) > 1 else []

    waiting = list(reversed(entries))  # one after the other: the first ones know most about the windows
    while todo or waiting:
        if not todo:
            addr, shown = waiting.pop()
            place = cart.place(shown, addr)
            if place is not None:
                arrive(place, addr, shown)
            continue
        shift, addr, shown = todo.pop()
        known = _Values()
        while (shift, addr) not in code.insns:
            read = reader(shift, addr, shown)
            insn = decode(read, addr) if cart.window(addr) is not None else None
            if insn is None or addr + insn.length > 0x10000:
                break
            code.insns[shift, addr] = (insn, insn.length)
            behind = addr + insn.length
            n = read(behind - 1)
            nn = n << 8 | read(behind - 2) if insn.length > 2 else 0
            to = known_target(read, addr, insn)
            if to is not None:
                go(shown, to, (shift, addr))
            if insn.flow in ("call", "call?", "rst"):
                bank, there = known.r.get("e"), known.pair("hl")
                k = cart.window(there) if there is not None else None
                if insn.flow == "call" and bank is not None and k is not None and cart.windows[k].fixed < 0 and \
                        bank * (cart.windows[k].end - cart.windows[k].first) < cart.used:
                    s = shown[:k] + (bank,) + shown[k + 1:]
                    if begins(s, there):
                        arrive(cart.place(s, there), there, s)
            if insn.flow == "computed":
                targets = []
                if not insn.prefix and known.pair("hl") is not None:
                    targets = [known.pair("hl")]
                elif known.addresses:
                    targets = table(shown, known.addresses[-1])
                if not any([go(shown, t, (shift, addr)) for t in targets]):
                    code.computed.append((shift, addr))
            if insn.flow == "ret" and insn.op == 0xC9 and known.pushed and known.pushed[-1] is not None:
                go(shown, known.pushed[-1], (shift, addr))
            if insn.flow in ("call", "rst", "halt"):
                go(shown, behind & 0xFFFF, (shift, addr))  # it comes back here
            if insn.flow in ("jump", "call", "rst", "ret", "computed", "halt"):
                break
            # does it choose a bank?
            at, value = None, None
            if not insn.prefix:
                if insn.op == 0x32:
                    at, value = nn, known.r.get("a")
                elif insn.op in (0x02, 0x12):
                    at, value = known.pair("bc" if insn.op == 0x02 else "de"), known.r.get("a")
                elif insn.op == 0x36:
                    at, value = known.pair("hl"), n
                elif insn.op >> 3 == 0x0E and insn.op != 0x76:
                    at, value = known.pair("hl"), known.r.get(REGS[insn.op & 7])
            k = cart.registers.get(at)
            if k is not None:
                shown = shown[:k] + (value,) + shown[k + 1:]
                if value is not None:
                    code.chosen.setdefault(k, set()).add(value)
            if insn.flow == "call?":
                known = _Values()
            else:
                known.step(insn, n, nn)
            addr = behind
            if cart.window(addr) is not None and cart.place(shown, addr) != addr + shift:  # another bank begins, or was chosen here
                go(shown, addr, (shift, addr))
                break
    return code


def find_code(cart, entries) -> Code:
    """entries: (address, the bank in each window or None)."""
    tried = {}
    for _ in range(6):  # each round knows of the banks the one before saw being chosen
        code = _find(cart, entries, tried)
        if code.chosen == tried:
            break
        tried = {k: tried.get(k, set()) | code.chosen.get(k, set()) for k in {*tried, *code.chosen}}
    return code
