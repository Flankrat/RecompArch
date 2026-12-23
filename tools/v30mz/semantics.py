# SPDX-License-Identifier: GPL-3.0-or-later
"""What every V30MZ instruction does, once, as C: emit(op, ctx).

The same text serves two users. The interpreter's context (gen_interp.py) reads the bytes behind the opcode while
running; the recompiler's (emit_blocks.py) knows them and writes numbers. So the two can't disagree about an
instruction, and either can take over between any two. The order of idle clocks, program bytes and accesses is part
of it: it decides when each access happens.

Rewritten for RecompArch (Dec 2026, by Claude Opus 5.6 for Flankrat) from Core/WS/WsCpu.cpp of MesenCE
(https://github.com/nesdev-org/MesenCE, commit b21adf2), Copyright (C) 2014-2026 Sour, 2026 contributors,
GPL-3.0-or-later. The arithmetic, runtime/v30mz/v30mz_ops.h, and the results the manual leaves open follow it too.
"""

ES, CS, SS, DS = range(4)
AX, CX, DX, BX, SP, BP, SI, DI = ("c->r[%d]" % n for n in range(8))
COND = ("c->of", "!c->of", "c->cf", "!c->cf", "c->zf", "!c->zf", "(c->cf | c->zf)", "!(c->cf | c->zf)", "c->sf", "!c->sf",
        "c->pf", "!c->pf", "(c->sf ^ c->of)", "!(c->sf ^ c->of)", "((c->sf ^ c->of) | c->zf)", "!((c->sf ^ c->of) | c->zf)")
STRINGS = {0x6C: "INS", 0x6E: "OUTS", 0xA4: "MOVS", 0xA6: "CMPS", 0xAA: "STOS", 0xAC: "LODS", 0xAE: "SCAS"}


class Ctx:
    """Collects the C lines of one instruction. The two users say how the parts below look."""

    def __init__(self):
        self.lines = []

    def out(self, text):
        self.lines.append(text)

    def idle(self, n):
        self.out("v30_idle(c, %d);" % n)

    def byte(self, name):         # declares `name`: the next byte of the instruction
        raise NotImplementedError

    def word(self, name):
        raise NotImplementedError

    def modrm(self):              # declares m, seg, off: operand and its address
        raise NotImplementedError

    def odd_address(self):        # seg, off of LEA and its like
        raise NotImplementedError

    def fields(self):             # which of eight instructions it can be: all, or the one it is
        raise NotImplementedError

    def segment(self, usual):     # with the segment prefix
        raise NotImplementedError

    def rep(self):
        raise NotImplementedError

    def ip(self):                 # the offset behind the bytes read so far
        raise NotImplementedError

    def set_ip(self):             # c->ip = that, before something that saves it
        raise NotImplementedError

    def jump(self, to, distance=None):  # near: to an offset, or so far from ip()
        raise NotImplementedError

    def leave(self):              # c->ip is set: get out
        raise NotImplementedError

    def next(self):               # go on behind this instruction, but by way of the dispatcher
        raise NotImplementedError

    def again(self):              # another round of a repeated instruction
        raise NotImplementedError


def _alu(x, kind, bits, a, b, store):
    """store(text) writes the result; CMP has none."""
    call = {0: "v30_add(c, %s, %s, 0, %d)", 1: "v30_logic(c, %s | %s, %d)", 2: "v30_add(c, %s, %s, c->cf, %d)",
            3: "v30_sub(c, %s, %s, c->cf, %d)", 4: "v30_logic(c, %s & %s, %d)", 5: "v30_sub(c, %s, %s, 0, %d)",
            6: "v30_logic(c, %s ^ %s, %d)", 7: "v30_sub(c, %s, %s, 0, %d)"}[kind] % (a, b, bits)
    if kind == 7:
        x.out("(void)%s;" % call)
    else:
        store(call)


def _rm(bits):
    return "v30_rm%d(c, m, seg, off)" % bits


def _set_rm(x, bits, value):
    x.out("v30_set_rm%d(c, m, seg, off, %s);" % (bits, value))


def _reg(bits, n="(m >> 3 & 7)"):
    return "v30_get8(c, %s)" % n if bits == 8 else "c->r[%s]" % n


def _set_reg(x, bits, value, n="(m >> 3 & 7)"):
    x.out("v30_set8(c, %s, %s);" % (n, value) if bits == 8 else "c->r[%s] = (uint16_t)(%s);" % (n, value))


def _signed(name, bits):
    return "(uint32_t)(int32_t)(int%d_t)%s" % (bits, name)


def _interrupt(x, number):
    x.set_ip()
    x.out("v30_interrupt(c, %s);" % number)
    x.leave()


def _fields(x, one):
    """one(field) for the instruction it is, or a switch over all eight."""
    which = x.fields()
    if len(which) == 1:
        one(which[0])
        return
    x.out("switch (m >> 3 & 7) {")
    for f in which:
        x.out("case %d: {" % f)
        one(f)
        x.out("} break;")
    x.out("}")


def emit(op, x):
    bits = 16 if op & 1 else 8

    if op < 0x40 and op & 7 < 6:
        kind = op >> 3
        x.idle(1)
        if op & 4:
            x.word("k") if op & 1 else x.byte("k")
            _alu(x, kind, bits, _reg(bits, "0"), "k", lambda v: _set_reg(x, bits, v, "0"))
        else:
            x.modrm()
            x.out("uint32_t a = %s;" % (_reg(bits) if op & 2 else _rm(bits)))
            x.out("uint32_t b = %s;" % (_rm(bits) if op & 2 else _reg(bits)))
            _alu(x, kind, bits, "a", "b", lambda v: _set_reg(x, bits, v) if op & 2 else _set_rm(x, bits, v))
    elif op in (0x06, 0x0E, 0x16, 0x1E):
        x.idle(1)
        x.out("v30_push(c, c->s[%d]);" % (op >> 3))
    elif op in (0x07, 0x17, 0x1F):
        x.idle(2)
        x.out("c->s[%d] = (uint16_t)v30_pop(c);" % (op >> 3))
        if op == 0x17:
            x.out("v30_quiet(c, 1);")
    elif op in (0x27, 0x2F):
        x.idle(10 if op == 0x27 else 11)
        x.out("v30_decimal(c, %d);" % (op == 0x2F))
    elif op in (0x37, 0x3F):
        x.idle(9)
        x.out("v30_ascii(c, %d);" % (op == 0x3F))

    elif op == 0x90 or op in (0x0F, 0xF1) or 0x63 <= op <= 0x67:  # NOP, and what means nothing
        x.idle(1)
    elif 0x40 <= op < 0x50:
        x.idle(1)
        r = "c->r[%d]" % (op & 7)
        x.out("%s = (uint16_t)v30_%s(c, %s, 16);" % (r, "dec" if op & 8 else "inc", r))
    elif 0x50 <= op < 0x58:
        # PUSH SP saves what SP is afterwards
        x.out("v30_push(c, %s);" % ("(uint16_t)(%s - 2)" % SP if op == 0x54 else "c->r[%d]" % (op & 7)))
    elif 0x58 <= op < 0x60:
        x.out("{ uint32_t v = v30_pop(c); c->r[%d] = (uint16_t)v; }" % (op & 7))
    elif op == 0x60:
        x.idle(1)
        x.out("uint32_t was = %s;" % SP)
        for n in range(8):
            x.out("v30_push(c, %s);" % ("was" if n == 4 else "c->r[%d]" % n))
    elif op == 0x61:
        x.idle(1)
        for n in (7, 6, 5, 4, 3, 2, 1, 0):
            x.out("(void)v30_pop(c);" if n == 4 else "{ uint32_t v = v30_pop(c); c->r[%d] = (uint16_t)v; }" % n)
    elif op == 0x62:  # BOUND
        x.idle(12)
        x.modrm()
        x.out("int32_t low = (int16_t)%s;" % _rm(16))
        x.out("off = (off + 2) & 0xFFFF;")
        x.out("int32_t high = (int16_t)%s;" % _rm(16))
        x.out("int32_t v = (int16_t)c->r[m >> 3 & 7];")
        x.out("if (v < low || v > high) {")
        x.idle(3)
        _interrupt(x, 5)
        x.out("}")
    elif op == 0x68:
        x.word("k")
        x.out("v30_push(c, k);")
    elif op == 0x6A:
        x.byte("k")
        x.out("v30_push(c, %s & 0xFFFF);" % _signed("k", 8))
    elif op in (0x69, 0x6B):
        x.idle(3)
        x.modrm()
        x.word("k") if op == 0x69 else x.byte("k")
        x.out("uint32_t v = %s;" % _rm(16))
        _set_reg(x, 16, "v30_muls(c, %s & 0xFFFF, v, 16)" % ("k" if op == 0x69 else _signed("k", 8)))

    elif op & 0xFE in STRINGS and op not in (0xA8, 0xA9):
        x.out("if (v30_string(c, V30_%s, %s, %s, %d)) {" % (STRINGS[op & 0xFE], x.segment(DS), x.rep(), bits))
        x.again()
        x.out("}")
    elif 0x70 <= op <= 0x7F or op in (0xE3, 0xEB):
        x.idle(1)
        x.byte("d")
        if op != 0xEB:
            x.out("if (%s) {" % ("%s == 0" % CX if op == 0xE3 else COND[op & 15]))
        x.idle(2)
        x.jump("%s + %s" % (x.ip(), _signed("d", 8)), "d8")
        if op != 0xEB:
            x.out("}")

    elif 0x80 <= op < 0x84:
        x.idle(1)
        x.modrm()
        x.out("uint32_t a = %s;" % _rm(bits))
        x.word("k") if op == 0x81 else x.byte("k")
        if op == 0x83:
            x.out("uint32_t b = %s & 0xFFFF;" % _signed("k", 8))
        _fields(x, lambda f: _alu(x, f, bits, "a", "b" if op == 0x83 else "k", lambda v: _set_rm(x, bits, v)))
    elif op in (0x84, 0x85):
        x.idle(1)
        x.modrm()
        x.out("(void)v30_logic(c, %s & %s, %d);" % (_rm(bits), _reg(bits), bits))
    elif op in (0x86, 0x87):
        x.idle(3)
        x.modrm()
        x.out("uint32_t a = %s;" % _rm(bits))
        x.out("uint32_t b = %s;" % _reg(bits))
        _set_reg(x, bits, "a")
        _set_rm(x, bits, "b")
    elif 0x88 <= op < 0x8C:
        x.modrm()
        x.out("if (m >> 6 == 3) v30_idle(c, 1);")
        _set_reg(x, bits, _rm(bits)) if op & 2 else _set_rm(x, bits, _reg(bits))
    elif op == 0x8C:
        x.idle(1)
        x.modrm()
        _set_rm(x, 16, "c->s[m >> 3 & 3]")
    elif op == 0x8E:
        x.idle(2)
        x.modrm()
        x.out("c->s[m >> 3 & 3] = (uint16_t)%s;" % _rm(16))
        x.out("if ((m >> 3 & 7) == 2) v30_quiet(c, 1);")
        x.next()  # CS may be another one now
    elif op == 0x8D:
        x.idle(1)
        x.modrm()
        x.odd_address()
        x.out("(void)seg;")
        _set_reg(x, 16, "off")
    elif op == 0x8F:
        x.idle(1)
        x.modrm()
        x.out("uint32_t v = v30_pop(c);")
        _set_rm(x, 16, "v")
    elif 0x91 <= op < 0x98:
        x.idle(3)
        x.out("uint16_t v = %s;" % AX)
        x.out("%s = c->r[%d];" % (AX, op & 7))
        x.out("c->r[%d] = v;" % (op & 7))
    elif op == 0x98:
        x.idle(1)
        x.out("%s = (uint16_t)(int16_t)(int8_t)%s;" % (AX, AX))
    elif op == 0x99:
        x.idle(1)
        x.out("%s = (uint16_t)(%s >> 15 ? 0xFFFF : 0);" % (DX, AX))
    elif op == 0x9A:
        x.word("to")
        x.word("segment")
        x.out("v30_push(c, c->s[%d]);" % CS)
        x.out("v30_push(c, %s);" % x.ip())
        x.idle(6)
        x.out("v30_far(c, segment, to);")
        x.leave()
    elif op == 0x9B:
        x.idle(10)
    elif op == 0x9C:
        x.idle(1)
        x.out("v30_push(c, v30_get_flags(c));")
    elif op == 0x9D:
        x.idle(2)
        x.out("v30_load_flags(c, v30_pop(c));")
    elif op == 0x9E:
        x.idle(4)
        x.out("v30_put_flags(c, (v30_get_flags(c) & 0xFF00) | %s >> 8);" % AX)
    elif op == 0x9F:
        x.idle(2)
        x.out("v30_set8(c, 4, v30_get_flags(c));")

    elif 0xA0 <= op <= 0xA3:
        x.word("off")
        if op & 2:
            x.out("v30_wr%d(c, %s, off, %s);" % (bits, x.segment(DS), _reg(bits, "0")))
        else:
            _set_reg(x, bits, "v30_rd%d(c, %s, off)" % (bits, x.segment(DS)), "0")
    elif op in (0xA8, 0xA9):
        x.idle(1)
        x.word("k") if op & 1 else x.byte("k")
        x.out("(void)v30_logic(c, %s & k, %d);" % (_reg(bits, "0"), bits))
    elif 0xB0 <= op <= 0xBF:
        x.word("k") if op & 8 else x.byte("k")
        x.idle(1)
        _set_reg(x, 16 if op & 8 else 8, "k", str(op & 7))

    elif op in (0xC0, 0xC1, 0xD0, 0xD1, 0xD2, 0xD3):
        x.modrm()
        x.out("uint32_t a = %s;" % _rm(bits))
        if op < 0xD0:
            x.byte("by")
        else:
            x.out("uint32_t by = %s;" % ("1" if op < 0xD2 else "%s & 0xFF" % CX))
        x.idle(1 if op in (0xD0, 0xD1) else 3)
        _set_rm(x, bits, "v30_shift(c, m >> 3 & 7, a, by, %d)" % bits)
    elif op in (0xC2, 0xC3):
        x.idle(4)
        if op == 0xC2:
            x.word("k")
        x.out("c->ip = (uint16_t)v30_pop(c);")
        if op == 0xC2:
            x.out("%s = (uint16_t)(%s + k);" % (SP, SP))
        x.out("v30_flush(c);")
        x.leave()
    elif op in (0xCA, 0xCB):
        x.idle(6 if op == 0xCA else 5)
        if op == 0xCA:
            x.word("k")
        x.out("uint32_t to = v30_pop(c);")
        x.out("uint32_t segment = v30_pop(c);")
        if op == 0xCA:
            x.out("%s = (uint16_t)(%s + k);" % (SP, SP))
        x.out("v30_far(c, segment, to);")
        x.leave()
    elif op in (0xC4, 0xC5):
        x.idle(4)
        x.modrm()
        x.odd_address()
        x.out("uint32_t v = v30_rd16(c, seg, off);")
        _set_reg(x, 16, "v")
        x.out("c->s[%d] = (uint16_t)v30_rd16(c, seg, off + 2);" % (ES if op == 0xC4 else DS))
    elif op in (0xC6, 0xC7):
        x.modrm()
        x.word("k") if op & 1 else x.byte("k")
        _set_rm(x, bits, "k")
    elif op == 0xC8:
        x.idle(7)
        x.word("room")
        x.byte("depth")
        x.out("v30_enter(c, %s, room, depth & 31);" % x.segment(SS))
    elif op == 0xC9:
        x.idle(2)
        x.out("%s = %s;" % (SP, BP))
        x.out("{ uint32_t v = v30_pop(c); %s = (uint16_t)v; }" % BP)
    elif op == 0xCC:
        x.idle(5)
        _interrupt(x, 3)
    elif op == 0xCD:
        x.idle(6)
        x.byte("k")
        _interrupt(x, "k")
    elif op == 0xCE:
        x.idle(6)
        x.out("if (c->of) {")
        x.idle(3)
        _interrupt(x, 4)
        x.out("}")
    elif op == 0xCF:
        x.idle(6)
        x.out("uint32_t to = v30_pop(c);")
        x.out("uint32_t segment = v30_pop(c);")
        x.out("v30_load_flags(c, v30_pop(c));")
        x.out("v30_far(c, segment, to);")
        x.leave()

    elif op == 0xD4:
        x.idle(12)
        x.byte("k")
        x.out("if (v30_aam(c, k)) {")
        _interrupt(x, 0)
        x.out("}")
    elif op == 0xD5:
        x.idle(6)
        x.byte("k")
        x.out("%s = (uint16_t)v30_add(c, (%s >> 8) * k & 0xFF, %s & 0xFF, 0, 8);" % (AX, AX, AX))
    elif op == 0xD6:
        x.idle(8)
        x.out("v30_set8(c, 0, c->cf ? 0xFF : 0);")
    elif op == 0xD7:
        x.idle(4)
        x.out("v30_set8(c, 0, v30_rd8(c, %s, (uint32_t)%s + (%s & 0xFF)));" % (x.segment(DS), BX, AX))
    elif 0xD8 <= op <= 0xDF:  # for a calculator chip nobody has: two bytes, nothing happens
        x.idle(1)
        x.byte("k")
        x.out("(void)k;")

    elif 0xE0 <= op <= 0xE2:
        if op != 0xE2:
            x.out("uint32_t go = %s;" % ("!c->zf" if op == 0xE0 else "c->zf"))
        x.idle(1 if op == 0xE2 else 2)
        x.byte("d")
        x.out("%s--;" % CX)
        x.out("if (%s%s) {" % ("" if op == 0xE2 else "go && ", CX))
        x.idle(3)
        x.jump("%s + %s" % (x.ip(), _signed("d", 8)), "d8")
        x.out("}")
    elif op in (0xE4, 0xE5, 0xEC, 0xED):
        if op < 0xE8:
            x.byte("port")
        else:
            x.out("uint32_t port = %s;" % DX)
        x.idle(5 if op < 0xE8 else 4)
        _set_reg(x, bits, "v30_in%d(c, port)" % bits, "0")
        x.idle(1)
    elif op in (0xE6, 0xE7, 0xEE, 0xEF):
        if op < 0xE8:
            x.byte("port")
        else:
            x.out("uint32_t port = %s;" % DX)
        x.idle(6 if op < 0xE8 else 4)
        x.out("v30_out%d(c, port, %s);" % (bits, _reg(bits, "0")))
    elif op in (0xE8, 0xE9):
        x.idle(2 if op == 0xE8 else 3)
        x.word("d")
        if op == 0xE8:
            x.out("v30_push(c, %s);" % x.ip())
        x.jump("%s + d" % x.ip(), "d16")
    elif op == 0xEA:
        x.idle(6)
        x.word("to")
        x.word("segment")
        x.out("v30_far(c, segment, to);")
        x.leave()

    elif op == 0xF4:
        x.idle(12)
        x.set_ip()
        x.out("c->halted = 1;")
        x.leave()
    elif op in (0xF5, 0xF8, 0xF9, 0xFA, 0xFC, 0xFD):
        x.idle(4)
        x.out({0xF5: "c->cf ^= 1;", 0xF8: "c->cf = 0;", 0xF9: "c->cf = 1;", 0xFA: "c->intf = 0;", 0xFC: "c->df = 0;",
               0xFD: "c->df = 1;"}[op])
    elif op == 0xFB:
        x.idle(4)
        x.out("if (!c->intf) {")
        x.out("    c->intf = 1;")
        x.out("    v30_quiet(c, 0);")
        x.out("}")
    elif op in (0xF6, 0xF7):
        x.modrm()
        x.out("uint32_t a = %s;" % _rm(bits))
        x.idle(1)
        _fields(x, lambda f: _group3(x, f, bits))
    elif op in (0xFE, 0xFF):
        x.modrm()
        _fields(x, lambda f: _group5(x, f, bits))
    else:
        raise AssertionError("%02X" % op)


def _group3(x, f, bits):
    if f == 0:
        x.word("k") if bits == 16 else x.byte("k")
        x.out("(void)v30_logic(c, a & k, %d);" % bits)
    elif f == 1:
        x.out("(void)a;")
    elif f == 2:
        _set_rm(x, bits, "~a & V30_MASK(%d)" % bits)
    elif f == 3:
        _set_rm(x, bits, "v30_sub(c, 0, a, 0, %d)" % bits)
    elif f in (4, 5):
        x.idle(2)
        x.out("uint32_t v = v30_%s(c, %s & V30_MASK(%d), a, %d);" % ("mulu" if f == 4 else "muls", AX, bits, bits))
        x.out("%s = (uint16_t)v;" % AX)
        if bits == 16:
            x.out("%s = (uint16_t)(v >> 16);" % DX)
    else:
        x.out("if (v30_%s(c, a, %d)) {" % ("divu" if f == 6 else "divs", bits))
        _interrupt(x, 0)
        x.out("}")


def _group5(x, f, bits):
    if f < 2:
        x.out("uint32_t v = %s;" % _rm(bits))
        x.idle(1)
        _set_rm(x, bits, "v30_%s(c, v, %d)" % ("dec" if f else "inc", bits))
    elif f == 2:
        x.idle(2)
        x.out("uint32_t to = %s;" % _rm(16))
        x.out("v30_push(c, %s);" % x.ip())
        x.jump("to")
    elif f == 3:
        x.out("v30_push(c, c->s[%d]);" % CS)
        x.out("v30_push(c, %s);" % x.ip())
        x.odd_address()
        x.out("uint32_t to = v30_rd16(c, seg, off);")
        x.out("uint32_t segment = v30_rd16(c, seg, off + 2);")
        x.idle(6)
        x.out("v30_far(c, segment, to);")
        x.leave()
    elif f == 4:
        x.idle(4)
        x.out("uint32_t to = %s;" % _rm(16))
        x.jump("to")
    elif f == 5:
        x.odd_address()
        x.idle(7)
        x.out("uint32_t to = v30_rd16(c, seg, off);")
        x.out("uint32_t segment = v30_rd16(c, seg, off + 2);")
        x.out("v30_far(c, segment, to);")
        x.leave()
    elif f == 6:
        x.out("v30_push(c, %s);" % _rm(16))
    else:
        x.idle(1)
