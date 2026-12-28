# SPDX-License-Identifier: GPL-3.0-or-later
"""What every V810 instruction does, once, as C: emit(insn, ctx).

The same text serves two users. The interpreter's context (gen_interp.py) takes register numbers
and constants out of the instruction while running; the recompiler's (emit_blocks.py) writes them
in as numbers. So the interpreter and recompiled code can't disagree about an instruction, and
either can take over between any two.

The arithmetic itself is in runtime/v810/v810_ops.h. Register 0 always reads as 0: contexts drop
what is written to it.
"""

if __package__:
    from . import isa
else:
    import isa

COND = ("c->ov", "c->cy", "c->z", "(c->cy | c->z)", "c->s", "1", "(c->s ^ c->ov)", "((c->s ^ c->ov) | c->z)",
        "!c->ov", "!c->cy", "!c->z", "!(c->cy | c->z)", "!c->s", "0", "!(c->s ^ c->ov)", "!((c->s ^ c->ov) | c->z)")

# name -> v810_ops.h function of (reg2, reg1 or constant) that gives reg2's new value and sets flags
TWO = {"ADD": "v810_add", "ADDI": "v810_add", "SUB": "v810_sub", "SHL": "v810_shl", "SHR": "v810_shr", "SAR": "v810_sar",
       "MUL": "v810_mul", "MULU": "v810_mulu"}
LOGIC = {"OR": "|", "AND": "&", "XOR": "^", "ORI": "|", "ANDI": "&", "XORI": "^"}
FLOAT = {"ADDF.S": "v810_addf", "SUBF.S": "v810_subf", "MULF.S": "v810_mulf", "DIVF.S": "v810_divf",
         "CVT.WS": "v810_cvt_ws", "CVT.SW": "v810_cvt_sw", "TRNC.SW": "v810_trnc_sw"}
LOAD = {"LD.B": "(uint32_t)(int32_t)(int8_t)V810_RD8(c, %s)", "LD.H": "(uint32_t)(int32_t)(int16_t)V810_RD16(c, %s & ~1u)",
        "LD.W": "V810_RD32(c, %s & ~3u)", "IN.B": "(uint8_t)V810_IN8(c, %s)", "IN.H": "(uint16_t)V810_IN16(c, %s & ~1u)",
        "IN.W": "V810_IN32(c, %s & ~3u)"}
SIZE = {"B": 1, "H": 2, "W": 4}  # bytes moved by a load, store, IN or OUT, by its name's last letter
STORE = {"ST.B": "V810_WR8(c, %s, (uint8_t)%s);", "ST.H": "V810_WR16(c, %s & ~1u, (uint16_t)%s);",
         "ST.W": "V810_WR32(c, %s & ~3u, %s);", "OUT.B": "V810_OUT8(c, %s, (uint8_t)%s);",
         "OUT.H": "V810_OUT16(c, %s & ~1u, (uint16_t)%s);", "OUT.W": "V810_OUT32(c, %s & ~3u, %s);"}


class Ctx:
    """Collects the C lines of one instruction. The two users say how the parts below look."""

    def __init__(self, insn):
        self.insn, self.lines = insn, []

    def reg1(self):              # the register's value
        raise NotImplementedError

    def reg2(self):
        raise NotImplementedError

    def set_reg2(self, expr):
        raise NotImplementedError

    def set_reg(self, n, expr):  # a register the instruction names by itself
        self.out("c->r[%d] = %s;" % (n, expr))

    def imm(self):               # the constant
        raise NotImplementedError

    def here(self):              # this instruction's address
        raise NotImplementedError

    def after(self):             # the next one's
        raise NotImplementedError

    def target(self):            # here + the branch distance
        raise NotImplementedError

    def next(self):              # go on behind this instruction
        raise NotImplementedError

    def jump(self, to):          # go on there
        raise NotImplementedError

    def leave(self):             # c->pc is set (or nothing is known): get out
        raise NotImplementedError

    def out(self, text):
        self.lines.append(text)

    def time(self, what):
        self.out("v810_time(c, V810_T_%s);" % what)

    def time_long(self, what):   # multiplication, division and the float group: a load behind it waits less
        self.out("v810_time_long(c, V810_T_%s);" % what)

    def time_jump(self, to):     # a jump taken, to `to` (one more clock to a word's second half, cache on)
        self.out("v810_time_jump(c, %s);" % to)


def emit(insn, x):
    name = insn.name
    operand = x.imm() if insn.kind in ("s5", "u5", "s16", "u16") else x.reg1()

    if name == "MOV":
        x.time("ONE")
        x.set_reg2(operand)
    elif name in ("MOVEA", "MOVHI"):
        x.time("ONE")
        x.set_reg2("%s + %s" % (x.reg1(), operand if name == "MOVEA" else "(%s << 16)" % operand))
    elif name in TWO:
        x.time_long("MUL") if name.startswith("MUL") else x.time("ONE")
        x.set_reg2("%s(c, %s, %s)" % (TWO[name], x.reg1() if name == "ADDI" else x.reg2(), operand))
    elif name in LOGIC:
        x.time("ONE")
        x.set_reg2("v810_logic(c, %s %s %s)" % (x.reg1() if name.endswith("I") else x.reg2(), LOGIC[name], operand))
    elif name == "NOT":
        x.time("ONE")
        x.set_reg2("v810_logic(c, ~%s)" % operand)
    elif name == "CMP":
        x.time("ONE")
        x.out("(void)v810_sub(c, %s, %s);" % (x.reg2(), operand))
    elif name in ("DIV", "DIVU"):
        x.out("uint32_t divisor = %s;" % operand)
        x.out("if (divisor == 0) {")
        x.out("    v810_raise(c, 0xFF80, 0xFFFFFF80u, %s);" % x.here())
        x.leave()
        x.out("}")
        x.time_long(name)
        x.set_reg2("v810_%s(c, %s, divisor)" % (name.lower(), x.reg2()))
    elif name == "SETF":
        x.time("ONE")
        x.set_reg2("v810_condition(c, %s)" % operand)

    elif name == "Bcond":
        if insn.cond == 13:  # never: the V810's NOP
            x.time("ONE")
        elif insn.cond == 5:
            x.time_jump(x.target())
            return x.jump(x.target())
        else:
            x.out("if (%s) {" % COND[insn.cond])
            x.time_jump(x.target())
            x.jump(x.target())
            x.out("}")
            x.time("ONE")
    elif name in ("JR", "JAL"):
        x.time_jump(x.target())
        if name == "JAL":
            x.set_reg(31, x.after())
        return x.jump(x.target())
    elif name == "JMP":
        x.out("uint32_t to = %s & ~1u;" % operand)
        x.time_jump("to")
        return x.jump("to")

    elif name in LOAD:
        x.out("uint32_t v = %s;" % (LOAD[name] % ("(%s + %s)" % (x.reg1(), operand))))
        x.out("v810_time_%s(c, %d);" % ("in" if name.startswith("IN") else "load", SIZE[name[-1]]))
        x.set_reg2("v")
    elif name in STORE:
        x.out(STORE[name] % ("(%s + %s)" % (x.reg1(), operand), x.reg2()))
        x.out("v810_time_%s(c, %d);" % ("out" if name.startswith("OUT") else "store", SIZE[name[-1]]))
    elif name == "CAXI":  # compare and exchange, in one go as far as anybody else on the bus can tell
        x.out("uint32_t at = (%s + %s) & ~3u;" % (x.reg1(), operand))
        x.out("uint32_t v = V810_RD32(c, at);")
        x.out("(void)v810_sub(c, %s, v);" % x.reg2())
        x.out("V810_WR32(c, at, c->z ? c->r[30] : v);")
        x.time("CAXI")
        x.set_reg2("v")

    elif name == "CMPF.S":
        x.time_long("CMPF")
        _float(x, "v810_cmpf(c, %s, %s)" % (x.reg2(), operand), None)
    elif name in FLOAT:
        x.time_long(FLOAT[name][5:].upper())
        x.out("uint32_t v = 0;")
        args = operand if name in ("CVT.WS", "CVT.SW", "TRNC.SW") else "%s, %s" % (x.reg2(), operand)
        _float(x, "%s(c, %s, &v)" % (FLOAT[name], args), "v")

    elif name in isa.BIT_STRINGS.values():
        # One word of the string per round; an interrupt between two rounds comes back to this
        # instruction, whose registers say how far it had come.
        n = {v: k for k, v in isa.BIT_STRINGS.items()}[name]
        x.out("if (!v810_%s(c, %d)) {" % ("search" if n < 8 else "bits", n))
        x.jump(x.here())
        x.out("}")
    elif name == "XB":  # XB, XH, REV and MPYHW belong to the float group (Beetle's FPP): "long" behind them
        x.time_long("XB")
        x.out("uint32_t v = %s;" % x.reg2())
        x.set_reg2("(v & 0xFFFF0000u) | (v >> 8 & 0xFF) | (v & 0xFF) << 8")
    elif name == "XH":
        x.time_long("XH")
        x.out("uint32_t v = %s;" % x.reg2())
        x.set_reg2("v >> 16 | v << 16")
    elif name == "REV":
        x.time_long("REV")
        x.set_reg2("v810_reverse(%s)" % operand)
    elif name == "MPYHW":
        x.time_long("MPYHW")
        x.set_reg2("%s * ((%s & 0x1FFFFu) ^ 0x10000u) - (%s << 16)" % (x.reg2(), operand, x.reg2()))

    elif name in ("CLI", "SEI"):
        x.time("MASK")
        x.out("c->psw %s;" % ("&= ~V810_ID" if name == "CLI" else "|= V810_ID"))
    elif name == "LDSR":
        x.time("SYSREG")
        x.out("v810_ldsr(c, %s, %s);" % (operand, x.reg2()))
    elif name == "STSR":
        x.time("SYSREG")
        x.set_reg2("v810_stsr(c, %s)" % operand)
    elif name == "TRAP":
        x.time("TRAP")
        x.out("v810_raise(c, 0xFFA0u + %s, 0xFFFFFFA0u + (%s & 16u), %s);" % (operand, operand, x.after()))
        return x.leave()
    elif name == "RETI":
        x.time("RETI")
        x.out("v810_reti(c);")
        return x.leave()
    elif name == "HALT":
        x.time("ONE")
        x.out("c->halted = 1;")
        x.out("c->halt_wait = 0;")  # it stops when the console says so (V810_HALT_STOPS)
        x.out("c->pc = %s;" % x.after())
        return x.leave()
    else:
        assert name == "ILLEGAL", name
        x.out("v810_raise(c, 0xFF90, 0xFFFFFF90u, %s);" % x.here())
        return x.leave()
    x.next()


def _float(x, call, result):
    """A float instruction: `call` gives 0, or the code of the exception it ends in."""
    x.out("uint32_t code = %s;" % call)
    x.out("if (code) {")
    if result:  # an overflow leaves a result behind, the other faults don't
        x.out("    if (code == 0xFF64) {")
        x.set_reg2(result)
        x.out("    }")
    x.out("    v810_raise(c, code, 0xFFFFFF60u, %s);" % x.here())
    x.leave()
    x.out("}")
    if result:
        x.set_reg2(result)
