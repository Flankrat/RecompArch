# SPDX-License-Identifier: GPL-3.0-or-later
"""The HuC6280's instruction set as data: decode(read_byte, addr) -> Insn.

The TurboGrafx-16's processor: a 65C02 (with the bit instructions of Rockwell's) and Hudson's own additions: block
copies, a memory map, two speeds, a direct way to the picture chip. The opcodes and modes are those of the public
hardware documentation, checked against MesenCE b21adf2 (Core/PCE/PceCpu.cpp). Opcodes nobody gave a meaning do
nothing (nop). Nothing here knows a console.
"""

from dataclasses import dataclass

# addressing modes: how many bytes follow the opcode. "#zp" and its like: a number and an address (TST)
MODES = {"": 0, "a": 0, "#": 1, "zp": 1, "zpx": 1, "zpy": 1, "(zpx)": 1, "(zp)y": 1, "(zp)": 1, "rel": 1,
         "abs": 2, "absx": 2, "absy": 2, "(abs)": 2, "(absx)": 2, "zprel": 2, "#zp": 2, "#zpx": 2, "#abs": 3, "#absx": 3,
         "block": 6}

# The columns x0 to xF of the opcode table, for the even rows and the odd ones; the exceptions are in _EXCEPT.
_EVEN = ("#", "(zpx)", "", "#", "zp", "zp", "zp", "zp", "", "#", "a", "", "abs", "abs", "abs", "zprel")
_ODD = ("rel", "(zp)y", "(zp)", "#", "zpx", "zpx", "zpx", "zp", "", "absy", "", "", "absx", "absx", "absx", "zprel")

_NAMES = """
BRK ORA SXY ST0 TSB ORA ASL RMB PHP ORA ASL nop TSB ORA ASL BBR
BPL ORA ORA ST1 TRB ORA ASL RMB CLC ORA INC nop TRB ORA ASL BBR
JSR AND SAX ST2 BIT AND ROL RMB PLP AND ROL nop BIT AND ROL BBR
BMI AND AND nop BIT AND ROL RMB SEC AND DEC nop BIT AND ROL BBR
RTI EOR SAY TMA BSR EOR LSR RMB PHA EOR LSR nop JMP EOR LSR BBR
BVC EOR EOR TAM CSL EOR LSR RMB CLI EOR PHY nop nop EOR LSR BBR
RTS ADC CLA nop STZ ADC ROR RMB PLA ADC ROR nop JMP ADC ROR BBR
BVS ADC ADC TII STZ ADC ROR RMB SEI ADC PLY nop JMP ADC ROR BBR
BRA STA CLX TST STY STA STX SMB DEY BIT TXA nop STY STA STX BBS
BCC STA STA TST STY STA STX SMB TYA STA TXS nop STZ STA STZ BBS
LDY LDA LDX TST LDY LDA LDX SMB TAY LDA TAX nop LDY LDA LDX BBS
BCS LDA LDA TST LDY LDA LDX SMB CLV LDA TSX nop LDY LDA LDX BBS
CPY CMP CLY TDD CPY CMP DEC SMB INY CMP DEX nop CPY CMP DEC BBS
BNE CMP CMP TIN CSH CMP DEC SMB CLD CMP PHX nop nop CMP DEC BBS
CPX SBC nop TIA CPX SBC INC SMB INX SBC NOP nop CPX SBC INC BBS
BEQ SBC SBC TAI SET SBC INC SMB SED SBC PLX nop nop SBC INC BBS
""".split()

_EXCEPT = {0x20: "abs", 0x40: "", 0x60: "", 0x80: "rel", 0x33: "", 0x63: "", 0x83: "#zp", 0x93: "#abs", 0xA3: "#zpx", 0xB3: "#absx",
           0xA2: "#", 0x44: "rel", 0x54: "", 0xD4: "", 0xF4: "", 0x14: "zp", 0x1C: "abs", 0x9C: "abs", 0x5C: "", 0xDC: "", 0xFC: "",
           0x6C: "(abs)", 0x7C: "(absx)", 0x96: "zpy", 0xB6: "zpy", 0xBE: "absy", 0x1A: "a", 0x3A: "a",
           0x8A: "", 0xAA: "", 0xCA: "", 0xEA: "", 0x73: "block", 0xC3: "block", 0xD3: "block", 0xE3: "block", 0xF3: "block"}

_FLOW = {"JMP": "jump", "BRA": "jump", "JSR": "call", "BSR": "call", "RTS": "ret", "RTI": "ret", "BRK": "break", "BBR": "branch",
         "BBS": "branch"}


@dataclass(frozen=True)
class Insn:
    op: int
    name: str
    mode: str
    flow: str = "next"  # next, jump, branch (jump or next), call, ret, computed, break

    @property
    def length(self):
        return 1 + MODES[self.mode]

    @property
    def bit(self):
        """Which bit RMB, SMB, BBR and BBS mean."""
        return self.op >> 4 & 7

    @property
    def text(self):
        name = self.name.upper() + (str(self.bit) if self.name in ("RMB", "SMB", "BBR", "BBS") else "")
        return ("%s %s" % (name, self.mode)).strip()

    @property
    def documented(self):
        return self.name != "nop"


def describe(op) -> Insn:
    name = _NAMES[op]
    mode = _EXCEPT.get(op, (_ODD if op & 0x10 else _EVEN)[op & 15])
    if mode in ("(abs)", "(absx)"):
        flow = "computed"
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
