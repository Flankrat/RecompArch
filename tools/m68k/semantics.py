# SPDX-License-Identifier: GPL-3.0-or-later
"""What every 68000 instruction does, once, as C: emit(insn, ctx).

The same text serves two users. The interpreter's context (gen_interp.py) writes register
numbers as "(op >> 9) & 7" and takes extension words from the processor's read-ahead; the
recompiler's context (emit_blocks.py) writes them in as plain numbers. So the interpreter and
recompiled code can't disagree about an instruction, and a test of one is a test of both.

ORDER AND TIME. Each step below is one bus access or a pause, in the order a real 68000 makes
them: read the operand, read the next program word ("prefetch"), write the result, and so on.
Every access takes 4 cycles, so the order IS the timing. In the comments: "np" is a program word
read ahead, "nr"/"nw" a data word read/written, "n" 2 cycles of pause. That is the notation of known
cycle tables of the 68000, which were used beside Motorola's manual and the published tests (CREDITS.md).

An odd address for a word or long is an address error: the instruction stops there. What the
processor saves as the program counter then depends on how far it had come (`fpc` below, in
bytes from the instruction's start).
"""

from m68k.isa import (DN, AN, IND, POST, PRE, D16, IDX, ABSW, ABSL, PCD16, PCIDX, IMM)

PROGRAM_SPACE = (PCD16, PCIDX)

COND = {
    "T": "1", "F": "0", "HI": "(!c->c && !c->z)", "LS": "(c->c || c->z)", "CC": "(!c->c)", "CS": "c->c",
    "NE": "(!c->z)", "EQ": "c->z", "VC": "(!c->v)", "VS": "c->v", "PL": "(!c->n)", "MI": "c->n",
    "GE": "(c->n == c->v)", "LT": "(c->n != c->v)", "GT": "(!c->z && c->n == c->v)",
    "LE": "(c->z || c->n != c->v)",
}


def _hex(v):
    return "0x%Xu" % (v & 0xFFFFFFFF)


class Ctx:
    """Collects the C lines of one instruction. A user of this file derives from it and says how
    registers, program words and the ways out look; everything else is the same for both."""

    def __init__(self, insn):
        self.insn, self.lines, self.used, self.temps = insn, [], 0, 0

    # ---- what a user must provide ----
    def field(self, f):            # a number from the opcode, as C
        raise NotImplementedError

    def known(self, f):            # that number itself, or None while it's only known when running
        raise NotImplementedError

    def word(self, k):             # program word k after the opcode: a number, or C text
        raise NotImplementedError

    def at(self, k):               # the instruction's address + k, as C
        raise NotImplementedError

    def fetch(self, k):            # program word k after the opcode is read ahead
        raise NotImplementedError

    def finish(self):              # np: the last one; the next instruction follows
        raise NotImplementedError

    def refetch(self):             # the word read ahead is read once more
        raise NotImplementedError

    def jump(self, to, fpc=2, undo=None, push=None):
        """np np at a new place; push: a return address that goes on the stack between the two."""
        raise NotImplementedError

    def wasted_fetch(self, to):    # a word is read at `to` and thrown away
        raise NotImplementedError

    def stop(self):                # STOP: wait for an interrupt
        raise NotImplementedError

    def leave(self):               # an exception has set everything: get out
        raise NotImplementedError

    # ---- small helpers ----
    def out(self, text):
        self.lines.append(text)

    def temp(self, expr, name="t"):
        self.temps += 1
        v = "%s%d" % (name, self.temps)
        self.out("uint32_t %s = %s;" % (v, expr))
        return v

    def var(self, expr, name="t"):
        """As temp(), for a value that is changed later (a context may turn temps into constants)."""
        return Ctx.temp(self, expr, name)

    def d(self, f):
        return "c->d[%s]" % self.field(f)

    def a(self, f):
        return "c->a[%s]" % self.field(f)

    def next_opcode(self):
        """After finish(): the opcode of the next instruction."""
        raise NotImplementedError

    def idle(self, n):
        self.out("m68k_idle(c, %s);" % n)

    def take(self):
        """The next extension word; the one after it is read ahead (np)."""
        v = self.word(self.used + 1)
        self.used += 1
        self.fetch(self.used + 1)
        return v

    def take_long(self):
        hi = self.take()
        lo = self.take()
        if isinstance(hi, int):
            return _hex(hi << 16 | lo)
        return self.temp("%s << 16 | %s" % (hi, lo), "imm")

    def take_imm(self, size):
        if size == 4:
            return self.take_long()
        v = self.take()
        if isinstance(v, int):
            return _hex(v & (0xFF if size == 1 else 0xFFFF))
        return "(%s & 0xFFu)" % v if size == 1 else v

    def set_d(self, f, value, size):
        r = self.d(f)
        if size == 4:
            self.out("%s = %s;" % (r, value))
        else:
            m = "0xFFu" if size == 1 else "0xFFFFu"
            self.out("%s = (%s & ~%s) | ((%s) & %s);" % (r, r, m, value, m))

    # ---- addresses ----
    def sx16(self, w):
        return _hex(w | 0xFFFF0000 if w & 0x8000 else w) if isinstance(w, int) else "m68k_sx16(%s)" % w

    def index(self, w):
        if not isinstance(w, int):
            return "m68k_index(c, %s)" % w
        r = "c->%s[%d]" % ("a" if w & 0x8000 else "d", (w >> 12) & 7)
        disp = (w & 0xFF) - (0x100 if w & 0x80 else 0)
        return "%s + %s" % (r if w & 0x0800 else "m68k_sx16(%s)" % r, _hex(disp))

    def step(self, ea, size):
        """How far (An)+ and -(An) move; a byte through the stack pointer moves it by 2."""
        if size != 1:
            return str(size)
        return self.byte_step(ea.reg)

    # Small numbers in the opcode, written in when known. These three are the only places where the
    # interpreter's text and the recompiled code's differ by more than a number for a field.
    def byte_step(self, f):
        """2 for a7, 1 for the others."""
        v = self.known(f)
        return "(%s == 7 ? 2u : 1u)" % self.field(f) if v is None else "2" if v == 7 else "1"

    def one_to_eight(self, f):
        """ADDQ, SUBQ, shifts: 0 means 8."""
        v = self.known(f)
        return "(((%s - 1) & 7) + 1)" % self.field(f) if v is None else str(v or 8)

    def signed_byte(self, f):
        """MOVEQ and the short branches: a number from -128 to 127."""
        v = self.known(f)
        return "m68k_sx8(%s)" % self.field(f) if v is None else _hex(v - (0x100 if v & 0x80 else 0))

    def address(self, ea, size, idle_pre=True):
        """Works out an operand's address with the steps that takes; returns it as C."""
        m = ea.mode
        if m in (IND, POST):
            return self.temp(self.a(ea.reg), "ea")
        if m == PRE:
            if idle_pre:
                self.idle(2)
            self.out("%s -= %s;" % (self.a(ea.reg), self.step(ea, size)))
            return self.temp(self.a(ea.reg), "ea")
        if m == D16:
            return self.temp("%s + %s" % (self.a(ea.reg), self.sx16(self.take())), "ea")
        if m == IDX:
            v = self.temp("%s + %s" % (self.a(ea.reg), self.index(self.word(self.used + 1))), "ea")
            self.idle(2)
            self.take()
            return v
        if m == ABSW:
            return self.temp(self.sx16(self.take()), "ea")
        if m == ABSL:
            return self.temp(self.take_long(), "ea")
        base = self.at(2 + 2 * self.used)
        if m == PCD16:
            return self.temp("%s + %s" % (base, self.sx16(self.take())), "ea")
        if m == PCIDX:
            v = self.temp("%s + %s" % (base, self.index(self.word(self.used + 1))), "ea")
            self.idle(2)
            self.take()
            return v
        raise AssertionError(m)

    # ---- data accesses ----
    def check_even(self, addr, read, fpc, prog=False, undo=None, opcode=None):
        """fpc: the program counter to save, from the instruction's start; None: `addr` itself;
        False: the caller has checked already."""
        if fpc is False:
            return
        saved = addr if fpc is None else self.at(fpc)
        fc = "M68K_FC_PROG(c)" if prog else "M68K_FC_DATA(c)"
        self.out("if (m68k_odd(%s)) {" % addr)
        if undo:
            self.out("  " + undo)
        self.out("  m68k_address_error(c, %s, %s, %s, %d, %s);" % (opcode or self.opcode(), addr, fc, read, saved))
        self.leave()
        self.out("}")

    def opcode(self):
        return _hex(self.insn.op)

    def read(self, addr, size, fpc, prog=False, low_first=False, undo=None):
        fc = "M68K_FC_PROG(c)" if prog else "M68K_FC_DATA(c)"
        if size == 1:
            return self.temp("m68k_rd8(c, %s, %s)" % (addr, fc), "v")
        first = "%s + 2" % addr if low_first else addr
        self.check_even("(%s)" % first if low_first else addr, 1, fpc, prog, undo)
        if size == 2:
            return self.temp("m68k_rd16(c, %s, %s)" % (addr, fc), "v")
        if low_first:
            v = self.temp("m68k_rd16(c, %s + 2, %s)" % (addr, fc), "v")
            self.out("%s |= m68k_rd16(c, %s, %s) << 16;" % (v, addr, fc))
        else:
            v = self.temp("m68k_rd16(c, %s, %s) << 16" % (addr, fc), "v")
            self.out("%s |= m68k_rd16(c, %s + 2, %s);" % (v, addr, fc))
        return v

    def write(self, addr, value, size, fpc, low_first=False, undo=None, opcode=None):
        if size == 1:
            self.out("m68k_wr8(c, %s, %s);" % (addr, value))
            return
        self.check_even("(%s + 2)" % addr if size == 4 and low_first else addr, 0, fpc, undo=undo, opcode=opcode)
        if size == 2:
            self.out("m68k_wr16(c, %s, %s);" % (addr, value))
        elif low_first:
            self.out("m68k_wr16(c, %s + 2, %s);" % (addr, value))
            self.out("m68k_wr16(c, %s, (%s) >> 16);" % (addr, value))
        else:
            self.out("m68k_wr16(c, %s, (%s) >> 16);" % (addr, value))
            self.out("m68k_wr16(c, %s + 2, %s);" % (addr, value))

    def load(self, ea, size):
        """The value of a source operand, with all steps up to having it."""
        if ea.mode == DN:
            return self.d(ea.reg)
        if ea.mode == AN:
            return self.a(ea.reg)
        if ea.mode == IMM:
            return self.take_imm(size)
        return self.load_memory(ea, size)[1]

    def load_memory(self, ea, size):
        """(address, value) of an operand in memory. A byte's or word's (An)+ moves on before the
        read, a long's after it: visible when the read is an address error."""
        addr = self.address(ea, size)
        move = "%s += %s;" % (self.a(ea.reg), self.step(ea, size)) if ea.mode == POST else None
        if move and size != 4:
            self.out(move)
        fpc = 2 + 2 * self.used
        if ea.mode in (D16, IDX, PCD16, PCIDX):
            fpc -= 2
        elif ea.mode == PRE and size == 2:
            fpc += 2
        v = self.read(addr, size, fpc, ea.mode in PROGRAM_SPACE)
        if move and size == 4:
            self.out(move)
        return addr, v

    # ---- the stack and new places ----
    def target(self, disp):
        """Where a branch goes: 2 behind the instruction's start, plus its distance."""
        return self.temp("%s + %s" % (self.at(2), disp), "to")

    def push_long(self, value, fpc=None):
        self.out("c->a[7] -= 4;")
        self.write("c->a[7]", value, 4, 2 + 2 * self.used if fpc is None else fpc)

    def check_target(self, to, fpc, undo=None):
        self.check_even(to, 1, fpc, prog=True, undo=undo)

    def ret(self, name):
        if name == "RTS":
            to = self.read("c->a[7]", 4, 2)
            self.out("c->a[7] += 4;")
            self.jump(to, 2)
            return
        # RTR and RTE: the status word lies below the address
        self.check_even("c->a[7]", 1, 2)
        fc = "M68K_FC_DATA(c)"
        sr = self.temp("m68k_rd16(c, c->a[7], %s)" % fc, "sr")
        to = self.temp("m68k_rd16(c, c->a[7] + 2, %s) << 16" % fc, "to")
        self.out("%s |= m68k_rd16(c, c->a[7] + 4, %s);" % (to, fc))
        self.out("c->a[7] += 6;")
        self.out("%s(c, %s);" % ("m68k_set_ccr" if name == "RTR" else "m68k_set_sr", sr))
        self.jump(to, 2)

    def note_opcode(self):
        """Before an exception: ird is made right, since it is saved if the exception itself fails."""

    def exception(self, vector, k):
        self.note_opcode()
        self.out("m68k_exception(c, %s, %s);" % (vector, self.at(k)))
        self.leave()


BITS = {1: 8, 2: 16, 4: 32}


# ---- groups of instructions ------------------------------------------------------------------

def _modify(c, ea, size, op, long_dn_idle):
    """Read, change, write back. op(value) returns the new value as C (flags set on the way)."""
    if ea.mode == DN:
        r = c.temp(op(c.d(ea.reg)), "r")
        c.finish()
        if size == 4 and long_dn_idle:
            c.idle(long_dn_idle)
        c.set_d(ea.reg, r, size)
        return
    addr, v = c.load_memory(ea, size)
    c.out("(void)%s;" % v)  # some only read because the 68000 does
    r = c.temp(op(v), "r")
    c.finish()  # the next word comes before the result is written; a long goes low word first
    c.write(addr, r, size, 0, low_first=True)


def _alu(name, bits):
    """The two-operand operations: (source, destination) -> C text of the result."""
    return {
        "ADD": lambda s, d: "m68k_add_z(c, %s, %s, %d)" % (s, d, bits),
        "SUB": lambda s, d: "m68k_sub(c, %s, %s, %d)" % (s, d, bits),
        "AND": lambda s, d: "m68k_logic(c, (%s) & (%s), %d)" % (s, d, bits),
        "OR": lambda s, d: "m68k_logic(c, (%s) | (%s), %d)" % (s, d, bits),
        "EOR": lambda s, d: "m68k_logic(c, (%s) ^ (%s), %d)" % (s, d, bits),
    }[name]


def _two_operand(c, i):  # ADD SUB AND OR EOR
    op = _alu(i.name, BITS[i.size])
    if i.variant == "to_mem":
        _modify(c, i.dst, i.size, lambda v: op(c.d(i.rx), v), 4)
        return
    s = c.load(i.src, i.size)
    r = c.temp(op(s, c.d(i.rx)), "r")
    c.finish()
    if i.size == 4:
        c.idle(4 if i.src.mode in (DN, AN, IMM) else 2)
    c.set_d(i.rx, r, i.size)


def _immediate(c, i):  # ADDI SUBI ANDI ORI EORI CMPI
    if i.variant:  # to CCR, to SR
        if i.variant == "sr" and _privileged(c):
            return
        v = c.take_imm(i.size) if i.size == 1 else c.take_imm(2)
        op = {"ORI": "|", "ANDI": "&", "EORI": "^"}[i.name]
        c.idle(8)
        get, put = (("m68k_get_ccr", "m68k_set_ccr") if i.variant == "ccr" else ("m68k_get_sr", "m68k_set_sr"))
        c.out("%s(c, %s(c) %s %s);" % (put, get, op, v))
        c.refetch()  # the word read ahead may belong to the other mode's memory: read again
        c.finish()
        return
    v = c.take_imm(i.size)
    if i.name == "CMPI":
        if i.dst.mode == DN:
            c.out("m68k_cmp(c, %s, %s, %d);" % (v, c.d(i.dst.reg), BITS[i.size]))
            c.finish()
            if i.size == 4:
                c.idle(2)
        else:
            d = c.load(i.dst, i.size)
            c.out("m68k_cmp(c, %s, %s, %d);" % (v, d, BITS[i.size]))
            c.finish()
        return
    op = _alu({"ADDI": "ADD", "SUBI": "SUB", "ANDI": "AND", "ORI": "OR", "EORI": "EOR"}[i.name], BITS[i.size])
    _modify(c, i.dst, i.size, lambda d: op(v, d), 4)


def _quick(c, i):  # ADDQ SUBQ
    q = c.one_to_eight(i.data)
    if i.dst.mode == AN:  # an address register: all of it, whatever the size; no flags
        c.finish()
        c.idle(4)
        c.out("%s %s= %s;" % (c.a(i.dst.reg), "+" if i.name == "ADDQ" else "-", q))
        return
    op = _alu(i.name[:3], BITS[i.size])
    _modify(c, i.dst, i.size, lambda d: op(q, d), 4)


def _address_alu(c, i):  # ADDA SUBA CMPA
    s = c.load(i.src, i.size)
    if i.size == 2:
        s = "m68k_sx16(%s)" % s
    s = c.temp(s, "s")
    c.finish()
    if i.name == "CMPA":
        c.idle(2)
        c.out("m68k_cmp(c, %s, %s, 32);" % (s, c.a(i.rx)))
        return
    c.idle(4 if i.size == 2 or i.src.mode in (DN, AN, IMM) else 2)
    c.out("%s %s= %s;" % (c.a(i.rx), "+" if i.name == "ADDA" else "-", s))


def _cmp(c, i):
    s = c.load(i.src, i.size)
    c.out("m68k_cmp(c, %s, %s, %d);" % (s, c.d(i.rx), BITS[i.size]))
    c.finish()
    if i.size == 4:
        c.idle(2)


def _cmpm(c, i):
    vals = []
    for f in (i.ry, i.rx):
        r = c.a(f)
        step = c.byte_step(f) if i.size == 1 else str(i.size)
        ea = c.temp(r, "ea")
        # only the first register has moved (by a word) when its own read is an address error
        vals.append(c.read(ea, i.size, 4, undo="%s += 2;" % r if f is i.ry else None))
        c.out("%s += %s;" % (r, step))
    c.out("m68k_cmp(c, %s, %s, %d);" % (vals[0], vals[1], BITS[i.size]))
    c.finish()


def _extended(c, i):  # ADDX SUBX ABCD SBCD
    bits = BITS[i.size]
    op = {"ADDX": "m68k_addx(c, %%s, %%s, %d)" % bits, "SUBX": "m68k_subx(c, %%s, %%s, %d)" % bits,
          "ABCD": "m68k_abcd(c, %s, %s)", "SBCD": "m68k_sbcd(c, %s, %s)"}[i.name]
    if i.variant == "reg":
        r = c.temp(op % (c.d(i.ry), c.d(i.rx)), "r")
        c.finish()
        if i.size == 4:
            c.idle(4)
        elif i.name in ("ABCD", "SBCD"):
            c.idle(2)
        c.set_d(i.rx, r, i.size)
        return
    c.idle(2)
    vals = []
    for f in (i.ry, i.rx):
        reg = c.a(f)
        step = c.byte_step(f) if i.size == 1 else str(i.size)
        c.out("%s -= %s;" % (reg, step))
        ea = c.temp(reg, "ea")
        vals.append(c.read(ea, i.size, 4, low_first=i.size == 4,
                           undo="%s += 4;" % reg if i.size == 4 else None))
    r = c.temp(op % tuple(vals), "r")
    if i.size == 4:
        c.out("m68k_wr16(c, %s + 2, %s);" % (ea, r))
        c.finish()
        c.out("m68k_wr16(c, %s, %s >> 16);" % (ea, r))
    else:
        c.finish()
        c.write(ea, r, i.size, 0)


def _move(c, i):
    bits, src, dst = BITS[i.size], i.src, i.dst
    v = c.load(src, i.size)
    fpc = 4 + 2 * c.used
    if src.mode in (DN, AN):
        v = c.temp(v, "v")
    if i.name == "MOVEA":
        c.finish()
        c.out("%s = %s;" % (c.a(dst.reg), v if i.size == 4 else "m68k_sx16(%s)" % v))
        return
    flags = "m68k_logic_flags(c, %s, %d);" % (v, bits)
    # A long's flags are made in two halves around its writes. It only shows when the first write is
    # an address error: memory to memory, N is the low word's; from a register or a constant, the
    # flags are old altogether, or only V and C are.
    undo = None
    if i.size == 4 and src.mode not in (DN, AN, IMM) and dst.mode in (IND, POST, ABSL):
        undo = "c->n = (%s >> 15) & 1;" % v
    elif i.size == 4 and src.mode in (DN, AN, IMM) and dst.mode in (IND, POST):
        undo = "m68k_set_ccr(c, old_ccr);"
    elif i.size == 4 and src.mode in (DN, AN, IMM) and dst.mode in (D16, IDX):
        undo = "c->v = (old_ccr >> 1) & 1; c->c = old_ccr & 1;"
    if undo and "old_ccr" in undo:
        flags = "uint32_t old_ccr = m68k_get_ccr(c);\n" + flags
    if dst.mode == DN:
        c.out(flags)
        c.finish()
        c.set_d(dst.reg, v, i.size)
        return
    if dst.mode == PRE:  # np, then the write; a long goes low word first
        addr = c.temp("%s - %s" % (c.a(dst.reg), c.step(dst, i.size)), "ea")
        c.out(flags)
        c.finish()
        if i.size != 4:
            c.out("%s = %s;" % (c.a(dst.reg), addr))
        # (a word's write that fails saves the next opcode: the processor has moved on already)
        c.write(addr, v, i.size, fpc, low_first=True, undo=undo,
                opcode=c.next_opcode() if i.size == 2 else None)
        if i.size == 4:
            c.out("%s = %s;" % (c.a(dst.reg), addr))
        return
    if dst.mode == ABSL and src.mode not in (DN, AN, IMM):
        # the address's second word is still in the read-ahead when the write starts
        hi = c.take()
        lo = c.word(c.used + 1)
        addr = _hex(hi << 16 | lo) if isinstance(hi, int) else "%s << 16 | %s" % (hi, lo)
        addr = c.temp(addr, "ea")
        c.out(flags)
        c.write(addr, v, i.size, fpc, undo=undo)
        c.take()
        c.finish()
        return
    addr = c.address(dst, i.size)
    c.out(flags)
    c.write(addr, v, i.size, fpc + (2 if dst.mode == ABSL else 0), undo=undo)
    if dst.mode == POST:
        c.out("%s += %s;" % (c.a(dst.reg), c.step(dst, i.size)))
    c.finish()


def _one_operand(c, i):  # NEG NEGX NOT CLR
    bits = BITS[i.size]
    op = {"NEG": "m68k_sub(c, %%s, 0, %d)" % bits, "NEGX": "m68k_subx(c, %%s, 0, %d)" % bits,
          "NOT": "m68k_logic(c, ~(%%s), %d)" % bits, "CLR": "m68k_logic(c, 0u * (%%s), %d)" % bits}[i.name]
    _modify(c, i.dst, i.size, lambda v: op % v, 2)  # CLR reads what it clears, too


def _tst(c, i):
    v = c.load(i.dst, i.size)
    c.out("m68k_logic_flags(c, %s, %d);" % (v, BITS[i.size]))
    c.finish()


def _bit(c, i):  # BTST BCHG BCLR BSET
    n = c.d(i.rx) if i.variant == "reg" else c.take_imm(2)
    op = {"BCHG": "%s ^ %s", "BCLR": "%s & ~%s", "BSET": "%s | %s"}.get(i.name)
    if i.dst.mode == DN:
        b = c.temp("(%s) & 31" % n, "b")
        r = c.d(i.dst.reg)
        c.out("c->z = !((%s >> %s) & 1);" % (r, b))
        c.finish()
        if op is None:
            c.idle(2)
            return
        c.idle("%s < 16 ? %d : %d" % (b, 4 if i.name == "BCLR" else 2, 6 if i.name == "BCLR" else 4))
        c.out("%s = %s;" % (r, op % (r, "(1u << %s)" % b)))
        return
    if i.dst.mode == IMM:
        v = c.take_imm(1)
    else:
        addr, v = c.load_memory(i.dst, 1)
    b = c.temp("(%s) & 7" % n, "b")
    c.out("c->z = !((%s >> %s) & 1);" % (v, b))
    c.finish()
    if i.dst.mode == IMM:
        c.idle(2)
    if op is not None:
        c.write(addr, op % (v, "(1u << %s)" % b), 1, 0)


def _shift(c, i):
    fn = "m68k_%s(c, %%s, %%s, %d)" % (i.name.lower(), BITS[i.size])
    if i.variant == "mem":
        _modify(c, i.dst, 2, lambda v: fn % (v, "1"), 0)
        return
    if i.variant == "reg":
        n = c.temp("%s & 63" % c.d(i.rx), "n")
    else:
        n = c.temp(c.one_to_eight(i.data), "n")
    r = c.temp(fn % (c.d(i.ry), n), "r")
    c.finish()
    c.idle("%d + 2 * %s" % (4 if i.size == 4 else 2, n))
    c.set_d(i.ry, r, i.size)


def _multiply(c, i):
    s = c.temp("(%s) & 0xFFFFu" % c.load(i.src, 2), "s")
    d = c.d(i.rx)
    c.finish()
    if i.name == "MULU":
        c.idle("m68k_mulu_idle(%s)" % s)
        c.out("%s = (%s & 0xFFFFu) * %s;" % (d, d, s))
    else:
        c.idle("m68k_muls_idle(%s)" % s)
        c.out("%s = (uint32_t)((int32_t)(int16_t)%s * (int32_t)(int16_t)%s);" % (d, d, s))
    c.out("m68k_logic_flags(c, %s, 32);" % d)


def _divide(c, i):
    s = c.temp("(%s) & 0xFFFFu" % c.load(i.src, 2), "s")
    d = c.d(i.rx)
    c.out("if (%s == 0) {" % s)
    c.out("  c->n = c->z = c->v = c->c = 0;")
    c.idle(4)
    c.exception(5, 2 + 2 * c.used)
    c.out("}")
    if i.name == "DIVU":
        c.idle("m68k_divu_idle(%s, %s)" % (d, s))
        c.out("m68k_divu(c, &%s, %s);" % (d, s))
    else:
        c.idle("m68k_divs_idle(%s, %s)" % (d, s))
        c.out("m68k_divs(c, &%s, %s);" % (d, s))
    c.finish()


def _chk(c, i):
    s = c.temp("m68k_sx16(%s)" % c.load(i.src, 2), "s")
    d = c.temp("m68k_sx16(%s)" % c.d(i.rx), "v")
    c.out("m68k_chk_flags(c, %s, %s);" % (d, s))
    # too large is noticed first (as a subtraction whose overflow counts as "too large" too)
    c.out("if ((int32_t)%s > (int32_t)%s || (int32_t)(%s - %s) < -0x8000) {" % (d, s, d, s))
    c.idle(8)
    c.exception(6, 2 + 2 * c.used)
    c.out("}")
    c.out("if ((int32_t)%s < 0) {" % d)
    c.idle(10)
    c.exception(6, 2 + 2 * c.used)
    c.out("}")
    c.idle(6)
    c.finish()


def _control_address(c, i, extra):
    """LEA, PEA, JMP, JSR: an address, not its contents. extra: pauses for the indexed modes."""
    ea = i.src
    if ea.mode in (IDX, PCIDX):
        base = c.a(ea.reg) if ea.mode == IDX else c.at(2)
        v = c.temp("%s + %s" % (base, c.index(c.word(1))), "ea")
        c.idle(extra)
        return v, True
    return None, False


def _lea_pea(c, i):
    v, done = _control_address(c, i, 2)
    if done:
        c.take()
        c.idle(2)
    else:
        v = c.address(i.src, 4) if not (i.name == "PEA" and i.src.mode in (ABSW, ABSL)) else None
    if i.name == "LEA":
        c.finish()
        c.out("%s = %s;" % (c.a(i.rx), v))
        return
    if v is not None:
        c.finish()
        c.push_long(v)
        return
    # PEA with an absolute address pushes it before the last word is read ahead
    if i.src.mode == ABSW:
        v = c.temp(c.sx16(c.take()), "ea")
    else:
        v = c.temp(c.take_long(), "ea")
    c.push_long(v, 2 + 2 * c.used)
    c.finish()


def _jump(c, i):  # JMP JSR
    ea = i.src
    v, done = _control_address(c, i, 6)
    ret = 2
    if done:
        ret = 4
    elif ea.mode == IND:
        v = c.temp(c.a(ea.reg), "ea")
    elif ea.mode in (D16, PCD16, ABSW):
        base = {D16: lambda: c.a(ea.reg) + " + ", PCD16: lambda: c.at(2) + " + ", ABSW: lambda: ""}[ea.mode]()
        v = c.temp(base + c.sx16(c.word(1)), "ea")
        c.idle(2)
        ret = 4
    else:
        hi = c.take()
        lo = c.word(2)
        v = c.temp(_hex(hi << 16 | lo) if isinstance(hi, int) else "%s << 16 | %s" % (hi, lo), "ea")
        ret = 6
    if i.name == "JMP":
        c.jump(v)
        return
    c.jump(v, fpc=ret, push=c.at(ret))


def _branch(c, i):  # Bcc BRA BSR
    if i.size == 1:
        disp = c.signed_byte(i.data)
    else:
        disp = c.sx16(c.word(1))
    to = c.target(disp)
    if i.name == "BRA":
        c.idle(2)
        c.jump(to)
        return
    if i.name == "BSR":
        c.idle(2)
        c.push_long(c.at(2 if i.size == 1 else 4), 2)
        c.jump(to, fpc=None)
        return
    c.out("if %s {" % _paren(COND[i.cond]))
    c.idle(2)
    c.jump(to)
    c.out("}")
    c.idle(4)
    if i.size == 2:
        c.take()
    c.finish()


def _paren(t):
    return t if t.startswith("(") else "(%s)" % t


def _dbcc(c, i):
    r = c.d(i.ry)
    if i.cond != "T":
        to = c.target(c.sx16(c.word(1)))
        if i.cond != "F":
            c.out("if (!%s) {" % _paren(COND[i.cond]))
        c.idle(2)
        c.check_target(to, 4)  # before the counter is written back
        n = c.temp("(%s - 1) & 0xFFFFu" % r, "n")
        c.out("%s = (%s & 0xFFFF0000u) | %s;" % (r, r, n))
        c.out("if (%s != 0xFFFFu) {" % n)
        c.jump(to, fpc=False)
        c.out("}")
        c.wasted_fetch(to)  # the loop is over, but its first word has been asked for already
        if i.cond != "F":
            c.out("} else {")
            c.idle(4)
            c.out("}")
    else:
        c.idle(4)
    c.out("(void)%s;" % c.take())
    c.finish()


def _scc(c, i):
    cond = COND[i.cond]
    if i.dst.mode == DN:
        t = c.temp("%s ? 0xFFu : 0u" % cond, "r")
        c.finish()
        if i.cond != "F":
            c.idle("%s ? 2 : 0" % t)
        c.set_d(i.dst.reg, t, 1)
        return
    _modify(c, i.dst, 1, lambda v: "%s ? 0xFFu : 0u" % cond, 0)


def _movem(c, i):
    mask = c.take()
    known = isinstance(mask, int)
    if i.variant == "to_mem":
        ea = i.dst
        if ea.mode == PRE:  # downwards, a7 first; the mask is the other way round
            v = c.var(c.a(ea.reg), "p")
            regs = [("c->a[%d]" % (7 - k) if k < 8 else "c->d[%d]" % (15 - k)) for k in range(16)]
            for k in range(16):
                if known and not mask >> k & 1:
                    continue
                c.out("%s{" % ("" if known else "if (%s >> %d & 1) " % (mask, k)))
                c.check_even("(%s - 2)" % v, 0, 4 + 2 * c.used)
                c.out("m68k_wr16(c, %s - 2, %s);" % (v, regs[k]))
                if i.size == 4:
                    c.out("m68k_wr16(c, %s - 4, %s >> 16);" % (v, regs[k]))
                c.out("%s -= %d;" % (v, i.size))
                c.out("}")
            c.out("%s = %s;" % (c.a(ea.reg), v))
            c.finish()
            return
        v = c.var(c.address(ea, i.size), "p")
        for k in range(16):
            if known and not mask >> k & 1:
                continue
            r = "c->%s[%d]" % ("a" if k > 7 else "d", k & 7)
            c.out("%s{" % ("" if known else "if (%s >> %d & 1) " % (mask, k)))
            c.write(v, r, i.size, 4 + 2 * c.used)
            c.out("%s += %d;" % (v, i.size))
            c.out("}")
        c.finish()
        return
    ea = i.src
    prog = ea.mode in PROGRAM_SPACE
    v = c.var(c.address(ea, i.size), "p")
    for k in range(16):
        if known and not mask >> k & 1:
            continue
        r = "c->%s[%d]" % ("a" if k > 7 else "d", k & 7)
        c.out("%s{" % ("" if known else "if (%s >> %d & 1) " % (mask, k)))
        t = c.read(v, i.size, 4 + 2 * c.used, prog)
        c.out("%s = %s;" % (r, t if i.size == 4 else "m68k_sx16(%s)" % t))
        c.out("%s += %d;" % (v, i.size))
        c.out("}")
    # one word more is read than asked for
    c.check_even(v, 1, 4 + 2 * c.used, prog)
    c.out("(void)m68k_rd16(c, %s, %s);" % (v, "M68K_FC_PROG(c)" if prog else "M68K_FC_DATA(c)"))
    if ea.mode == POST:
        c.out("%s = %s;" % (c.a(ea.reg), v))
    c.finish()


def _movep(c, i):  # every other byte: for 8-bit chips on the 16-bit bus
    v = c.temp("%s + %s" % (c.a(i.ry), c.sx16(c.take())), "ea")
    r, n = c.d(i.rx), i.size
    if i.variant == "to_mem":
        for k in range(n):
            c.out("m68k_wr8(c, %s + %d, %s >> %d);" % (v, 2 * k, r, 8 * (n - 1 - k)))
        c.finish()
        return
    t = c.var("0")
    for k in range(n):
        c.out("%s = %s << 8 | m68k_rd8(c, %s + %d, M68K_FC_DATA(c));" % (t, t, v, 2 * k))
    c.finish()
    c.set_d(i.rx, t, n)


def _privileged(c):
    """An instruction for supervisor mode only. The check is code; nothing is skipped."""
    c.out("if (!c->s) {")
    c.idle(4)
    c.exception(8, 0)
    c.out("}")
    return False


def _system(c, i):
    n = i.name
    if n == "NOP":
        c.finish()
    elif n == "MOVEQ":
        c.out("%s = %s;" % (c.d(i.rx), c.signed_byte(i.data)))
        c.out("m68k_logic_flags(c, %s, 32);" % c.d(i.rx))
        c.finish()
    elif n == "SWAP":
        r = c.d(i.ry)
        c.out("%s = %s >> 16 | %s << 16;" % (r, r, r))
        c.out("m68k_logic_flags(c, %s, 32);" % r)
        c.finish()
    elif n == "EXT":
        r = c.d(i.ry)
        c.set_d(i.ry, "m68k_sx8(%s)" % r if i.size == 2 else "m68k_sx16(%s)" % r, i.size)
        c.out("m68k_logic_flags(c, %s, %d);" % (r, BITS[i.size]))
        c.finish()
    elif n == "EXG":
        x = c.d(i.rx) if i.variant != "aa" else c.a(i.rx)
        y = c.d(i.ry) if i.variant == "dd" else c.a(i.ry)
        c.finish()
        c.idle(2)
        t = c.temp(x)
        c.out("%s = %s;" % (x, y))
        c.out("%s = %s;" % (y, t))
    elif n == "NBCD":
        if i.dst.mode == DN:
            r = c.temp("m68k_sbcd(c, %s, 0)" % c.d(i.dst.reg), "r")
            c.finish()
            c.idle(2)
            c.set_d(i.dst.reg, r, 1)
        else:
            _modify(c, i.dst, 1, lambda v: "m68k_sbcd(c, %s, 0)" % v, 0)
    elif n == "TAS":
        if i.dst.mode == DN:
            r = c.d(i.dst.reg)
            c.out("m68k_logic_flags(c, %s, 8);" % r)
            c.out("%s |= 0x80u;" % r)
        else:
            addr = c.address(i.dst, 1)
            if i.dst.mode == POST:
                c.out("%s += %s;" % (c.a(i.dst.reg), c.step(i.dst, 1)))
            v = c.temp("M68K_TAS(c, M68K_BUS(%s), M68K_FC_DATA(c))" % addr, "v")
            c.out("c->cycles += 10;")
            c.out("m68k_logic_flags(c, %s, 8);" % v)
        c.finish()
    elif n == "MOVE_FROM_SR":
        if i.dst.mode == DN:
            c.finish()
            c.idle(2)
            c.set_d(i.dst.reg, "m68k_get_sr(c)", 2)
        else:
            _modify(c, i.dst, 2, lambda v: "m68k_get_sr(c)", 0)
    elif n in ("MOVE_TO_CCR", "MOVE_TO_SR"):
        if n == "MOVE_TO_SR":
            _privileged(c)
        v = c.temp(c.load(i.src, 2), "v")
        c.idle(4)
        c.out("%s(c, %s);" % ("m68k_set_ccr" if n == "MOVE_TO_CCR" else "m68k_set_sr", v))
        c.refetch()
        c.finish()
    elif n == "MOVE_USP":
        _privileged(c)
        x, y = c.a(i.ry), "c->other_sp"
        c.out("%s = %s;" % ((y, x) if i.variant == "to_usp" else (x, y)))
        c.finish()
    elif n == "LINK":
        disp = c.sx16(c.take())
        r = c.a(i.ry)
        t = c.temp("c->a[7] - 4", "sp")
        c.check_even(t, 0, 2 + 2 * c.used)
        c.out("m68k_wr16(c, %s, %s >> 16);" % (t, r))  # LINK A7 stores a7 as it was
        c.out("m68k_wr16(c, %s + 2, %s);" % (t, r))
        c.out("%s = %s;" % (r, t))
        c.out("c->a[7] = %s + %s;" % (t, disp))
        c.finish()
    elif n == "UNLK":
        r = c.a(i.ry)
        t = c.temp(r, "sp")
        v = c.read(t, 4, 4)
        c.out("c->a[7] = %s + 4;" % t)
        c.out("%s = %s;" % (r, v))
        c.finish()
    elif n == "TRAP":
        c.idle(4)
        c.exception("32 + %s" % c.field(i.data), 2)
    elif n == "TRAPV":
        c.finish()
        c.out("if (c->v) {")
        c.exception(7, 2)
        c.out("}")
    elif n == "ILLEGAL":
        c.idle(4)
        c.exception(4, 0)
    elif n in ("LINE_A", "LINE_F"):
        c.idle(4)
        c.exception(10 if n == "LINE_A" else 11, 0)
    elif n == "RESET":
        _privileged(c)
        c.idle(4)
        c.out("M68K_RESET_LINE(c);")
        c.idle(124)
        c.finish()
    elif n == "STOP":
        _privileged(c)
        c.stop()
    elif n in ("RTS", "RTR", "RTE"):
        if n == "RTE":
            _privileged(c)
        c.ret(n)
    else:
        raise AssertionError(n)


_TABLE = {
    **dict.fromkeys(("ADD", "SUB", "AND", "OR", "EOR"), _two_operand),
    **dict.fromkeys(("ADDI", "SUBI", "ANDI", "ORI", "EORI", "CMPI"), _immediate),
    **dict.fromkeys(("ADDQ", "SUBQ"), _quick),
    **dict.fromkeys(("ADDA", "SUBA", "CMPA"), _address_alu),
    **dict.fromkeys(("ADDX", "SUBX", "ABCD", "SBCD"), _extended),
    **dict.fromkeys(("MOVE", "MOVEA"), _move),
    **dict.fromkeys(("NEG", "NEGX", "NOT", "CLR"), _one_operand),
    **dict.fromkeys(("BTST", "BCHG", "BCLR", "BSET"), _bit),
    **dict.fromkeys(("ASL", "ASR", "LSL", "LSR", "ROL", "ROR", "ROXL", "ROXR"), _shift),
    **dict.fromkeys(("MULU", "MULS"), _multiply),
    **dict.fromkeys(("DIVU", "DIVS"), _divide),
    **dict.fromkeys(("LEA", "PEA"), _lea_pea),
    **dict.fromkeys(("JMP", "JSR"), _jump),
    **dict.fromkeys(("Bcc", "BRA", "BSR"), _branch),
    "CMP": _cmp, "CMPM": _cmpm, "TST": _tst, "CHK": _chk, "DBcc": _dbcc, "Scc": _scc,
    "MOVEM": _movem, "MOVEP": _movep,
}


def emit(insn, ctx):
    """Writes what `insn` does into ctx.lines."""
    _TABLE.get(insn.name, _system)(ctx, insn)
