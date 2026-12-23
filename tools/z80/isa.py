# SPDX-License-Identifier: GPL-3.0-or-later
"""The Z80's instruction set as data: decode(read_byte, addr) -> Insn.

An instruction is a prefix (none, CB, ED, DD, FD, DDCB, FDCB) and one more byte. DD and FD make
IX and IY out of HL; before an instruction that has no HL they do nothing and count as an
instruction of their own (4 cycles). Includes the instructions Zilog's manual leaves out.
Nothing here knows a console.
"""

from dataclasses import dataclass

PREFIXES = ("", "CB", "ED", "DD", "FD", "DDCB", "FDCB")
R8 = ("B", "C", "D", "E", "H", "L", "(HL)", "A")
R16 = ("BC", "DE", "HL", "SP")
CC = ("NZ", "Z", "NC", "C", "PO", "PE", "P", "M")
ALU = ("ADD", "ADC", "SUB", "SBC", "AND", "XOR", "OR", "CP")
ROT = ("RLC", "RRC", "RL", "RR", "SLA", "SRA", "SLL", "SRL")


@dataclass(frozen=True)
class Insn:
    prefix: str
    op: int
    length: int           # in bytes, prefixes included
    text: str
    flow: str = "next"    # next, jump, branch (jump or next), call, call? (or next), rst, ret, ret?,
    #                       computed, halt
    fetches: int = 1      # how many of its bytes are fetched as opcodes (4 cycles each)


def uses_hl(op):
    """Does DD or FD change what this opcode does?"""
    x, y, z = op >> 6, (op >> 3) & 7, op & 7
    if x == 0:
        if z == 1:  # LD HL,nn; ADD HL,rr
            return y == 4 or bool(y & 1)
        if z in (2, 3):
            return y >> 1 == 2
        return z in (4, 5, 6) and y in (4, 5, 6)
    if x == 1:
        return op != 0x76 and (y in (4, 5, 6) or z in (4, 5, 6))
    if x == 2:
        return z in (4, 5, 6)
    return op in (0xE1, 0xE3, 0xE5, 0xE9, 0xF9)


def needs_displacement(op):
    """With DD or FD: is there a distance byte, because the operand is (IX+d)?"""
    x, y, z = op >> 6, (op >> 3) & 7, op & 7
    if x == 0:
        return z in (4, 5, 6) and y == 6
    return (x == 1 and op != 0x76 and 6 in (y, z)) or (x == 2 and z == 6)


def _immediates(op):
    x, y, z = op >> 6, (op >> 3) & 7, op & 7
    if x == 0:
        if z == 0:
            return 1 if y >= 2 else 0
        if z == 1:
            return 0 if y & 1 else 2
        if z == 2:
            return 2 if y >= 4 else 0
        return 1 if z == 6 else 0
    if x == 3:
        if z == 2 or z == 4 or op in (0xC3, 0xCD):
            return 2
        return 1 if z == 6 or op in (0xD3, 0xDB) else 0
    return 0


def _main(op):
    x, y, z = op >> 6, (op >> 3) & 7, op & 7
    p, q = y >> 1, y & 1
    if x == 0:
        if z == 0:
            if y < 2:
                return ("NOP", "EX AF,AF'")[y], "next"
            if y == 2:
                return "DJNZ e", "branch"
            return ("JR e", "jump") if y == 3 else ("JR %s,e" % CC[y - 4], "branch")
        if z == 1:
            return ("ADD HL,%s" if q else "LD %s,nn") % R16[p], "next"
        if z == 2:
            return ("LD (BC),A", "LD A,(BC)", "LD (DE),A", "LD A,(DE)", "LD (nn),HL", "LD HL,(nn)",
                    "LD (nn),A", "LD A,(nn)")[y], "next"
        if z == 3:
            return ("DEC %s" if q else "INC %s") % R16[p], "next"
        if z == 6:
            return "LD %s,n" % R8[y], "next"
        if z == 7:
            return ("RLCA", "RRCA", "RLA", "RRA", "DAA", "CPL", "SCF", "CCF")[y], "next"
        return ("INC %s" if z == 4 else "DEC %s") % R8[y], "next"
    if x == 1:
        return ("HALT", "halt") if op == 0x76 else ("LD %s,%s" % (R8[y], R8[z]), "next")
    if x == 2:
        return "%s A,%s" % (ALU[y], R8[z]), "next"
    if z == 0:
        return "RET " + CC[y], "ret?"
    if z == 1:
        if q == 0:
            return "POP " + (R16[:3] + ("AF",))[p], "next"
        return (("RET", "ret"), ("EXX", "next"), ("JP (HL)", "computed"), ("LD SP,HL", "next"))[p]
    if z == 2:
        return "JP %s,nn" % CC[y], "branch"
    if z == 3:
        return (("JP nn", "jump"), ("CB", "next"), ("OUT (n),A", "next"), ("IN A,(n)", "next"), ("EX (SP),HL", "next"),
                ("EX DE,HL", "next"), ("DI", "next"), ("EI", "next"))[y]
    if z == 4:
        return "CALL %s,nn" % CC[y], "call?"
    if z == 5:
        if q == 0:
            return "PUSH " + (R16[:3] + ("AF",))[p], "next"
        return ("CALL nn", "call")
    if z == 6:
        return "%s A,n" % ALU[y], "next"
    return "RST %02XH" % (y * 8), "rst"


def _ed(op):
    x, y, z = op >> 6, (op >> 3) & 7, op & 7
    p, q = y >> 1, y & 1
    if x == 1:
        if z == 0:
            return "IN %s,(C)" % ("F" if y == 6 else R8[y]), 0, "next"
        if z == 1:
            return "OUT (C),%s" % ("0" if y == 6 else R8[y]), 0, "next"
        if z == 2:
            return ("ADC HL,%s" if q else "SBC HL,%s") % R16[p], 0, "next"
        if z == 3:
            return ("LD %s,(nn)" if q else "LD (nn),%s") % R16[p], 2, "next"
        if z == 4:
            return "NEG", 0, "next"
        if z == 5:
            return "RETI" if y == 1 else "RETN", 0, "ret"
        if z == 6:
            return "IM %d" % (0, 0, 1, 2)[y & 3], 0, "next"
        return ("LD I,A", "LD R,A", "LD A,I", "LD A,R", "RRD", "RLD", "NOP", "NOP")[y], 0, "next"
    if x == 2 and y >= 4 and z < 4:
        return ("LD", "CP", "IN", "OT")[z] + ("I", "D", "IR", "DR")[y - 4], 0, "branch" if y >= 6 else "next"
    return "NOP", 0, "next"


def _cb(op):
    x, y, z = op >> 6, (op >> 3) & 7, op & 7
    return "%s %s" % (ROT[y], R8[z]) if x == 0 else "%s %d,%s" % (("BIT", "RES", "SET")[x - 1], y, R8[z])


def describe(prefix, op) -> Insn:
    """The instruction made of a prefix and an opcode byte."""
    if prefix == "":
        text, flow = _main(op)
        return Insn(prefix, op, 1 + _immediates(op), text, flow)
    if prefix == "CB":
        return Insn(prefix, op, 2, _cb(op), fetches=2)
    if prefix == "ED":
        text, extra, flow = _ed(op)
        return Insn(prefix, op, 2 + extra, text, flow, 2)
    if prefix in ("DD", "FD"):
        if not uses_hl(op):  # the prefix on its own
            return Insn(prefix, op, 1, "NOP (%s)" % prefix)
        ix = "IX" if prefix == "DD" else "IY"
        text, flow = _main(op)
        d = needs_displacement(op)
        text = text.replace("(HL)", "(%s+d)" % ix) if d else text.replace("HL", ix)
        return Insn(prefix, op, 2 + d + _immediates(op), text, flow, 2)
    ix = "IX" if prefix == "DDCB" else "IY"
    text = _cb(op).replace("(HL)", "(%s+d)" % ix)
    if op & 7 != 6 and op >> 6 != 1:
        text += " and (%s+d)" % ix
    return Insn(prefix, op, 4, text, fetches=2)


def decode(read_byte, addr):
    """The instruction at an address, or None where one of its bytes isn't known. read_byte(addr)
    gives a byte or None."""
    def at(k):
        return read_byte((addr + k) & 0xFFFF)
    op = at(0)
    if op is None:
        return None
    prefix = {0xCB: "CB", 0xED: "ED", 0xDD: "DD", 0xFD: "FD"}.get(op, "")
    if prefix:
        op = at(1)
        if op is None:
            return None
        if prefix in ("DD", "FD") and op == 0xCB:
            prefix, op = prefix + "CB", at(3)
            if op is None or at(2) is None:
                return None
    insn = describe(prefix, op)
    if any(at(k) is None for k in range(insn.length)):
        return None
    return insn
