# SPDX-License-Identifier: GPL-3.0-or-later
"""What every 65816 instruction does, once, as C: emit(insn, ctx).

The same text makes the interpreter (gen_interp.py) and recompiled code (emit_blocks.py). An instruction is
written for one mode (isa.py), so the widths of the registers are plain numbers here. Each cycle is one line:
a read, a write or a pause, in the order of WDC's data sheet. The opcode byte has been read, and its cycle
counted, before emit()'s text runs. finish() marks the last cycle of every way through the instruction: before
it the processor looks for interrupts.
"""

from cpu8.text import Lines

from w65816.isa import A8, EMULATION, X8

FLAG = ("n", "v", "c", "z")    # what BPL BMI, BVC BVS, BCC BCS, BNE BEQ look at
SHIFTS = ("ASL", "ROL", "LSR", "ROR", "INC", "DEC", "TSB", "TRB")
SET_FLAG = {"CLC": "c->c = 0;", "SEC": "c->c = 1;", "CLI": "c->i = 0;", "SEI": "c->i = 1;", "CLV": "c->v = 0;",
            "CLD": "c->dec = 0;", "SED": "c->dec = 1;"}
# from, to: as wide as the target is; S and D are always 16 bits wide
TRANSFER = {"TAX": "ax", "TAY": "ay", "TXA": "xa", "TYA": "ya", "TXY": "xy", "TYX": "yx", "TSX": "sx", "TXS": "xs",
            "TCS": "as", "TSC": "sa", "TCD": "ad", "TDC": "da"}


class Ctx(Lines):
    def __init__(self, insn):
        super().__init__()
        self.insn = insn
        self.m = 8 if insn.mode & A8 else 16
        self.xw = 8 if insn.mode & X8 else 16
        self.emulation = bool(insn.mode & EMULATION)
        self.cycles = []                     # the lines that are a cycle, as indexes (every way through has one)

    # ---- what a user must provide ----
    def imm(self):                 # the next operand byte (1 cycle): a number, or the name of a C variable
        raise NotImplementedError

    def imm_late(self):            # the same behind a write, which may just have changed that byte: a C variable
        raise NotImplementedError

    def next_pc(self):             # the address behind the instruction (all operands have been read), as C
        raise NotImplementedError

    def last_pc(self):             # the address of its last byte, as C: what a call leaves on the stack
        raise NotImplementedError

    def own_pc(self):              # its own address, as C
        raise NotImplementedError

    def jump(self, to, bank=None):  # go on at `to` (a number or C text) in this bank or in `bank`, and leave
        raise NotImplementedError

    def relative(self, d, bits):   # the target of a relative jump
        raise NotImplementedError

    def sleep(self, how):          # waiting or stopped
        raise NotImplementedError

    # ---- cycles ----
    def cycle(self, text):
        self.cycles.append(len(self.lines))
        self.out(text)

    def value(self, text, name="v"):
        """A cycle that gives a value."""
        self.temps += 1
        self.cycle("const uint32_t %s%d = %s;" % (name, self.temps, text))
        return "%s%d" % (name, self.temps)

    def idle(self, n=1):
        for _ in range(n):
            self.cycle("w65816_idle(c);")

    def second(self):
        """The second and last cycle of an instruction without an operand."""
        self.cycle("w65816_idle_or_read(c, %s);" % self.next_pc())

    def rd8(self, addr):
        return self.value("w65816_rd(c, %s)" % addr)

    def finish(self):
        """This way through the instruction ends here: the last cycle is known now."""
        at = self.cycles[-1]
        if not self.lines[at].startswith("w65816_poll"):
            self.lines[at] = "w65816_poll(c); " + self.lines[at]

    # ---- operands ----
    def word(self):
        lo, hi = self.imm(), self.imm()
        if isinstance(lo, int):
            return hi << 8 | lo
        return self.temp("%s | %s << 8" % (lo, hi), "w")

    def immediate(self, bits):
        return self.imm() if bits == 8 else self.word()

    def direct(self):
        """The operand byte of a direct page address; one cycle more if D isn't at a page's beginning."""
        d = self.imm()
        self.out("if (c->d & 0xFF) w65816_idle(c);")   # never the last cycle, so finish() needn't know it
        return d

    def in_direct(self, off, old=True):
        """An address in the direct page. In emulation it stays within the page if D is at a page's
        beginning, for the instructions the 6502 had (old)."""
        if self.emulation and old:
            return "((c->d & 0xFF) ? (c->d + %s) & 0xFFFFu : c->d | ((%s) & 0xFFu))" % (off, off)
        return "((c->d + %s) & 0xFFFFu)" % off

    def pointer(self, off, long=False, one_page=False):
        """Two or three bytes out of the direct page: a data address. one_page: in emulation the second byte comes from
        the same 256 bytes as the first, wherever D points."""
        old = not long
        if one_page and self.emulation:
            at = self.temp(self.in_direct(off), "at")
            lo, hi = self.rd8(at), self.rd8("(%s & 0xFF00u) | ((%s + 1) & 0xFFu)" % (at, at))
        else:
            lo = self.rd8(self.in_direct(off, old))
            hi = self.rd8(self.in_direct("%s + 1" % off, old))
        if long:
            bank = self.rd8(self.in_direct("%s + 2" % off, old))
            return self.temp("%s | %s << 8 | %s << 16" % (lo, hi, bank), "p")
        return self.temp("(uint32_t)c->db << 16 | %s << 8 | %s" % (hi, lo), "p")

    def indexed(self, base, reg, always):
        """base + X or Y, a 24-bit data address. The addition costs a cycle if it leaves the page, if the index is
        16 bits wide, and whenever something is written (always)."""
        ea = self.temp("(%s + c->%s) & 0xFFFFFFu" % (base, reg), "ea")
        if always or self.xw == 16:
            self.idle()
        else:
            self.out("if ((%s ^ %s) & 0xFFFF00u) w65816_idle(c);" % (base, ea))
        return ea

    def address(self, way, write=False):
        """The address of the operand's first byte and of its second one, after the cycles it takes to find them."""
        if way in ("d", "d,X", "d,Y"):
            d = self.direct()
            off = str(d)
            if way != "d":
                self.idle()
                off = "%s + c->%s" % (d, way[-1].lower())
            ea = self.temp(self.in_direct(off), "ea")
            return ea, "(%s + 1) & 0xFFFFu" % ea
        if way in ("d,S", "(d,S),Y"):
            d = self.imm()
            self.idle()
            if way == "d,S":
                ea = self.temp("(c->s + %s) & 0xFFFFu" % d, "ea")
                return ea, "(%s + 1) & 0xFFFFu" % ea
            lo = self.rd8("(c->s + %s) & 0xFFFFu" % d)
            hi = self.rd8("(c->s + %s + 1) & 0xFFFFu" % d)
            self.idle()
            ea = self.temp("(((uint32_t)c->db << 16 | %s << 8 | %s) + c->y) & 0xFFFFFFu" % (hi, lo), "ea")
        elif way == "(d,X)":
            d = self.direct()
            self.idle()
            # The 6502's way, and only here: bsnes (readDirectX) calls it a fault of the chip; MesenCE and snes-tests agree
            ea = self.pointer("%s + c->x" % d, one_page=True)
        elif way in ("(d)", "(d),Y"):
            ea = self.pointer(self.direct())
            if way == "(d),Y":
                ea = self.indexed(ea, "y", write)
        elif way in ("[d]", "[d],Y"):
            ea = self.pointer(self.direct(), long=True)
            if way == "[d],Y":
                ea = self.temp("(%s + c->y) & 0xFFFFFFu" % ea, "ea")
        elif way in ("al", "al,X"):
            w, bank = self.word(), self.imm()
            ea = self.temp("((%s | (uint32_t)%s << 16)%s) & 0xFFFFFFu" % (w, bank, " + c->x" if way == "al,X" else ""), "ea")
        else:  # a, a,X, a,Y
            ea = self.temp("(uint32_t)c->db << 16 | %s" % self.word(), "ea")
            if way != "a":
                ea = self.indexed(ea, way[-1].lower(), write)
        return ea, "(%s + 1) & 0xFFFFFFu" % ea

    def load(self, at, bits):
        lo = self.rd8(at[0])
        if bits == 8:
            return lo
        hi = self.rd8(at[1])
        return self.temp("%s | %s << 8" % (lo, hi))

    def store(self, at, v, bits):
        self.cycle("w65816_wr(c, %s, %s);" % (at[0], v))
        if bits == 16:
            self.cycle("w65816_wr(c, %s, (%s) >> 8);" % (at[1], v))

    # ---- the stack ----
    def push8(self, v, old=True):
        self.cycle("w65816_push%s(c, %s);" % ("_old" if old and self.emulation else "", v))

    def push(self, v, bits=16, old=True):
        if isinstance(v, int):
            v = "0x%Xu" % v
        if bits == 16:
            self.push8("(%s) >> 8" % v, old)
        self.push8(v, old)

    def pull8(self, old=True):
        return self.value("w65816_pull%s(c)" % ("_old" if old and self.emulation else ""))

    def pull(self, bits=16, old=True):
        lo = self.pull8(old)
        if bits == 8:
            return lo
        hi = self.pull8(old)
        return self.temp("%s | %s << 8" % (lo, hi))

    def stack_back(self):
        """In emulation the stack pointer is in page 1 again behind an instruction that could leave it."""
        if self.emulation:
            self.out("c->s = (uint16_t)(0x100 | (c->s & 0xFF));")

    # ---- registers ----
    def reg(self, r):
        """A, X or Y as a value of the present width."""
        return "(c->a & 0xFFu)" if r == "a" and self.m == 8 else "c->" + r

    def set_a(self, v):
        self.out("c->a = (uint16_t)(%s);" % ("(c->a & 0xFF00u) | (%s)" % v if self.m == 8 else v))

    def set_nz(self, r, v):
        """A, X or Y from a value, with N and Z."""
        bits = self.m if r == "a" else self.xw
        v = "w65816_nz(c, %s, %d)" % (v, bits)
        if r == "a":
            self.set_a(v)
        else:
            self.out("c->%s = (uint16_t)%s;" % (r, v))


def _transfer(c, name):
    frm, to = TRANSFER[name]
    if to == "s":
        c.out("c->s = %s;" % ("(uint16_t)(0x100 | (c->%s & 0xFF))" % frm if c.emulation else "c->" + frm))
    elif to == "d" or name in ("TSC", "TDC"):
        c.out("c->%s = (uint16_t)w65816_nz(c, c->%s, 16);" % (to, frm))
    else:
        c.set_nz(to, "c->" + frm)


def _jumps(c, name, way):
    """Everything that sets the program counter, but for the branches."""
    if name in ("BRA", "BRL"):
        d = c.imm() if name == "BRA" else c.word()
        to = c.relative(d, 8 if name == "BRA" else 16)
        c.idle()
        if name == "BRA" and c.emulation:
            _page_crossing(c, to)
        c.finish()
        c.jump(to)
    elif name in ("JMP", "JML") and way in ("a", "al"):
        w = c.word()
        bank = c.imm() if way == "al" else None
        c.finish()
        c.jump(w, bank)
    elif way in ("(a)", "[a]"):              # the pointer lies in bank 0
        w = c.word()
        at = [w + k & 0xFFFF if isinstance(w, int) else "(%s + %d) & 0xFFFFu" % (w, k) for k in range(3)]
        lo, hi = c.rd8(at[0]), c.rd8(at[1])
        bank = c.rd8(at[2]) if way == "[a]" else None
        c.finish()
        c.jump(c.temp("%s | %s << 8" % (lo, hi), "to"), bank)
    elif way == "(a,X)":                     # and here in the program's bank
        if name == "JSR":
            lo = c.imm()
            c.push(c.last_pc(), old=False)
            w = c.temp("%s | %s << 8" % (lo, c.imm_late()), "w")
        else:
            w = c.word()
        c.idle()
        at = c.temp("%s + c->x" % w, "at")
        lo = c.rd8("(uint32_t)c->pb << 16 | (%s & 0xFFFF)" % at)
        hi = c.rd8("(uint32_t)c->pb << 16 | ((%s + 1) & 0xFFFF)" % at)
        c.finish()
        if name == "JSR":
            c.stack_back()
        c.jump(c.temp("%s | %s << 8" % (lo, hi), "to"))
    elif name == "JSR":
        w = c.word()
        c.idle()
        c.push(c.last_pc())
        c.finish()
        c.jump(w)
    elif name == "JSL":
        w = c.word()
        c.push8("c->pb", old=False)
        c.idle()
        bank = c.imm_late()
        c.push(c.last_pc(), old=False)
        c.finish()
        c.stack_back()
        c.jump(w, bank)
    elif name in ("RTS", "RTL"):
        c.idle(2)
        to = c.pull(old=name == "RTS")
        bank = None
        if name == "RTS":
            c.idle()
        else:
            bank = c.pull8(old=False)
        c.finish()
        if name == "RTL":
            c.stack_back()
        c.jump(c.temp("%s + 1" % to, "to"), bank)
    elif name == "RTI":
        c.idle(2)
        c.out("w65816_set_p(c, %s);" % c.pull8())
        to = c.pull()
        bank = None if c.emulation else c.pull8()
        c.finish()
        c.jump(to, bank)
    else:                                    # BRK, COP: the byte behind is for the handler
        v = c.imm()
        if isinstance(v, str):
            c.out("(void)%s;" % v)
        if not c.emulation:
            c.push8("c->pb")
        c.push(c.next_pc())
        c.push8("w65816_get_p(c)")
        c.out("c->i = 1;")
        c.out("c->dec = 0;")
        c.out("c->pb = 0;")
        vector = {"BRK": 0xFFFE, "COP": 0xFFF4}[name] if c.emulation else {"BRK": 0xFFE6, "COP": 0xFFE4}[name]
        lo, hi = c.rd8("0x%Xu" % vector), c.rd8("0x%Xu" % (vector + 1))
        c.finish()
        c.jump(c.temp("%s | %s << 8" % (lo, hi), "to"), 0)


def _page_crossing(c, to):
    """In emulation a jump into another page takes one cycle more."""
    behind = c.next_pc()
    if isinstance(to, int):
        if (to ^ int(behind, 0)) & 0xFF00:
            c.finish()
            c.idle()
    else:
        c.finish()
        c.out("if ((%s ^ %s) & 0xFF00u) { w65816_poll(c); w65816_idle(c); }" % (to, behind))


def _branch(c, op):
    d = c.imm()
    c.finish()
    c.out("if (c->%s == %d) {" % (FLAG[op >> 6], op >> 5 & 1))
    to = c.relative(d, 8)
    c.idle()
    if c.emulation:
        _page_crossing(c, to)
    c.finish()
    c.jump(to)
    c.out("}")


def _block_move(c, name):
    """One byte; then it comes again, until A has gone below 0."""
    to, frm = c.imm(), c.imm()
    c.out("c->db = (uint8_t)%s;" % to)
    v = c.rd8("(uint32_t)%s << 16 | c->x" % frm)
    c.cycle("w65816_wr(c, (uint32_t)%s << 16 | c->y, %s);" % (to, v))
    c.idle(2)
    c.finish()
    for r in "xy":
        c.out("c->%s = (uint16_t)((c->%s %s 1) & 0x%Xu);" % (r, r, "+" if name == "MVN" else "-", (1 << c.xw) - 1))
    c.out("if (c->a-- != 0) {")
    c.jump(c.own_pc())
    c.out("}")


def _stack(c, name, way):
    """PHA to PLD, PEA, PEI, PER."""
    if name == "PEA":
        c.push(c.word(), old=False)
    elif name == "PER":
        w = c.relative(c.word(), 16)
        c.idle()
        c.push(w, old=False)
    elif name == "PEI":
        d = c.direct()
        c.push(c.load(("(c->d + %s) & 0xFFFFu" % d, "(c->d + %s + 1) & 0xFFFFu" % d), 16), old=False)
    elif name[:2] == "PH":
        r = name[2]
        c.idle()
        if r in "AXY":
            c.push("c->" + r.lower(), c.m if r == "A" else c.xw)
        elif r == "D":
            c.push("c->d", old=False)
        else:
            c.push8({"B": "c->db", "K": "c->pb", "P": "w65816_get_p(c)"}[r])
    else:
        r = name[2]
        c.idle(2)
        if r in "AXY":
            c.set_nz(r.lower(), c.pull(c.m if r == "A" else c.xw))
        elif r == "D":
            c.out("c->d = (uint16_t)w65816_nz(c, %s, 16);" % c.pull(old=False))
        elif r == "B":
            c.out("c->db = (uint8_t)w65816_nz(c, %s, 8);" % c.pull8(old=False))
        else:
            c.out("w65816_set_p(c, %s);" % c.pull8())
    if name in ("PEA", "PER", "PEI", "PHD", "PLD", "PLB"):
        c.finish()
        c.stack_back()


def emit(insn, c):
    """Writes what `insn` does into c.lines."""
    name, way = insn.name, insn.operand
    if insn.op & 0x1F == 0x10:
        _branch(c, insn.op)
        return
    if insn.flow in ("jump", "call", "ret", "computed"):
        _jumps(c, name, way)
        return
    if insn.flow == "block":
        _block_move(c, name)
        return
    if name in SET_FLAG:
        c.second()
        c.out(SET_FLAG[name])
    elif name in TRANSFER:
        c.second()
        _transfer(c, name)
    elif name in ("INX", "INY", "DEX", "DEY"):
        r = name[2].lower()
        c.second()
        c.set_nz(r, "c->%s %s 1u" % (r, "+" if name[0] == "I" else "-"))
    elif name in SHIFTS and way == "A":
        c.second()
        c.set_a("w65816_%s(c, %s, %d)" % (name.lower(), c.reg("a"), c.m))
    elif name in SHIFTS:                    # read, change, write; the upper byte is written first
        at = c.address(way, write=True)
        v = c.temp("w65816_%s(c, %s, %d)" % (name.lower(), c.load(at, c.m), c.m), "r")
        c.idle()
        if c.m == 16:
            c.cycle("w65816_wr(c, %s, %s >> 8);" % (at[1], v))
        c.cycle("w65816_wr(c, %s, %s);" % (at[0], v))
    elif name in ("STA", "STX", "STY", "STZ"):
        bits = c.m if name in ("STA", "STZ") else c.xw
        c.store(c.address(way, write=True), "0u" if name == "STZ" else "c->" + name[2].lower(), bits)
    elif name[:2] == "PH" or name[:2] == "PL" or name in ("PEA", "PEI", "PER"):
        _stack(c, name, way)
    elif name in ("REP", "SEP"):
        v = c.imm()
        c.idle()
        c.out("w65816_set_p(c, w65816_get_p(c) %s);" % ("| %s" % v if name == "SEP" else "& ~(uint32_t)%s" % v))
    elif name == "XCE":
        c.second()
        c.out("w65816_xce(c);")
    elif name == "XBA":                     # two pauses, as in bsnes; MesenCE runs it through AddrMode_Imp, whose second
        c.idle(2)                           # cycle can turn into a read before an interrupt (TestReadBeforeInterrupt keeps bsnes')
        c.out("c->a = (uint16_t)(c->a << 8 | c->a >> 8);")
        c.out("w65816_nz(c, c->a, 8);")
    elif name == "NOP":
        c.second()
    elif name == "WDM":                     # its second byte is read like any operand (bsnes, MesenCE)
        v = c.imm()
        if isinstance(v, str):
            c.out("(void)%s;" % v)
    elif name in ("WAI", "STP"):            # w65816_asleep does the rest
        if name == "STP":                   # a pause, as in bsnes (MesenCE: AddrMode_Imp, as for XBA above)
            c.idle()
        c.sleep("waiting" if name == "WAI" else "stopped")
        if name == "WAI":                   # nothing to look for: it is asleep now, and looks before each cycle
            return
    else:                                   # ORA AND EOR ADC LDA CMP SBC BIT LDX LDY CPX CPY
        r = name[2].lower() if name[2] in "XY" else "a"
        bits = c.m if r == "a" else c.xw
        v = c.immediate(bits) if way[0] == "#" else c.load(c.address(way), bits)
        if name[:2] == "LD":
            c.set_nz(r, v)
        elif name[:2] == "CP" or name == "CMP":
            c.out("w65816_cmp(c, %s, %s, %d);" % (c.reg(r), v, bits))
        elif name == "BIT" and way == "#m":
            c.out("c->z = (%s & %s) == 0;" % (c.reg("a"), v))
        elif name == "BIT":
            c.out("w65816_bit(c, %s, %s, %d);" % (c.reg("a"), v, bits))
        elif name in ("ADC", "SBC"):
            c.set_a("w65816_%s(c, %s, %s, %d)" % (name.lower(), c.reg("a"), v, bits))
        else:
            c.set_nz("a", "%s %s %s" % (c.reg("a"), {"ORA": "|", "AND": "&", "EOR": "^"}[name], v))
    c.finish()
