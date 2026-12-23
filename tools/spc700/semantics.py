# SPDX-License-Identifier: GPL-3.0-or-later
"""What every SPC700 instruction does, once, as C: emit(insn, ctx).

The same text makes the interpreter (gen_interp.py) and recompiled code (emit_blocks.py). Each step is
one cycle: a read, a write or a pause, in the chip's order. Steps whose value nobody wants are written
too ("the byte behind", a read of the place about to be written): on a SNES some registers change when they are
read. The opcode byte has been read, and its cycle counted, before emit()'s text runs.
"""

from cpu8.text import Lines

from spc700.isa import ALU, SHIFT

FLAG = ("n", "v", "c", "z")                # what BPL BMI, BVC BVS, BCC BCS, BNE BEQ look at
REG = {"A": "a", "X": "x", "Y": "y", "SP": "sp"}


class Ctx(Lines):
    def __init__(self, insn):
        super().__init__()
        self.insn = insn

    # ---- what a user must provide ----
    def imm(self):                 # the next operand byte (1 cycle): a number, or the name of a C variable
        raise NotImplementedError

    def imm_late(self):            # the same behind a write, which may just have changed that byte
        return self.imm()

    def behind(self):              # the byte after what has been read so far: read, and thrown away
        raise NotImplementedError

    def next_pc(self):             # the address behind the instruction (all operands have been read), as C
        raise NotImplementedError

    def jump(self, to):            # go on at `to` (a number or C text), and leave
        raise NotImplementedError

    def relative(self, d):         # the target of a relative jump by byte `d`
        raise NotImplementedError

    def stop(self):
        raise NotImplementedError

    # ---- helpers ----
    def idle(self, n=1):
        self.out("spc700_idle(c, %d);" % n)

    def rd(self, addr, name="v"):
        return self.temp("spc700_rd(c, %s)" % addr, name)

    def rd_unused(self, addr):
        self.out("(void)spc700_rd(c, %s);" % addr)

    def wr(self, addr, v):
        self.out("spc700_wr(c, %s, %s);" % (addr, v))

    def word(self):
        lo, hi = self.imm(), self.imm()
        if isinstance(lo, int):
            return "0x%Xu" % (hi << 8 | lo)
        return self.temp("%s | %s << 8" % (lo, hi), "a")

    def direct(self, off):
        """An address in the direct page; it never leaves the page."""
        return self.temp("c->page | ((%s) & 0xFFu)" % off, "ea")

    def address(self, mode):
        """The address an operand names, after the cycles it takes to find it."""
        if mode == "(X)":
            self.behind()
            return self.direct("c->x")
        if mode in ("d", "d+X", "d+Y"):
            d = self.imm()
            if mode == "d":
                return self.direct(d)
            self.idle()
            return self.direct("%s + c->%s" % (d, mode[-1].lower()))
        if mode in ("!a", "!a+X", "!a+Y"):
            a = self.word()
            if mode == "!a":
                return a
            self.idle()
            return self.temp("(%s + c->%s) & 0xFFFFu" % (a, mode[-1].lower()), "ea")
        d = self.imm()
        store = self.insn.op == 0xD7       # the one place where the pause comes later
        if not store:
            self.idle()
        at = self.temp("%s%s" % (d, " + c->x" if mode == "[d+X]" else ""), "at")
        lo = self.rd("c->page | (%s & 0xFF)" % at)
        hi = self.rd("c->page | ((%s + 1) & 0xFF)" % at)
        if store:
            self.idle()
        ptr = "%s | %s << 8" % (lo, hi)
        return self.temp(ptr if mode == "[d+X]" else "((%s) + c->y) & 0xFFFFu" % ptr, "ea")

    def branch(self, cond, d):
        """A relative jump if `cond`; the byte `d` has been read."""
        self.out("if (%s) {" % cond)
        self.idle(2)
        self.jump(self.relative(d))
        self.out("}")


def _alu(c, op, args):
    into, mode = args.split(",", 1)
    fn = "spc700_" + op.lower()
    if into == "A":
        if mode == "#i":
            v = c.imm()
        else:
            v = c.rd(c.address(mode))
        c.out("%s%s(c, c->a, %s);" % ("" if op == "CMP" else "c->a = (uint8_t)", fn, v))
        return
    if into == "(X)":
        c.behind()
        y = c.rd(c.direct("c->y"))
        ea = c.direct("c->x")
    else:
        y = c.imm()
        if mode == "d":
            y = c.rd(c.direct(y))
        ea = c.direct(c.imm())
    x = c.rd(ea)
    if op == "CMP":
        c.idle()
        c.out("%s(c, %s, %s);" % (fn, x, y))
    else:
        c.wr(ea, "%s(c, %s, %s)" % (fn, x, y))


def _mov(c, args):
    to, frm = args.split(",", 1)
    if to == "SP":
        c.behind()
        c.out("c->sp = c->x;")
    elif to in REG and frm in REG:
        c.behind()
        c.out("c->%s = (uint8_t)spc700_nz(c, c->%s);" % (REG[to], REG[frm]))
    elif args == "A,(X)+":
        c.behind()
        v = c.rd(c.direct("c->x"))
        c.idle()
        c.out("c->a = (uint8_t)spc700_nz(c, %s);" % v)
        c.out("c->x++;")
    elif args == "(X)+,A":
        c.behind()
        c.idle()
        c.wr(c.direct("c->x"), "c->a")
        c.out("c->x++;")
    elif to in REG:
        v = c.imm() if frm == "#i" else c.rd(c.address(frm))
        c.out("c->%s = (uint8_t)spc700_nz(c, %s);" % (REG[to], v))
    elif frm == "d":  # MOV d,d is the one store that doesn't read its target first
        v = c.rd(c.direct(c.imm()))
        c.wr(c.direct(c.imm()), v)
    else:
        v = c.imm() if frm == "#i" else "c->" + REG[frm]
        ea = c.address(to)
        c.rd_unused(ea)
        c.wr(ea, v)


def _word(c, name, args):
    """MOVW, INCW, DECW, ADDW, SUBW, CMPW. The second byte's address stays in the page as well."""
    d = c.imm()
    lo_at, hi_at = c.direct(d), c.direct("%s + 1" % d)
    if args == "d,YA":
        c.rd_unused(lo_at)
        c.wr(lo_at, "c->a")
        c.wr(hi_at, "c->y")
        return
    if name in ("INCW", "DECW"):
        lo = c.temp("spc700_rd(c, %s) %s 1u" % (lo_at, "+" if name == "INCW" else "-"), "lo")
        c.wr(lo_at, lo)
        v = c.temp("(spc700_rd(c, %s) << 8) + %s" % (hi_at, lo))
        c.wr(hi_at, "%s >> 8" % v)
        c.out("spc700_nz16(c, %s);" % v)
        return
    lo = c.rd(lo_at)
    if name != "CMPW":
        c.idle()
    v = c.temp("%s | spc700_rd(c, %s) << 8" % (lo, hi_at), "w")
    if name != "MOVW":
        ya = c.temp("(uint32_t)c->y << 8 | c->a", "ya")
    if name == "CMPW":
        c.out("c->c = %s >= %s;" % (ya, v))
        c.out("spc700_nz16(c, %s - %s);" % (ya, v))
        return
    if name == "MOVW":
        c.out("spc700_nz16(c, %s);" % v)
    else:
        v = c.temp("spc700_%s(c, %s, %s)" % (name.lower(), ya, v), "r")
    c.out("c->a = (uint8_t)%s;" % v)
    c.out("c->y = (uint8_t)(%s >> 8);" % v)


def _carry_bit(c, name, args):
    """The instructions on one bit of memory; its number is in the operand's upper three bits."""
    w = c.word()
    bit = c.temp("%s >> 13" % w, "bit")
    ea = c.temp("%s & 0x1FFFu" % w, "ea")
    v = c.rd(ea)
    one = "(%s >> %s & 1u)" % (v, bit)
    if name == "NOT1":
        c.wr(ea, "%s ^ 1u << %s" % (v, bit))
    elif args == "m.b,C":
        c.idle()
        c.wr(ea, "(%s & ~(1u << %s)) | (uint32_t)c->c << %s" % (v, bit, bit))
    elif name == "MOV1":
        c.out("c->c = (uint8_t)%s;" % one)
    else:
        if name != "AND1":
            c.idle()
        c.out("c->c %s= (uint8_t)(%s%s);" % ({"OR1": "|", "AND1": "&", "EOR1": "^"}[name], one, " ^ 1u" if "/" in args else ""))


def _through_table(c, at):
    lo = c.rd("0x%Xu" % at)
    hi = c.rd("0x%Xu" % (at + 1))
    c.jump(c.temp("%s | %s << 8" % (lo, hi), "to"))


def _push_word(c, v):
    if isinstance(v, int):
        v = "0x%Xu" % v
    c.out("spc700_push(c, %s >> 8);" % v)
    c.out("spc700_push(c, %s);" % v)


def _flow(c, name, args):
    """Jumps, calls and returns, but for the branches."""
    if name == "BRA":
        d = c.imm()
        c.out("{")
        c.idle(2)
        c.jump(c.relative(d))
        c.out("}")
    elif name == "JMP" and args == "!a":
        c.jump(c.word())
    elif name == "JMP":
        a = c.word()
        c.idle()
        lo = c.rd("%s + c->x" % a)
        hi = c.rd("%s + c->x + 1u" % a)
        c.jump(c.temp("%s | %s << 8" % (lo, hi), "to"))
    elif name == "CALL":
        to = c.word()
        c.idle()
        _push_word(c, c.next_pc())
        c.idle(2)
        c.jump(to)
    elif name == "PCALL":
        u = c.imm()
        c.idle()
        _push_word(c, c.next_pc())
        c.idle()
        c.jump(0xFF00 | u if isinstance(u, int) else "0xFF00u | %s" % u)
    elif name == "TCALL":
        c.behind()
        c.idle()
        _push_word(c, c.next_pc())
        c.idle()
        _through_table(c, 0xFFDE - 2 * int(args))
    elif name == "BRK":
        c.behind()
        _push_word(c, c.next_pc())
        c.out("spc700_push(c, spc700_get_psw(c));")
        c.out("c->b = 1;")
        c.out("c->i = 0;")
        c.idle()
        _through_table(c, 0xFFDE)
    else:  # RET, RETI
        c.behind()
        c.idle()
        if name == "RETI":
            c.out("spc700_set_psw(c, spc700_pop(c));")
        lo = c.temp("spc700_pop(c)", "lo")
        hi = c.temp("spc700_pop(c)", "hi")
        c.jump(c.temp("%s | %s << 8" % (lo, hi), "to"))


# one-byte instructions: how long they pause behind the read of the byte behind, and what they do
_SHORT = {
    "NOP": (0, ""), "CLRP": (0, "c->page = 0;"), "SETP": (0, "c->page = 0x100;"), "CLRC": (0, "c->c = 0;"),
    "SETC": (0, "c->c = 1;"), "CLRV": (0, "c->v = c->h = 0;"), "EI": (1, "c->i = 1;"), "DI": (1, "c->i = 0;"),
    "NOTC": (1, "c->c ^= 1;"), "MUL": (7, "spc700_mul(c);"), "DIV": (10, "spc700_div(c);"), "DAA": (1, "spc700_daa(c);"),
    "DAS": (1, "spc700_das(c);"), "XCN": (3, "c->a = (uint8_t)spc700_nz(c, (uint32_t)c->a << 4 | c->a >> 4);"),
}


def emit(insn, c):
    """Writes what `insn` does into c.lines."""
    op = insn.op
    name, _, args = insn.text.partition(" ")
    if name in _SHORT:
        pause, text = _SHORT[name]
        c.behind()
        if pause:
            c.idle(pause)
        if text:
            c.out(text)
    elif op & 0x1F == 0x10:                       # BPL to BEQ
        c.branch("c->%s == %d" % (FLAG[op >> 6], op >> 5 & 1), c.imm())
    elif name in ("SET1", "CLR1"):
        ea = c.address("d")
        v = c.rd(ea)
        c.wr(ea, "%s %s" % (v, "| 0x%02Xu" % (1 << (op >> 5)) if name == "SET1" else "& 0x%02Xu" % (0xFF ^ 1 << (op >> 5))))
    elif name in ("BBS", "BBC"):
        v = c.rd(c.address("d"))
        c.idle()
        c.branch("(%s >> %d & 1u) == %d" % (v, op >> 5, name == "BBS"), c.imm())
    elif name == "CBNE":
        v = c.rd(c.address(args[:-2]))
        c.idle()
        c.branch("%s != c->a" % v, c.imm())
    elif args == "d,r":                           # DBNZ
        ea = c.address("d")
        v = c.temp("(spc700_rd(c, %s) - 1u) & 0xFFu" % ea)
        c.wr(ea, v)
        c.branch("%s != 0" % v, c.imm_late())
    elif name == "DBNZ":
        c.behind()
        c.idle()
        c.branch("--c->y != 0", c.imm())
    elif name in SHIFT and args in ("A", "X", "Y"):
        c.behind()
        c.out("c->%s = (uint8_t)spc700_%s(c, c->%s);" % (args.lower(), name.lower(), args.lower()))
    elif name in SHIFT:
        ea = c.address(args)
        c.wr(ea, "spc700_%s(c, %s)" % (name.lower(), c.rd(ea)))
    elif name == "CMP" and args[0] in "XY":
        reg, mode = args.split(",")
        c.out("spc700_cmp(c, c->%s, %s);" % (reg.lower(), c.imm() if mode == "#i" else c.rd(c.address(mode))))
    elif name in ALU:
        _alu(c, name, args)
    elif name == "MOV":
        _mov(c, args)
    elif name in ("MOVW", "INCW", "DECW", "ADDW", "SUBW", "CMPW"):
        _word(c, name, args)
    elif "m.b" in args:
        _carry_bit(c, name, args)
    elif name in ("TSET1", "TCLR1"):
        ea = c.word()
        v = c.rd(ea)
        c.out("spc700_nz(c, c->a - %s);" % v)
        c.rd_unused(ea)
        c.wr(ea, "%s %s c->a" % (v, "|" if name == "TSET1" else "& ~(uint32_t)"))
    elif name == "PUSH":
        c.behind()
        c.out("spc700_push(c, %s);" % ("spc700_get_psw(c)" if args == "PSW" else "c->" + args.lower()))
        c.idle()
    elif name == "POP":
        c.behind()
        c.idle()
        c.out("spc700_set_psw(c, spc700_pop(c));" if args == "PSW" else "c->%s = (uint8_t)spc700_pop(c);" % args.lower())
    elif name in ("SLEEP", "STOP"):
        c.behind()
        c.idle()
        c.stop()
    else:
        _flow(c, name, args)
