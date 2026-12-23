# SPDX-License-Identifier: GPL-3.0-or-later
"""The SPC700's instruction set as data: decode(read_byte, addr) -> Insn.

The SPC700 is the processor of the SNES's sound side. An instruction is one opcode byte and up to two
operand bytes. In the texts, d is an address in the direct page (00xx or 01xx), a a 16-bit address, m.b
a 13-bit address and a bit number, r a relative jump, i a number. Nothing here knows a console.
"""

from dataclasses import dataclass


@dataclass(frozen=True)
class Insn:
    op: int
    length: int          # in bytes
    text: str
    flow: str = "next"   # next, jump, branch (jump or next), call, tcall (call through a table), ret, computed, stop


ALU = ("OR", "AND", "EOR", "CMP", "ADC", "SBC")
SHIFT = ("ASL", "ROL", "LSR", "ROR", "DEC", "INC")
BRANCH = ("BPL", "BMI", "BVC", "BVS", "BCC", "BCS", "BNE", "BEQ")

# columns 0 and A to F, where there is no plain pattern; the rest is made in _text()
_ODD = {
    0x00: "NOP", 0x20: "CLRP", 0x40: "SETP", 0x60: "CLRC", 0x80: "SETC", 0xA0: "EI", 0xC0: "DI", 0xE0: "CLRV",
    0x0A: "OR1 C,m.b", 0x2A: "OR1 C,/m.b", 0x4A: "AND1 C,m.b", 0x6A: "AND1 C,/m.b", 0x8A: "EOR1 C,m.b",
    0xAA: "MOV1 C,m.b", 0xCA: "MOV1 m.b,C", 0xEA: "NOT1 m.b",
    0x1A: "DECW d", 0x3A: "INCW d", 0x5A: "CMPW YA,d", 0x7A: "ADDW YA,d", 0x9A: "SUBW YA,d", 0xBA: "MOVW YA,d",
    0xDA: "MOVW d,YA", 0xFA: "MOV d,d",
    0xC4: "MOV d,A", 0xC5: "MOV !a,A", 0xC6: "MOV (X),A", 0xC7: "MOV [d+X],A",
    0xD4: "MOV d+X,A", 0xD5: "MOV !a+X,A", 0xD6: "MOV !a+Y,A", 0xD7: "MOV [d]+Y,A",
    0xE4: "MOV A,d", 0xE5: "MOV A,!a", 0xE6: "MOV A,(X)", 0xE7: "MOV A,[d+X]",
    0xF4: "MOV A,d+X", 0xF5: "MOV A,!a+X", 0xF6: "MOV A,!a+Y", 0xF7: "MOV A,[d]+Y",
    0xC8: "CMP X,#i", 0xD8: "MOV d,X", 0xE8: "MOV A,#i", 0xF8: "MOV X,d",
    0xC9: "MOV !a,X", 0xD9: "MOV d+Y,X", 0xE9: "MOV X,!a", 0xF9: "MOV X,d+Y",
    0xCB: "MOV d,Y", 0xDB: "MOV d+X,Y", 0xEB: "MOV Y,d", 0xFB: "MOV Y,d+X",
    0xCC: "MOV !a,Y", 0xDC: "DEC Y", 0xEC: "MOV Y,!a", 0xFC: "INC Y",
    0x0D: "PUSH PSW", 0x2D: "PUSH A", 0x4D: "PUSH X", 0x6D: "PUSH Y",
    0x1D: "DEC X", 0x3D: "INC X", 0x5D: "MOV X,A", 0x7D: "MOV A,X",
    0x8D: "MOV Y,#i", 0xAD: "CMP Y,#i", 0xCD: "MOV X,#i", 0xED: "NOTC",
    0x9D: "MOV X,SP", 0xBD: "MOV SP,X", 0xDD: "MOV A,Y", 0xFD: "MOV Y,A",
    0x0E: "TSET1 !a", 0x4E: "TCLR1 !a", 0x1E: "CMP X,!a", 0x3E: "CMP X,d", 0x5E: "CMP Y,!a", 0x7E: "CMP Y,d",
    0x2E: "CBNE d,r", 0xDE: "CBNE d+X,r", 0x6E: "DBNZ d,r", 0xFE: "DBNZ Y,r",
    0x8E: "POP PSW", 0xAE: "POP A", 0xCE: "POP X", 0xEE: "POP Y", 0x9E: "DIV YA,X", 0xBE: "DAS A",
    0x0F: "BRK", 0x2F: "BRA r", 0x4F: "PCALL u", 0x6F: "RET", 0x8F: "MOV d,#i", 0xAF: "MOV (X)+,A", 0xCF: "MUL YA",
    0xEF: "SLEEP", 0x1F: "JMP [!a+X]", 0x3F: "CALL !a", 0x5F: "JMP !a", 0x7F: "RETI", 0x9F: "XCN A",
    0xBF: "MOV A,(X)+", 0xDF: "DAA A", 0xFF: "STOP",
}
_FLOW = {0x0F: "computed", 0x1F: "computed", 0x2F: "jump", 0x5F: "jump", 0x3F: "call", 0x4F: "call", 0x6F: "ret",
         0x7F: "ret", 0xEF: "stop", 0xFF: "stop", 0x2E: "branch", 0xDE: "branch", 0x6E: "branch", 0xFE: "branch"}


def _text(op):
    if op in _ODD:
        return _ODD[op]
    row, col, k, odd = op >> 4, op & 15, op >> 5, op >> 4 & 1
    if col == 0:
        return BRANCH[k] + " r"
    if col == 1:
        return "TCALL %d" % row
    if col == 2:
        return "%s d.%d" % ("CLR1" if odd else "SET1", k)
    if col == 3:
        return "%s d.%d,r" % ("BBC" if odd else "BBS", k)
    if col < 10:
        return ALU[k] + " " + (("A,d", "A,!a", "A,(X)", "A,[d+X]", "A,#i", "d,d"),
                               ("A,d+X", "A,!a+X", "A,!a+Y", "A,[d]+Y", "d,#i", "(X),(Y)"))[odd][col - 4]
    return SHIFT[k] + " " + ("d", "!a", "d+X", "A")[col - 11 + 2 * odd]  # columns B and C


def _length(text):
    n = 1
    for part in text.split(" ")[1].split(",") if " " in text else ():
        if "!a" in part or "m.b" in part:
            n += 2
        elif part in ("r", "u", "#i") or part[0] == "d" or part[:2] == "[d":
            n += 1
    return n


def _describe(op):
    text = _text(op)
    flow = _FLOW.get(op) or ("branch" if op & 0x1F == 0x10 or op & 15 == 3 else "tcall" if op & 15 == 1 else "next")
    return Insn(op, _length(text), text, flow)


INSNS = tuple(_describe(op) for op in range(256))


def decode(read_byte, addr):
    """The instruction at an address, or None where one of its bytes isn't known. read_byte(addr)
    gives a byte or None."""
    op = read_byte(addr & 0xFFFF)
    if op is None or any(read_byte(addr + k & 0xFFFF) is None for k in range(INSNS[op].length)):
        return None
    return INSNS[op]
