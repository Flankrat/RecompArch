# SPDX-License-Identifier: GPL-3.0-or-later
"""What every 6502 instruction does, once, as C: emit(insn, ctx).

As for the 68000 and the Z80 (tools/m68k, tools/z80) the same text makes the interpreter and
the recompiled code. The 6502 has no idle cycles: in every one it reads or writes, also when it has
no use for the result, and consoles notice those accesses too (a read of a picture chip's
register changes the chip). So an instruction is a list of accesses, in the chip's order.

Whether an interrupt follows is decided in an instruction's last cycle, by what the interrupt
lines were just before it; that is what last=True means. Instructions that change the "no interrupts"
flag change it afterwards, which is why CLI, SEI and PLP work one instruction late.

The opcode itself has been read before emit()'s text runs.
"""

from m6502.isa import CHANGES, READS, WRITES

BRANCHES = {"BPL": "!(c->n & 0x80)", "BMI": "c->n & 0x80", "BVC": "!c->v", "BVS": "c->v", "BCC": "!c->c", "BCS": "c->c",
            "BNE": "c->z", "BEQ": "!c->z"}  # z holds a result: the flag is set where it is 0
REGISTER = {"A": "c->a", "X": "c->x", "Y": "c->y"}


class Ctx:
    """Collects the C lines of one instruction. A user says how program bytes and the ways out look."""

    def __init__(self, insn):
        self.insn, self.lines, self.temps = insn, [], 0

    # ---- what a user must provide ----
    def imm(self, last=False):     # reads the next program byte: a number, or C text
        raise NotImplementedError

    def next_pc(self):             # the address behind the program bytes used so far, as C
        raise NotImplementedError

    def jump(self, to):            # go on at `to` (C text or a number), and leave
        raise NotImplementedError

    def stop(self, at):            # leave at `at`, even if the code goes on there
        self.out("c->pc = (uint16_t)%s;" % at)
        self.out("return;")

    def call_target(self, lo):     # JSR's last cycle: the upper byte of its address; and leave
        raise NotImplementedError

    # ---- helpers ----
    def out(self, text):
        self.lines.append(text)

    def temp(self, expr, name="t"):
        self.temps += 1
        v = "%s%d" % (name, self.temps)
        self.out("uint32_t %s = %s;" % (v, expr))
        return v

    def poll(self):
        self.out("m6502_poll(c);")

    def rd(self, addr, name="v", last=False):
        v = self.temp("m6502_rd(c, %s)" % addr, name)
        if last:
            self.poll()
        return v

    def look(self, addr, last=False):
        """A read whose result the chip doesn't use."""
        self.out("(void)m6502_rd(c, %s);" % addr)
        if last:
            self.poll()

    def wr(self, addr, v, last=False):
        self.out("m6502_wr(c, %s, %s);" % (addr, v))
        if last:
            self.poll()

    def imm16(self, last=False):
        lo = self.imm()
        hi = self.imm(last)
        if isinstance(lo, int):
            return hi << 8 | lo
        return self.temp("%s | %s << 8" % (lo, hi), "nn")

    def pull(self, name="v", last=False):
        self.out("c->s++;")
        return self.rd("0x100u | c->s", name, last)


def _indexed(c, base, index, always):
    """Address base + index register. The chip adds the lower halves first and reads there; where
    that was right already and the instruction only reads, this read is the instruction's own.
    Returns the address and base's upper byte plus 1 (which some opcodes mix into their value)."""
    ea = c.temp("%s + %s" % (base, index), "ea")
    crossed = "((%s ^ %s) & 0x100u)" % (ea, base)
    if always:
        c.look("%s - %s" % (ea, crossed))
    else:
        c.out("if (%s)" % crossed)
        c.look("%s - 0x100u" % ea)
    return ea


def _address(c, mode, always):
    """The address an instruction works on. always: it writes, so the first read of an indexed
    mode always happens."""
    if mode == "zp":
        return c.imm()
    if mode in ("zpx", "zpy"):
        b = c.imm()
        c.look(b)
        return c.temp("(%s + c->%s) & 0xFFu" % (b, mode[2]), "ea")
    if mode == "abs":
        return c.imm16()
    if mode in ("absx", "absy"):
        return _indexed(c, c.imm16(), "c->" + mode[3], always)
    b = c.imm()
    if mode == "(zpx)":
        c.look(b)
        b = c.temp("(%s + c->x) & 0xFFu" % b, "p")
    lo = c.rd(b, "lo")
    hi = c.rd("(%s + 1u) & 0xFFu" % b, "hi")
    base = c.temp("%s | %s << 8" % (lo, hi), "nn")
    return base if mode == "(zpx)" else _indexed(c, base, "c->y", always)


def _read(c, name, v):
    """An instruction that reads a value and works on registers."""
    text = {
        "LDA": "m6502_nz(c, c->a = (uint8_t)%s);", "LDX": "m6502_nz(c, c->x = (uint8_t)%s);",
        "LDY": "m6502_nz(c, c->y = (uint8_t)%s);", "LAX": "m6502_nz(c, c->a = c->x = (uint8_t)%s);",
        "ORA": "m6502_nz(c, c->a |= (uint8_t)%s);", "AND": "m6502_nz(c, c->a &= (uint8_t)%s);",
        "EOR": "m6502_nz(c, c->a ^= (uint8_t)%s);", "ADC": "m6502_adc(c, %s);", "SBC": "m6502_adc(c, %s ^ 0xFFu);",
        "CMP": "m6502_cmp(c, c->a, %s);", "CPX": "m6502_cmp(c, c->x, %s);", "CPY": "m6502_cmp(c, c->y, %s);",
        "BIT": "m6502_bit(c, %s);", "NOP": "(void)%s;", "LAS": "m6502_nz(c, c->a = c->x = c->s = (uint8_t)(c->s & %s));",
        "ANC": "m6502_anc(c, %s);", "ALR": "c->a = (uint8_t)m6502_lsr(c, c->a & %s);", "ARR": "m6502_arr(c, %s);",
        "SBX": "m6502_sbx(c, %s);",
        # What these two really give depends on the chip's temperature; EE is what most give, and
        # what the published tests expect.
        "ANE": "m6502_nz(c, c->a = (uint8_t)((c->a | 0xEEu) & c->x & %s));",
        "LXA": "m6502_nz(c, c->a = c->x = (uint8_t)((c->a | 0xEEu) & %s));",
    }[name]
    c.out(text % (v if isinstance(v, str) else "0x%02Xu" % v))


def _change(c, name, v):
    """An instruction that puts a changed value back: the new value as C, its flags set."""
    first = {"ASL": "asl", "SLO": "asl", "ROL": "rol", "RLA": "rol", "LSR": "lsr", "SRE": "lsr", "ROR": "ror", "RRA": "ror"}
    if name in first:
        return c.temp("m6502_%s(c, %s)" % (first[name], v), "r")
    r = c.temp("(%s %s 1u) & 0xFFu" % (v, "+" if name in ("INC", "ISC") else "-"), "r")
    if name in ("INC", "DEC"):
        c.out("m6502_nz(c, %s);" % r)
    return r


def _after_change(c, name, r):
    """What the undocumented ones then do with A."""
    follow = {"SLO": "ORA", "RLA": "AND", "SRE": "EOR", "RRA": "ADC", "DCP": "CMP", "ISC": "SBC"}.get(name)
    if follow:
        _read(c, follow, r)


def _store_with_high(c, name, mode):
    """SHA, SHX, SHY, TAS: the value stored is ANDed with the address's upper byte plus 1, and
    where adding the index carried, that value also becomes the upper byte of the address. If the
    console stopped the processor just before the first, useless read (a sound sample is fetched),
    the value isn't ANDed: found by the NESdev community (forums.nesdev.org, viewtopic.php?p=297765); the
    rule as in MesenCE, Core/NES/NesCpu.h, SyaSxaAxa (b21adf2)."""
    if mode == "(zp)y":
        b = c.imm()
        lo = c.rd(b, "lo")
        hi = c.rd("(%s + 1u) & 0xFFu" % b, "hi")
        base = c.temp("%s | %s << 8" % (lo, hi), "nn")
    else:
        base = c.imm16()
    c.out("const uint64_t began = c->cycles;")
    ea = _indexed(c, base, "c->x" if mode == "absx" else "c->y", True)
    c.out("const int stopped = c->cycles - began > 1;")
    if name == "TAS":
        c.out("c->s = c->a & c->x;")
    reg = {"SHA": "c->a & c->x", "SHX": "c->x", "SHY": "c->y", "TAS": "c->s"}[name]
    v = c.temp("%s & ((%s >> 8) + 1u) & 0xFFu" % (reg, base))
    c.wr("((%s ^ %s) & 0x100u) ? (%s << 8 | (%s & 0xFFu)) : %s" % (ea, base, v, ea, ea),
         "stopped ? (uint32_t)(%s) : %s" % (reg, v), last=True)


_SIMPLE = {
    "TAX": "m6502_nz(c, c->x = c->a);", "TAY": "m6502_nz(c, c->y = c->a);", "TXA": "m6502_nz(c, c->a = c->x);",
    "TYA": "m6502_nz(c, c->a = c->y);", "TSX": "m6502_nz(c, c->x = c->s);", "TXS": "c->s = c->x;",
    "INX": "m6502_nz(c, ++c->x);", "INY": "m6502_nz(c, ++c->y);", "DEX": "m6502_nz(c, --c->x);",
    "DEY": "m6502_nz(c, --c->y);", "CLC": "c->c = 0;", "SEC": "c->c = 1;", "CLI": "c->i = 0;", "SEI": "c->i = 1;",
    "CLD": "c->d = 0;", "SED": "c->d = 1;", "CLV": "c->v = 0;", "NOP": ";",
}


def _branch(c, condition):
    """Asks for interrupts before its second cycle and, if it leads to another page, before its fourth,
    but not before its third: one that comes during the second cycle of a taken branch waits until the
    next instruction has run. An NMI waits like an IRQ:
      - NESdev wiki, "CPU interrupts": the two moments, for interrupts of both kinds;
      - NESdev wiki, Visual6502's "6502 Interrupt Recognition Stages and Tolerances": the same stage for
        NMI and IRQ in branches;
      - forums.atariage.com, topic 168550: seen with a logic analyser on an Atari 800XL, which has a relative
        of the NES's chip. No measurement on a NES is known to me.
    MesenCE (NesCpu.h, BranchRelative; b21adf2) lets an NMI in before the third cycle. M6502_BRANCH_POLL does
    the same if M6502_NMI_LIKE_MESENCE is defined: for comparing with it, not for playing."""
    d = c.imm(last=True)
    behind = c.next_pc()
    if isinstance(d, int):
        at = int(behind, 0)
        to = (at + d - (0x100 if d & 0x80 else 0)) & 0xFFFF
        c.out("if (%s) {" % condition)
        c.look(behind)
        c.out("M6502_BRANCH_POLL(c);")
        if (to ^ at) & 0xFF00:
            c.look("0x%Xu" % (at & 0xFF00 | to & 0xFF))
            c.out("m6502_poll_again(c);")
    else:
        c.out("if (%s) {" % condition)
        c.look(behind)
        c.out("M6502_BRANCH_POLL(c);")
        to = c.temp("(%s + (uint32_t)(int32_t)(int8_t)%s) & 0xFFFFu" % (behind, d), "to")
        c.out("if ((%s ^ %s) & 0xFF00u) {" % (to, behind))
        c.look("(%s & 0xFF00u) | (%s & 0xFFu)" % (behind, to))
        c.out("m6502_poll_again(c); }")
    c.jump(to)
    c.out("}")


def emit(insn, c):
    """Writes what `insn` does into c.lines."""
    name, mode = insn.name, insn.mode
    if mode == "rel":
        _branch(c, BRANCHES[name])
    elif name == "JMP":
        nn = c.imm16(last=mode == "abs")
        if mode == "(abs)":  # the pointer's second byte comes from the same page
            lo = c.rd(nn, "lo")
            after = nn & 0xFF00 | nn + 1 & 0xFF if isinstance(nn, int) else "(%s & 0xFF00u) | ((%s + 1u) & 0xFFu)" % (nn, nn)
            hi = c.rd(after, "hi", last=True)
            nn = c.temp("%s | %s << 8" % (lo, hi), "to")
        c.jump(nn)
    elif name == "JSR":
        lo = c.imm()
        c.look("0x100u | c->s")
        c.out("m6502_push16(c, %s);" % c.next_pc())  # its own last byte's address
        c.call_target(lo)
    elif name == "BRK":
        c.out("(void)%s;" % c.imm())
        c.out("m6502_enter(c, %s, 0x30u);" % c.next_pc())
        c.out("return;")
    elif name in ("SHA", "SHX", "SHY", "TAS"):
        _store_with_high(c, name, mode)
    elif mode == "#":
        _read(c, name, c.imm(last=True))
    elif name in WRITES:
        reg = "c->a & c->x" if name == "SAX" else REGISTER[name[2]]
        c.wr(_address(c, mode, True), reg, last=True)
    elif name in CHANGES and mode != "a":
        ea = _address(c, mode, True)
        v = c.rd(ea)
        c.wr(ea, v)  # it puts the old value back first
        r = _change(c, name, v)
        c.wr(ea, r, last=True)
        _after_change(c, name, r)
    elif name in READS and mode:
        _read(c, name, c.rd(_address(c, mode, False), last=True))
    else:  # one byte: the chip reads the next one all the same
        behind = c.next_pc()
        if name in ("PHA", "PHP"):
            c.look(behind)
            c.out("m6502_push(c, %s);" % ("c->a" if name == "PHA" else "m6502_p(c) | 0x30u"))
            c.poll()
        elif name in ("PLA", "PLP"):
            c.look(behind)
            c.look("0x100u | c->s")
            v = c.pull(last=True)
            c.out("m6502_nz(c, c->a = (uint8_t)%s);" % v if name == "PLA" else "m6502_set_p(c, %s);" % v)
        elif name in ("RTS", "RTI"):
            c.look(behind)
            c.look("0x100u | c->s")
            if name == "RTI":
                c.out("m6502_set_p(c, %s);" % c.pull("p"))
            lo = c.pull("lo")
            hi = c.pull("hi", last=name == "RTI")
            to = c.temp("%s | %s << 8" % (lo, hi), "to")
            if name == "RTS":
                c.look(to, last=True)
                to = "(%s + 1u)" % to
            c.jump(to)
        elif name == "JAM":
            c.out("m6502_jam(c, %s);" % behind)
            c.stop(behind)
        else:
            c.look(behind, last=True)
            if mode == "a":
                c.out("c->a = (uint8_t)%s;" % _change(c, name, "c->a"))
            else:
                c.out(_SIMPLE[name])
