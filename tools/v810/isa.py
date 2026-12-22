# SPDX-License-Identifier: GPL-3.0-or-later
"""The NEC V810's instructions: which 16-bit words exist and what their operands are.

    insn = decode(first_halfword, second_halfword)

An instruction is one or two halfwords long. The upper six bits of the first say which it is
(Bcond: the upper three). Never returns None: a word that means nothing is the instruction
"ILLEGAL", which the V810 answers with an exception of its own.

Written from the public Virtual Boy hardware reference ("Sacred Tech Scroll", Guy Perfect); the
V810 of other machines (PC-FX) is the same but for NINTENDO, which only the Virtual Boy's has.
"""

from dataclasses import dataclass

CONDITIONS = ("V", "C", "Z", "NH", "S", "T", "LT", "LE", "NV", "NC", "NZ", "H", "NS", "F", "GE", "GT")

# opcode -> (name, how its operands are packed, how its constant reads)
#   constants: s5 / u5 in the reg1 field, s16 / u16 in the second halfword, d26 a branch distance
OPCODES = {
    0x00: ("MOV", "I"), 0x01: ("ADD", "I"), 0x02: ("SUB", "I"), 0x03: ("CMP", "I"),
    0x04: ("SHL", "I"), 0x05: ("SHR", "I"), 0x06: ("JMP", "I"), 0x07: ("SAR", "I"),
    0x08: ("MUL", "I"), 0x09: ("DIV", "I"), 0x0A: ("MULU", "I"), 0x0B: ("DIVU", "I"),
    0x0C: ("OR", "I"), 0x0D: ("AND", "I"), 0x0E: ("XOR", "I"), 0x0F: ("NOT", "I"),
    0x10: ("MOV", "II", "s5"), 0x11: ("ADD", "II", "s5"), 0x12: ("SETF", "II", "u5"), 0x13: ("CMP", "II", "s5"),
    0x14: ("SHL", "II", "u5"), 0x15: ("SHR", "II", "u5"), 0x16: ("CLI", "II"), 0x17: ("SAR", "II", "u5"),
    0x18: ("TRAP", "II", "u5"), 0x19: ("RETI", "II"), 0x1A: ("HALT", "II"),
    0x1C: ("LDSR", "II", "u5"), 0x1D: ("STSR", "II", "u5"), 0x1E: ("SEI", "II"), 0x1F: ("BSTR", "II", "u5"),
    0x28: ("MOVEA", "V", "s16"), 0x29: ("ADDI", "V", "s16"), 0x2A: ("JR", "IV", "d26"), 0x2B: ("JAL", "IV", "d26"),
    0x2C: ("ORI", "V", "u16"), 0x2D: ("ANDI", "V", "u16"), 0x2E: ("XORI", "V", "u16"), 0x2F: ("MOVHI", "V", "u16"),
    0x30: ("LD.B", "VI", "s16"), 0x31: ("LD.H", "VI", "s16"), 0x33: ("LD.W", "VI", "s16"),
    0x34: ("ST.B", "VI", "s16"), 0x35: ("ST.H", "VI", "s16"), 0x37: ("ST.W", "VI", "s16"),
    0x38: ("IN.B", "VI", "s16"), 0x39: ("IN.H", "VI", "s16"), 0x3A: ("CAXI", "VI", "s16"), 0x3B: ("IN.W", "VI", "s16"),
    0x3C: ("OUT.B", "VI", "s16"), 0x3D: ("OUT.H", "VI", "s16"), 0x3E: ("EXT", "VII"), 0x3F: ("OUT.W", "VI", "s16"),
}

# opcode 0x3E: the upper six bits of the second halfword say which
EXTENDED = {
    0x00: "CMPF.S", 0x02: "CVT.WS", 0x03: "CVT.SW", 0x04: "ADDF.S", 0x05: "SUBF.S", 0x06: "MULF.S", 0x07: "DIVF.S",
    0x08: "XB", 0x09: "XH", 0x0A: "REV", 0x0B: "TRNC.SW", 0x0C: "MPYHW",
}
# opcode 0x1F: the reg1 field says which
BIT_STRINGS = {
    0x00: "SCH0BSU", 0x01: "SCH0BSD", 0x02: "SCH1BSU", 0x03: "SCH1BSD", 0x08: "ORBSU", 0x09: "ANDBSU", 0x0A: "XORBSU",
    0x0B: "MOVBSU", 0x0C: "ORNBSU", 0x0D: "ANDNBSU", 0x0E: "XORNBSU", 0x0F: "NOTBSU",
}
NINTENDO = frozenset(("CLI", "SEI", "XB", "XH", "REV", "MPYHW"))


@dataclass(frozen=True)
class Insn:
    name: str
    size: int            # in bytes: 2 or 4
    reg1: int
    reg2: int
    imm: int = None      # the constant, as a number from 0 to 2^32-1; branches: the distance
    kind: str = None     # how the constant is packed (OPCODES)
    cond: int = None     # Bcond

    @property
    def form(self):
        """Instructions of one form differ only in register numbers and constants."""
        return (self.name, self.kind, self.cond)

    @property
    def text(self):
        name = "B" + CONDITIONS[self.cond] if self.name == "Bcond" else self.name
        imm = "" if self.imm is None else " #0x%X" % self.imm
        return "%s r%d, r%d%s" % (name, self.reg1, self.reg2, imm)


def _signed(v, bits):
    return (v - (1 << bits) if v >> (bits - 1) & 1 else v) & 0xFFFFFFFF


def is_long(h0):
    """Does an instruction starting with this halfword have a second one?"""
    return h0 >> 10 >= 0x28


def decode(h0, h1=0) -> Insn:
    op, reg1, reg2 = h0 >> 10, h0 & 31, h0 >> 5 & 31
    if h0 >> 13 == 4:
        return Insn("Bcond", 2, 0, 0, _signed(h0 & 0x1FE, 9), "d9", h0 >> 9 & 15)
    size = 4 if is_long(h0) else 2
    row = OPCODES.get(op)
    if row is None:
        return Insn("ILLEGAL", size, reg1, reg2)
    name, kind = row[0], row[2] if len(row) > 2 else None
    if name == "EXT":
        return Insn(EXTENDED.get(h1 >> 10, "ILLEGAL"), size, reg1, reg2)
    if name == "BSTR":
        return Insn(BIT_STRINGS.get(reg1, "ILLEGAL"), size, 0, 0)
    imm = {None: None, "s5": _signed(reg1, 5), "u5": reg1, "s16": _signed(h1, 16), "u16": h1,
           "d26": _signed((h0 & 0x3FF) << 16 | h1 & 0xFFFE, 26)}[kind]
    return Insn(name, size, reg1, reg2, imm, kind)
