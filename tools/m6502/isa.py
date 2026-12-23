# SPDX-License-Identifier: GPL-3.0-or-later
"""The 6502's instruction set as data: decode(read_byte, addr) -> Insn.

All 256 opcodes, also those MOS's manual leaves out: games and test programs use some of them.
Their names are the ones most assemblers know. Nothing here knows a console.
"""

from dataclasses import dataclass

# addressing modes: how many bytes follow the opcode
MODES = {"": 0, "a": 0, "#": 1, "zp": 1, "zpx": 1, "zpy": 1, "(zpx)": 1, "(zp)y": 1, "rel": 1,
         "abs": 2, "absx": 2, "absy": 2, "(abs)": 2}

# The columns x0 to xF of the opcode table, for two rows each: every even row and the odd one
# behind it use the same modes, but for the exceptions in _EXCEPT.
_EVEN = ("", "(zpx)", "", "(zpx)", "zp", "zp", "zp", "zp", "", "#", "a", "#", "abs", "abs", "abs", "abs")
_ODD = ("rel", "(zp)y", "", "(zp)y", "zpx", "zpx", "zpx", "zpx", "", "absy", "", "absy", "absx", "absx", "absx", "absx")

_NAMES = """
BRK ORA JAM SLO NOP ORA ASL SLO PHP ORA ASL ANC NOP ORA ASL SLO
BPL ORA JAM SLO NOP ORA ASL SLO CLC ORA NOP SLO NOP ORA ASL SLO
JSR AND JAM RLA BIT AND ROL RLA PLP AND ROL ANC BIT AND ROL RLA
BMI AND JAM RLA NOP AND ROL RLA SEC AND NOP RLA NOP AND ROL RLA
RTI EOR JAM SRE NOP EOR LSR SRE PHA EOR LSR ALR JMP EOR LSR SRE
BVC EOR JAM SRE NOP EOR LSR SRE CLI EOR NOP SRE NOP EOR LSR SRE
RTS ADC JAM RRA NOP ADC ROR RRA PLA ADC ROR ARR JMP ADC ROR RRA
BVS ADC JAM RRA NOP ADC ROR RRA SEI ADC NOP RRA NOP ADC ROR RRA
NOP STA NOP SAX STY STA STX SAX DEY NOP TXA ANE STY STA STX SAX
BCC STA JAM SHA STY STA STX SAX TYA STA TXS TAS SHY STA SHX SHA
LDY LDA LDX LAX LDY LDA LDX LAX TAY LDA TAX LXA LDY LDA LDX LAX
BCS LDA JAM LAX LDY LDA LDX LAX CLV LDA TSX LAS LDY LDA LDX LAX
CPY CMP NOP DCP CPY CMP DEC DCP INY CMP DEX SBX CPY CMP DEC DCP
BNE CMP JAM DCP NOP CMP DEC DCP CLD CMP NOP DCP NOP CMP DEC DCP
CPX SBC NOP ISC CPX SBC INC ISC INX SBC NOP SBC CPX SBC INC ISC
BEQ SBC JAM ISC NOP SBC INC ISC SED SBC NOP ISC NOP SBC INC ISC
""".split()

_EXCEPT = {0x20: "abs", 0x6C: "(abs)", 0x96: "zpy", 0x97: "zpy", 0xB6: "zpy", 0xB7: "zpy",
           0x9E: "absy", 0x9F: "absy", 0xBE: "absy", 0xBF: "absy", 0x8A: "", 0xAA: "", 0xCA: "", 0xEA: "",
           0x80: "#", 0xA0: "#", 0xC0: "#", 0xE0: "#", 0x82: "#", 0xA2: "#", 0xC2: "#", 0xE2: "#"}

_FLOW = {"JSR": "call", "RTS": "ret", "RTI": "ret", "BRK": "break", "JAM": "stop"}

READS = {"LDA", "LDX", "LDY", "LAX", "ORA", "AND", "EOR", "ADC", "SBC", "CMP", "CPX", "CPY", "BIT", "NOP", "LAS",
         "ANC", "ALR", "ARR", "ANE", "LXA", "SBX"}
WRITES = {"STA", "STX", "STY", "SAX", "SHA", "SHX", "SHY", "TAS"}
CHANGES = {"ASL", "LSR", "ROL", "ROR", "INC", "DEC", "SLO", "RLA", "SRE", "RRA", "DCP", "ISC"}  # read, then write


@dataclass(frozen=True)
class Insn:
    op: int
    name: str
    mode: str
    flow: str = "next"  # next, jump, branch (jump or next), call, ret, computed, break, stop

    @property
    def length(self):
        return 1 + MODES[self.mode]

    @property
    def text(self):
        return ("%s %s" % (self.name, self.mode)).strip()

    @property
    def documented(self):
        """Is it in MOS's manual?"""
        return self.op & 3 != 3 and self.name not in ("JAM", "SHX", "SHY") and (self.name != "NOP" or self.op == 0xEA)


def describe(op) -> Insn:
    name = _NAMES[op]
    mode = _EXCEPT.get(op, (_ODD if op & 0x10 else _EVEN)[op & 15])
    if name == "JMP":
        flow = "computed" if mode == "(abs)" else "jump"
    else:
        flow = _FLOW.get(name, "branch" if mode == "rel" else "next")
    return Insn(op, name, mode, flow)


TABLE = tuple(describe(op) for op in range(256))


def decode(read_byte, addr):
    """The instruction at an address, or None where one of its bytes isn't known. read_byte(addr)
    gives a byte or None."""
    op = read_byte(addr & 0xFFFF)
    if op is None:
        return None
    insn = TABLE[op]
    if any(read_byte(addr + k & 0xFFFF) is None for k in range(1, insn.length)):
        return None
    return insn
