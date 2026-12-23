# SPDX-License-Identifier: GPL-3.0-or-later
"""What every Z80 instruction does, once, as C: emit(insn, ctx).

As for the 68000 (tools/m68k/semantics.py) the same text makes the interpreter and the
recompiled code, so they can't disagree. Each step is one bus access or a pause, in the order a real
Z80 makes them: opcode fetch 4 cycles, memory 3, ports 4. The opcode bytes themselves have
been fetched (and their time charged) before emit()'s text runs; the bytes behind them are read here.
"""

from z80.isa import needs_displacement

REG = ("b", "c", "d", "e", "h", "l", None, "a")
PAIRS = (("b", "c"), ("d", "e"), ("h", "l"), None)  # None: SP, or AF for PUSH and POP
COND = ("!(c->f & Z80_Z)", "(c->f & Z80_Z)", "!(c->f & Z80_C)", "(c->f & Z80_C)",
        "!(c->f & Z80_P)", "(c->f & Z80_P)", "!(c->f & Z80_S)", "(c->f & Z80_S)")


class Ctx:
    """Collects the C lines of one instruction. A user says how program bytes and the ways out look."""

    def __init__(self, insn):
        self.insn, self.lines, self.temps = insn, [], 0
        self.index = {"DD": "ix", "FD": "iy", "DDCB": "ix", "FDCB": "iy"}.get(insn.prefix)

    # ---- what a user must provide ----
    def imm(self):                 # the next program byte (3 cycles): a number, or C text
        raise NotImplementedError

    def next_pc(self):             # the address behind the program bytes used so far, as C
        raise NotImplementedError

    def own_pc(self):              # this instruction's address, as C
        raise NotImplementedError

    def jump(self, to):            # go on at `to` (C text or a number), and leave
        raise NotImplementedError

    def halt(self):
        raise NotImplementedError

    # ---- helpers ----
    def out(self, text):
        self.lines.append(text)

    def temp(self, expr, name="t"):
        self.temps += 1
        v = "%s%d" % (name, self.temps)
        self.out("uint32_t %s = %s;" % (v, expr))
        return v

    def idle(self, n):
        self.out("z80_idle(c, %d);" % n)

    def imm16(self):
        lo, hi = self.imm(), self.imm()
        if isinstance(lo, int):
            return hi << 8 | lo
        return self.temp("%s | %s << 8" % (lo, hi), "nn")

    def reg(self, n):
        """An 8-bit register; H and L are IX's or IY's halves behind DD or FD."""
        r = REG[n]
        return "c->" + (self.index + r if self.index and r in ("h", "l") else r)

    def pair(self, p):
        """A 16-bit register as a value."""
        if p == 3:
            return "c->sp"
        return "Z80_PAIR(%s, %s)" % (self.reg(2 * p), self.reg(2 * p + 1))

    def set_pair(self, p, v):
        if p == 3:
            self.out("c->sp = (uint16_t)(%s);" % v)
            return
        if not isinstance(v, int) and not v.isidentifier():
            v = self.temp(v)
        self.out("%s = (uint8_t)(%s >> 8);" % (self.reg(2 * p), v))
        self.out("%s = (uint8_t)%s;" % (self.reg(2 * p + 1), v))

    def wz(self, v):
        self.out("c->wz = (uint16_t)(%s);" % v)

    def plain_index(self):
        """After the address of (IX+d) is known, H and L mean H and L again."""
        self.index = None

    def memory(self, idle):
        """The address (HL), or (IX+d) with its distance byte and `idle` cycles to add it."""
        if not self.index:
            return self.temp(self.pair(2), "ea")
        d = self.imm()
        base = self.pair(2)
        if isinstance(d, int):
            ea = self.temp("(%s + %d) & 0xFFFF" % (base, d - (0x100 if d & 0x80 else 0)), "ea")
        else:
            ea = self.temp("(%s + (uint32_t)(int32_t)(int8_t)%s) & 0xFFFF" % (base, d), "ea")
        if idle:
            self.idle(idle)
        self.wz(ea)
        self.plain_index()
        return ea

    def rd(self, addr, name="v"):
        return self.temp("z80_rd(c, %s)" % addr, name)

    def wr(self, addr, v):
        self.out("z80_wr(c, %s, %s);" % (addr, v))

    def set_reg(self, n, v):
        self.out("%s = (uint8_t)(%s);" % (self.reg(n), v))


def _relative(c, base_known):
    """The target of JR and DJNZ."""
    d = c.imm()
    if isinstance(d, int):
        return (int(c.next_pc(), 0) + d - (0x100 if d & 0x80 else 0)) & 0xFFFF
    return c.temp("(%s + (uint32_t)(int32_t)(int8_t)%s) & 0xFFFF" % (c.next_pc(), d), "to")


def _alu(c, y, v):
    c.out({0: "c->a = (uint8_t)z80_add8(c, c->a, %s, 0);", 1: "c->a = (uint8_t)z80_add8(c, c->a, %s, c->f & 1);",
           2: "c->a = (uint8_t)z80_sub8(c, c->a, %s, 0);", 3: "c->a = (uint8_t)z80_sub8(c, c->a, %s, c->f & 1);",
           4: "c->a = (uint8_t)z80_logic(c, c->a & %s, Z80_H);", 5: "c->a = (uint8_t)z80_logic(c, c->a ^ %s, 0);",
           6: "c->a = (uint8_t)z80_logic(c, c->a | %s, 0);", 7: "z80_cp(c, c->a, %s);"}[y] % v)


def _main(c, op):
    x, y, z = op >> 6, (op >> 3) & 7, op & 7
    p, q = y >> 1, y & 1
    if x == 0:
        if z == 0:
            if y == 0:
                return
            if y == 1:
                t = c.temp("Z80_PAIR(c->a, c->f)")
                c.out("c->a = (uint8_t)(c->af2 >> 8);")
                c.out("c->f = (uint8_t)c->af2;")
                c.out("c->af2 = (uint16_t)%s;" % t)
                return
            if y == 2:
                c.idle(1)
                to = _relative(c, 0)
                c.out("if (--c->b) {")
            elif y == 3:
                to = _relative(c, 0)
                c.out("{")
            else:
                to = _relative(c, 0)
                c.out("if (%s) {" % COND[y - 4])
            c.idle(5)
            c.wz(to)
            c.jump(to)
            c.out("}")
        elif z == 1:
            if q:
                c.out("{")
                r = c.temp("z80_add16(c, %s, %s)" % (c.pair(2), c.pair(p)))
                c.idle(7)
                c.set_pair(2, r)
                c.out("}")
            else:
                c.set_pair(p, c.imm16())
        elif z == 2:
            if y < 4:
                ea = c.temp(c.pair(p), "ea")
                if q:
                    c.set_reg(7, c.rd(ea))
                    c.wz("%s + 1" % ea)
                else:
                    c.wr(ea, "c->a")
                    c.wz("(uint32_t)c->a << 8 | ((%s + 1) & 0xFF)" % ea)
            elif y == 4 or y == 5:
                _ld_pair_memory(c, 2, y == 5)
            else:
                nn = c.imm16()
                if y == 7:
                    c.set_reg(7, c.rd(nn))
                    c.wz("%s + 1" % nn)
                else:
                    c.wr(nn, "c->a")
                    c.wz("(uint32_t)c->a << 8 | ((%s + 1) & 0xFF)" % nn)
        elif z == 3:
            c.idle(2)
            c.set_pair(p, "%s %s 1" % (c.pair(p), "-" if q else "+"))
        elif z in (4, 5):
            fn = "z80_inc8(c, %s)" if z == 4 else "z80_dec8(c, %s)"
            if y == 6:
                ea = c.memory(5)
                v = c.rd(ea)
                c.idle(1)
                c.wr(ea, fn % v)
            else:
                c.set_reg(y, fn % c.reg(y))
        elif z == 6:
            if y == 6:
                indexed = c.index
                ea = c.memory(0)
                n = c.imm()
                if indexed:
                    c.idle(2)
                c.wr(ea, n)
            else:
                c.set_reg(y, c.imm())
        elif y < 4:
            c.out("z80_shift_a(c, %d);" % y)
        elif y == 4:
            c.out("z80_daa(c);")
        elif y == 5:
            c.out("c->a = (uint8_t)~c->a;")
            c.out("z80_flags(c, (c->f & (Z80_S | Z80_Z | Z80_P | Z80_C)) | (c->a & 0x28) | Z80_H | Z80_N);")
        else:
            c.out("z80_scf_ccf(c, %d);" % (y == 7))
        return
    if x == 1:
        if op == 0x76:
            c.halt()
        elif z == 6:
            v = c.rd(c.memory(5))
            c.set_reg(y, v)
        elif y == 6:
            ea = c.memory(5)
            c.wr(ea, c.reg(z))
        else:
            c.set_reg(y, c.reg(z))
        return
    if x == 2:
        _alu(c, y, c.rd(c.memory(5)) if z == 6 else c.reg(z))
        return
    if z == 0:
        c.idle(1)
        c.out("if (%s) {" % COND[y])
        _ret(c)
        c.out("}")
    elif z == 1:
        if q == 0:
            v = c.temp("z80_pop(c)", "v")
            if p == 3:
                c.out("c->a = (uint8_t)(%s >> 8);" % v)
                c.out("c->f = (uint8_t)%s;" % v)
            else:
                c.set_pair(p, v)
        elif p == 0:
            _ret(c)
        elif p == 1:
            for k, name in ((0, "bc2"), (1, "de2"), (2, "hl2")):
                hi, lo = PAIRS[k]
                t = c.temp("Z80_PAIR(c->%s, c->%s)" % (hi, lo))
                c.out("c->%s = (uint8_t)(c->%s >> 8);" % (hi, name))
                c.out("c->%s = (uint8_t)c->%s;" % (lo, name))
                c.out("c->%s = (uint16_t)%s;" % (name, t))
        elif p == 2:
            c.jump(c.temp(c.pair(2), "to"))
        else:
            c.idle(2)
            c.set_pair(3, c.pair(2))
    elif z == 2 or op == 0xC3:
        nn = c.imm16()
        c.wz(nn)
        c.out("if (%s) {" % COND[y] if z == 2 else "{")
        c.jump(nn)
        c.out("}")
    elif z == 3:
        if y == 2:
            n = c.temp("(uint32_t)c->a << 8 | %s" % c.imm(), "port")
            c.wz("(uint32_t)c->a << 8 | ((%s + 1) & 0xFF)" % n)
            c.out("z80_out(c, %s, c->a);" % n)
        elif y == 3:
            n = c.temp("(uint32_t)c->a << 8 | %s" % c.imm(), "port")
            c.wz("%s + 1" % n)
            c.out("c->a = (uint8_t)z80_in(c, %s);" % n)
        elif y == 4:
            lo = c.rd("c->sp")
            hi = c.rd("c->sp + 1u")
            c.idle(1)
            t = c.temp(c.pair(2))
            c.wr("c->sp + 1u", "%s >> 8" % t)
            c.wr("c->sp", t)
            c.idle(2)
            c.wz("%s | %s << 8" % (lo, hi))
            c.set_pair(2, "c->wz")
        elif y == 5:
            c.out("{")
            for m, n in (("d", "h"), ("e", "l")):
                t = c.temp("c->" + m)
                c.out("c->%s = c->%s;" % (m, n))
                c.out("c->%s = (uint8_t)%s;" % (n, t))
            c.out("}")
        else:
            c.out("c->iff1 = c->iff2 = %d;" % (y == 7))
            if y == 7:
                c.out("c->after_ei = 1;")
    elif z == 4 or op == 0xCD:
        nn = c.imm16()
        c.wz(nn)
        c.out("if (%s) {" % COND[y] if z == 4 else "{")
        c.idle(1)
        c.out("z80_push(c, %s);" % c.next_pc())
        c.jump(nn)
        c.out("}")
    elif z == 5:
        c.idle(1)
        c.out("z80_push(c, %s);" % ("Z80_PAIR(c->a, c->f)" if p == 3 else c.pair(p)))
    elif z == 6:
        _alu(c, y, c.imm())
    else:
        c.idle(1)
        c.out("z80_push(c, %s);" % c.next_pc())
        c.wz(y * 8)
        c.jump(y * 8)


def _ret(c):
    to = c.temp("z80_pop(c)", "to")
    c.wz(to)
    c.jump(to)


def _ld_pair_memory(c, p, load):
    nn = c.imm16()
    after = (nn + 1) & 0xFFFF if isinstance(nn, int) else "%s + 1" % nn
    if load:
        lo = c.rd(nn)
        hi = c.rd(after)
        c.set_pair(p, "%s | %s << 8" % (lo, hi))
    else:
        t = c.temp(c.pair(p))
        c.wr(nn, t)
        c.wr(after, "%s >> 8" % t)
    c.wz(after)


def _cb(c, op, ea=None):
    """ea: the address of a DDCB / FDCB instruction, which works on memory and copies the result
    into the register the opcode names."""
    x, y, z = op >> 6, (op >> 3) & 7, op & 7
    in_memory = ea is not None or z == 6
    if in_memory:
        indexed = ea is not None
        ea = ea or c.memory(0)
        v = c.rd(ea)
        c.idle(1)
    else:
        v = c.reg(z)
    if x == 1:
        c.out("z80_bit(c, %d, %s, %s);" % (y, v, "c->wz >> 8" if in_memory else v))
        return
    r = {0: "z80_shift(c, %d, %s)" % (y, v), 2: "%s & 0x%02Xu" % (v, 0xFF & ~(1 << y)),
         3: "%s | 0x%02Xu" % (v, 1 << y)}[x]
    if not in_memory:
        c.set_reg(z, r)
        return
    r = c.temp(r, "r")
    c.wr(ea, r)
    if indexed and z != 6:
        c.set_reg(z, r)


def _ed(c, op):
    x, y, z = op >> 6, (op >> 3) & 7, op & 7
    p, q = y >> 1, y & 1
    if x == 2 and y >= 4 and z < 4:
        fn = ("z80_ldx", "z80_cpx", "z80_inx", "z80_outx")[z]
        call = "%s(c, %s)" % (fn, "0xFFFFu" if y & 1 else "1")
        if y < 6:
            c.out("(void)%s;" % call)
            return
        c.out("if (%s) {" % call)
        c.out("z80_block_again(c, %s, %d);" % (c.own_pc(), z >= 2))
        c.jump(c.own_pc())
        c.out("}")
        return
    if x != 1:
        return  # does nothing
    if z == 0:
        bc = c.temp(c.pair(0), "port")
        c.wz("%s + 1" % bc)
        v = c.temp("z80_in(c, %s)" % bc, "v")
        if y != 6:
            c.set_reg(y, v)
        c.out("z80_flags(c, z80_sz(%s) | z80_parity(%s) | (c->f & Z80_C));" % (v, v))
    elif z == 1:
        bc = c.temp(c.pair(0), "port")
        c.wz("%s + 1" % bc)
        c.out("z80_out(c, %s, %s);" % (bc, "0" if y == 6 else c.reg(y)))
    elif z == 2:
        r = c.temp("z80_%s16(c, %s, %s)" % ("adc" if q else "sbc", c.pair(2), c.pair(p)))
        c.idle(7)
        c.set_pair(2, r)
    elif z == 3:
        _ld_pair_memory(c, p, q)
    elif z == 4:
        c.out("c->a = (uint8_t)z80_sub8(c, 0, c->a, 0);")
    elif z == 5:
        c.out("c->iff1 = c->iff2;")
        _ret(c)
    elif z == 6:
        c.out("c->im = %d;" % (0, 0, 1, 2)[y & 3])
    elif y < 4:
        c.idle(1)
        if y < 2:
            c.out("c->%s = c->a;" % "ir"[y])
        else:
            c.out("c->a = c->%s;" % "ir"[y - 2])
            c.out("z80_flags(c, z80_sz(c->a) | (c->iff2 ? Z80_P : 0u) | (c->f & Z80_C));")
            c.out("c->after_ld_a_ir = 1;")
    elif y < 6:  # RRD RLD: half bytes go round between A and memory
        ea = c.temp(c.pair(2), "ea")
        v = c.rd(ea)
        c.idle(4)
        if y == 4:
            c.wr(ea, "(uint32_t)c->a << 4 | %s >> 4" % v)
            low = "%s & 15" % v
        else:
            c.wr(ea, "%s << 4 | (c->a & 15u)" % v)
            low = "%s >> 4" % v
        c.out("c->a = (uint8_t)((c->a & 0xF0) | (%s));" % low)
        c.out("z80_flags(c, z80_sz(c->a) | z80_parity(c->a) | (c->f & Z80_C));")
        c.wz("%s + 1" % ea)


def emit(insn, ctx):
    """Writes what `insn` does into ctx.lines."""
    if insn.prefix in ("DD", "FD") and insn.length == 1:
        ctx.out("c->after_ei = 1;")  # a prefix that means nothing here; but no interrupt right behind it
        return
    if insn.prefix in ("", "DD", "FD"):
        _main(ctx, insn.op)
    elif insn.prefix == "CB":
        _cb(ctx, insn.op)
    elif insn.prefix == "ED":
        _ed(ctx, insn.op)
    else:
        _cb(ctx, insn.op, ctx.memory_cb())


def writes_flags(insn):
    """Does it set the flags as a result of its own (see Z80.q)?"""
    x, y, z = insn.op >> 6, (insn.op >> 3) & 7, insn.op & 7
    if insn.prefix in ("DD", "FD") and insn.length == 1:
        return False
    if insn.prefix == "ED":
        return (x == 1 and (z in (0, 2, 4) or (z == 7 and 2 <= y < 6))) or (x == 2 and y >= 4 and z < 4)
    if insn.prefix.endswith("CB"):
        return x < 2
    return (x == 0 and ((z == 1 and y & 1) or z in (4, 5, 7))) or x == 2 or (x == 3 and z == 6)


__all__ = ["Ctx", "emit", "writes_flags", "needs_displacement"]
