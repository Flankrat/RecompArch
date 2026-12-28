# SPDX-License-Identifier: GPL-3.0-or-later
"""What every HuC6280 instruction does, once, as C: emit(insn, ctx).

As for the 6502 (tools/m6502) the same text makes the interpreter and the recompiled code. An instruction is a list
of cycles: reads, writes, and cycles in which the chip leaves the bus alone ("idle"). The console moves its other chips on
in each of them, so their number and order are part of what an instruction does. They follow MesenCE b21adf2
(Core/PCE/PceCpu.cpp and PceCpu.Instructions.cpp; Copyright (C) 2014-2026 Sour, 2026 contributors), rewritten for RecompArch.

The chip asks for interrupts in every cycle; the last cycle's answer counts. Instructions that change the "no
interrupts" flag change it behind their last cycle, which is why CLI, SEI and PLP work one instruction late.

The T flag (SET) makes the next ADC, AND, EOR or ORA work on the zero page's byte at X instead of on A. Every instruction
clears it.

The opcode itself has been read before emit()'s text runs.
"""

BRANCHES = {"BPL": "!(c->n & 0x80)", "BMI": "c->n & 0x80", "BVC": "!c->v", "BVS": "c->v", "BCC": "!c->c", "BCS": "c->c",
            "BNE": "c->z", "BEQ": "!c->z"}  # z holds a result: the flag is set where it is 0
REGISTER = {"A": "c->a", "X": "c->x", "Y": "c->y", "Z": "0u"}
ZERO, STACK = "0x2000u", "0x2100u"  # where this chip has them
WITH_T = ("ADC", "AND", "EOR", "ORA")
CHANGES = ("ASL", "LSR", "ROL", "ROR", "INC", "DEC")  # read, then write
# block copies: source's step, whether it turns back every second time, the same for the target
COPIES = {"TII": (1, 0, 1, 0), "TDD": (-1, 0, -1, 0), "TIN": (1, 0, 0, 0), "TIA": (1, 0, 1, 1), "TAI": (1, 1, 1, 0)}


class Ctx:
    """Collects the C lines of one instruction. A user says how program bytes and the ways out look."""

    def __init__(self, insn):
        self.insn, self.lines, self.temps = insn, [], 0

    # ---- what a user must provide ----
    def imm(self):                 # reads the next program byte: a number, or C text
        raise NotImplementedError

    def look(self):                # reads the next program byte for nothing, without going on
        raise NotImplementedError

    def next_pc(self):             # the address behind the program bytes used so far, as C
        raise NotImplementedError

    def jump(self, to):            # go on at `to` (C text or a number), and leave
        raise NotImplementedError

    def stop(self, at):            # leave at `at`, even if the code goes on there
        self.out("c->pc = (uint16_t)%s;" % at)
        self.out("return;")

    # ---- helpers ----
    def out(self, text):
        self.lines.append(text)

    def temp(self, expr, name="t"):
        self.temps += 1
        v = "%s%d" % (name, self.temps)
        self.out("uint32_t %s = %s;" % (v, expr))
        return v

    def idle(self, cycles=1):
        self.out("huc6280_idle(c, %d);" % cycles)

    def rd(self, addr, name="v"):
        return self.temp("huc6280_rd(c, %s)" % addr, name)

    def wr(self, addr, v):
        self.out("huc6280_wr(c, %s, %s);" % (addr, v))

    def imm16(self):
        lo, hi = self.imm(), self.imm()
        if isinstance(lo, int):
            return hi << 8 | lo
        return self.temp("%s | %s << 8" % (lo, hi), "nn")

    def pull(self, name="v"):
        self.out("c->s++;")
        return self.rd(STACK + " | c->s", name)


def _text(v):
    return v if isinstance(v, str) else "0x%Xu" % v


def _zero(c, index=None):
    """The address of a zero page byte, wrapped around within the page."""
    b = c.imm()
    if index:
        return c.temp("%s | ((%s + c->%s) & 0xFFu)" % (ZERO, _text(b), index), "ea")
    return 0x2000 | b if isinstance(b, int) else c.temp("%s | %s" % (ZERO, b), "ea")


def _address(c, mode):
    """The address an instruction works on, with the cycles it takes to find it."""
    if mode in ("zp", "zpx", "zpy"):
        ea = _zero(c, mode[2:])
        c.idle()
        return _text(ea)
    if mode in ("abs", "absx", "absy"):
        ea = c.imm16()
        c.idle()
        return _text(ea) if mode == "abs" else c.temp("(%s + c->%s) & 0xFFFFu" % (_text(ea), mode[3]), "ea")
    p = _text(_zero(c, "x" if mode == "(zpx)" else None))  # (zp), (zpx), (zp)y
    c.idle()
    lo = c.rd(p, "lo")
    hi = c.rd("%s | ((%s + 1u) & 0xFFu)" % (ZERO, p), "hi")
    c.idle()
    ea = "%s | %s << 8" % (lo, hi)
    return c.temp("((%s) + c->y) & 0xFFFFu" % ea if mode == "(zp)y" else ea, "ea")


def _read(c, name, v):
    """An instruction that reads a value and works on registers."""
    v = _text(v)
    if name in WITH_T:
        logic = {"AND": "&", "EOR": "^", "ORA": "|"}.get(name)
        c.out("if (t) {")
        s = c.rd(ZERO + " | c->x", "s")
        c.idle()
        if logic:
            r = c.temp("%s %s %s" % (s, logic, v), "r")
            c.out("huc6280_nz(c, %s);" % r)
        else:
            c.out("if (c->d) huc6280_idle(c, 1);")
            r = c.temp("huc6280_adc(c, %s, %s)" % (s, v), "r")
        c.wr(ZERO + " | c->x", r)
        c.out("} else {")
        if logic:
            c.out("huc6280_nz(c, c->a %s= (uint8_t)%s);" % (logic, v))
        else:
            c.out("if (c->d) {")
            c.look()
            c.out("}")
            c.out("c->a = (uint8_t)huc6280_adc(c, c->a, %s);" % v)
        c.out("}")
    elif name == "SBC":  # T doesn't change where it works, but what its extra cycle for decimal numbers is
        c.out("if (c->d) {")
        c.out("if (t) huc6280_idle(c, 1); else {")
        c.look()
        c.out("} }")
        c.out("huc6280_sbc(c, %s);" % v)
    else:
        c.out({"LDA": "huc6280_nz(c, c->a = (uint8_t)%s);", "LDX": "huc6280_nz(c, c->x = (uint8_t)%s);",
               "LDY": "huc6280_nz(c, c->y = (uint8_t)%s);", "CMP": "huc6280_cmp(c, c->a, %s);", "CPX": "huc6280_cmp(c, c->x, %s);",
               "CPY": "huc6280_cmp(c, c->y, %s);", "BIT": "huc6280_test(c, %s, c->a);"}[name] % v)


def _change(c, name, v):
    """An instruction that puts a changed value back: the new value as C, its flags set."""
    if name in ("INC", "DEC"):
        r = c.temp("(%s %s 1u) & 0xFFu" % (v, "+" if name == "INC" else "-"), "r")
        c.out("huc6280_nz(c, %s);" % r)
        return r
    return c.temp("huc6280_%s(c, %s)" % (name.lower(), v), "r")


_SIMPLE = {
    "TAX": "huc6280_nz(c, c->x = c->a);", "TAY": "huc6280_nz(c, c->y = c->a);", "TXA": "huc6280_nz(c, c->a = c->x);",
    "TYA": "huc6280_nz(c, c->a = c->y);", "TSX": "huc6280_nz(c, c->x = c->s);", "TXS": "c->s = c->x;",
    "INX": "huc6280_nz(c, ++c->x);", "INY": "huc6280_nz(c, ++c->y);", "DEX": "huc6280_nz(c, --c->x);",
    "DEY": "huc6280_nz(c, --c->y);", "CLC": "c->c = 0;", "SEC": "c->c = 1;", "CLI": "c->i = 0;", "SEI": "c->i = 1;",
    "CLD": "c->d = 0;", "SED": "c->d = 1;", "CLV": "c->v = 0;", "SET": "c->t = 1;", "NOP": ";", "nop": ";",
    "CLA": "c->a = 0;", "CLX": "c->x = 0;", "CLY": "c->y = 0;",
}
_SWAPS = {"SXY": ("x", "y"), "SAX": ("a", "x"), "SAY": ("a", "y")}


def _relative(c, d):
    """Where a branch with this distance leads, once all of the instruction has been read."""
    behind = c.next_pc()
    if isinstance(d, int):
        return int(behind, 0) + d - (0x100 if d & 0x80 else 0) & 0xFFFF
    return c.temp("(%s + (uint32_t)(int32_t)(int8_t)%s) & 0xFFFFu" % (behind, d), "to")


def _pushed(c, back):
    """The address behind the instruction so far minus `back`, as a call pushes it."""
    at = c.next_pc()
    if at.startswith("0x"):
        return "0x%Xu" % (int(at, 0) - back & 0xFFFF)
    return "%s - %du" % (at, back) if back else at


def emit(insn, c):
    """Writes what `insn` does into c.lines."""
    name, mode = insn.name, insn.mode
    if name in WITH_T or name == "SBC":
        c.out("const uint32_t t = c->t;")
    c.out("c->t = 0;")
    if name in COPIES:
        c.look()
        c.idle()
        for r in "yax":
            c.out("huc6280_push(c, c->%s);" % r)
        source, target, length = [_text(c.imm16()) for _ in range(3)]
        c.out("huc6280_copy(c, %s, %s, %s, %d, %d, %d, %d);" % ((source, target, length) + COPIES[name]))
    elif name in ("BBR", "BBS"):
        zero = _text(_zero(c))
        c.idle()
        d = c.imm()
        c.idle()
        v = c.rd(zero)
        c.out("if (%s(%s & 0x%02Xu)) {" % ("!" if name == "BBR" else "", v, 1 << insn.bit))
        c.idle(2)
        c.jump(_relative(c, d))
        c.out("}")
    elif name in BRANCHES:
        d = c.imm()
        c.out("if (%s) {" % BRANCHES[name])
        c.look()
        c.idle()
        c.jump(_relative(c, d))
        c.out("}")
    elif name == "BRA":
        d = c.imm()
        c.idle(2)
        c.jump(_relative(c, d))
    elif name == "BSR":
        d = c.imm()
        c.idle()
        c.out("huc6280_push16(c, %s);" % _pushed(c, 1))
        c.idle(3)
        c.jump(_relative(c, d))
    elif name == "JSR":
        lo = c.imm()
        c.idle()
        c.out("huc6280_push16(c, %s);" % _pushed(c, 0))  # its own last byte's address
        hi = c.imm()
        c.idle()
        c.jump(hi << 8 | lo if isinstance(lo, int) else c.temp("%s | %s << 8" % (lo, hi), "to"))
    elif name == "JMP":
        nn = c.imm16()
        if mode != "abs":
            if mode == "(absx)":
                nn = c.temp("(%s + c->x) & 0xFFFFu" % _text(nn), "p")
        c.idle()
        if mode != "abs":
            lo = c.rd(_text(nn), "lo")
            hi = c.rd("(%s + 1u) & 0xFFFFu" % _text(nn), "hi")
            c.idle()
            nn = c.temp("%s | %s << 8" % (lo, hi), "to")
        c.jump(nn)
    elif name == "BRK":
        c.out("(void)%s;" % _text(c.imm()))
        c.out("huc6280_enter(c, %s, 0x10u, HUC6280_VECTOR_IRQ2);" % c.next_pc())
        c.out("return;")
    elif name in ("RTS", "RTI"):
        c.look()
        c.idle()
        if name == "RTI":
            c.out("huc6280_set_p(c, %s);" % c.pull("p"))
        lo = c.pull("lo")
        hi = c.pull("hi")
        c.idle(2 if name == "RTS" else 1)
        to = c.temp("%s | %s << 8" % (lo, hi), "to")
        c.jump("(%s + 1u)" % to if name == "RTS" else to)
    elif name == "TST":
        mask = _text(c.imm())
        ea = _address(c, mode[1:])
        c.idle()
        v = c.rd(ea)
        c.idle()
        c.out("huc6280_test(c, %s, %s);" % (v, mask))
    elif name in ("TSB", "TRB"):
        ea = _address(c, mode)
        v = c.rd(ea)
        r = c.temp("%s %s" % (v, "| c->a" if name == "TSB" else "& ~(uint32_t)c->a"), "r")
        c.out("huc6280_test(c, %s, 0xFFu);" % v)
        c.out("c->z = (uint8_t)%s;" % r)
        c.idle()
        c.wr(ea, r)
    elif name in ("RMB", "SMB"):
        ea = _address(c, mode)
        v = c.rd(ea)
        c.idle(2)
        c.wr(ea, "%s | 0x%02Xu" % (v, 1 << insn.bit) if name == "SMB" else "%s & 0x%02Xu" % (v, 0xFF ^ 1 << insn.bit))
    elif name in ("ST0", "ST1", "ST2"):
        v = _text(c.imm())
        c.idle()
        c.out("huc6280_vdc(c, %du, %s);" % ({"ST0": 0, "ST1": 2, "ST2": 3}[name], v))
    elif name == "TMA":
        which = _text(c.imm())
        c.idle(2)
        c.out("c->a = (uint8_t)HUC6280_TMA(c, %s);" % which)
    elif name == "TAM":
        which = _text(c.imm())
        c.idle(3)
        c.out("HUC6280_TAM(c, %s, c->a);" % which)
    elif mode == "#":
        _read(c, name, c.imm())
    elif name in ("STA", "STX", "STY", "STZ"):
        ea = _address(c, mode)
        c.wr(ea, REGISTER[name[2]])
    elif name in CHANGES and mode != "a":
        ea = _address(c, mode)
        v = c.rd(ea)
        c.idle()
        c.wr(ea, _change(c, name, v))
    elif mode not in ("", "a"):
        _read(c, name, c.rd(_address(c, mode)))
    else:  # one byte: the chip reads the next one all the same
        c.look()
        if mode == "a":
            c.out("c->a = (uint8_t)%s;" % _change(c, name, "c->a"))
        elif name in ("CSL", "CSH"):  # the last cycle has the new speed
            c.out("HUC6280_SPEED(c, %d);" % (name == "CSH"))
            c.idle()
        elif name in ("PHA", "PHX", "PHY", "PHP"):
            c.out("huc6280_push(c, %s);" % ("huc6280_p(c) | 0x10u" if name == "PHP" else REGISTER[name[2]]))
        elif name in ("PLA", "PLX", "PLY", "PLP"):
            c.idle()
            v = c.pull()
            c.out("huc6280_set_p(c, %s);" % v if name == "PLP" else "huc6280_nz(c, %s = (uint8_t)%s);" % (REGISTER[name[2]], v))
        elif name in _SWAPS:
            a, b = _SWAPS[name]
            c.idle()
            c.out("{ const uint8_t was = c->%s; c->%s = c->%s; c->%s = was; }" % (a, a, b, b))
        else:
            c.out(_SIMPLE[name])
