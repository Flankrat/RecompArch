# SPDX-License-Identifier: GPL-3.0-or-later
"""The 65816's instruction set as data: decode(read_byte, addr, mode) -> Insn.

The 65816 is the main processor of the SNES. The same bytes mean different instructions depending on its
state: the accumulator and the index registers are 8 or 16 bits wide, and an old mode imitates the 6502. So an
instruction only has a meaning together with that state, here called the mode:
    0 to 3: native, + 2 if A is 8 bits wide (M flag), + 1 if X and Y are (X flag);  7: emulation, all 8 bits.
Nothing here knows a console.
"""

from dataclasses import dataclass

MODES = (0, 1, 2, 3, 7)
A8, X8, EMULATION = 2, 1, 4   # the bits of a mode


@dataclass(frozen=True)
class Insn:
    op: int
    mode: int
    length: int           # in bytes
    name: str
    operand: str          # how the operand is written: "", "A", "#m", "#x", "#i", "d", "d,X", "(d),Y", "a", "al" ...
    flow: str = "next"    # next, jump, branch (jump or next), call, ret, computed, block (again or next), stop

    @property
    def text(self):
        return (self.name + " " + self.operand).strip()


BRANCH = ("BPL", "BMI", "BVC", "BVS", "BCC", "BCS", "BNE", "BEQ")

# The eight instructions with A that have every way of addressing: the way is in the lower five bits
_EIGHT = ("ORA", "AND", "EOR", "ADC", "STA", "LDA", "CMP", "SBC")
_WAY = {0x01: "(d,X)", 0x03: "d,S", 0x05: "d", 0x07: "[d]", 0x09: "#m", 0x0D: "a", 0x0F: "al", 0x11: "(d),Y", 0x12: "(d)",
        0x13: "(d,S),Y", 0x15: "d,X", 0x17: "[d],Y", 0x19: "a,Y", 0x1D: "a,X", 0x1F: "al,X"}

# the others, a line per 16 opcodes; "." where one of the eight stands
_REST = """
BRK_#i . COP_#i . TSB_d . ASL_d . PHP . ASL_A PHD TSB_a . ASL_a .
BPL_r . . . TRB_d . ASL_d,X . CLC . INC_A TCS TRB_a . ASL_a,X .
JSR_a . JSL_al . BIT_d . ROL_d . PLP . ROL_A PLD BIT_a . ROL_a .
BMI_r . . . BIT_d,X . ROL_d,X . SEC . DEC_A TSC BIT_a,X . ROL_a,X .
RTI . WDM_#i . MVP_bb . LSR_d . PHA . LSR_A PHK JMP_a . LSR_a .
BVC_r . . . MVN_bb . LSR_d,X . CLI . PHY TCD JML_al . LSR_a,X .
RTS . PER_rl . STZ_d . ROR_d . PLA . ROR_A RTL JMP_(a) . ROR_a .
BVS_r . . . STZ_d,X . ROR_d,X . SEI . PLY TDC JMP_(a,X) . ROR_a,X .
BRA_r . BRL_rl . STY_d . STX_d . DEY BIT_#m TXA PHB STY_a . STX_a .
BCC_r . . . STY_d,X . STX_d,Y . TYA . TXS TXY STZ_a . STZ_a,X .
LDY_#x . LDX_#x . LDY_d . LDX_d . TAY . TAX PLB LDY_a . LDX_a .
BCS_r . . . LDY_d,X . LDX_d,Y . CLV . TSX TYX LDY_a,X . LDX_a,Y .
CPY_#x . REP_#i . CPY_d . DEC_d . INY . DEX WAI CPY_a . DEC_a .
BNE_r . . . PEI_(d) . DEC_d,X . CLD . PHX STP JML_[a] . DEC_a,X .
CPX_#x . SEP_#i . CPX_d . INC_d . INX . NOP XBA CPX_a . INC_a .
BEQ_r . . . PEA_#w . INC_d,X . SED . PLX XCE JSR_(a,X) . INC_a,X .
""".split()

_FLOW = {"BRK": "call", "COP": "call", "JSR": "call", "JSL": "call", "JMP": "jump", "JML": "jump", "BRA": "jump", "BRL": "jump",
         "RTI": "ret", "RTS": "ret", "RTL": "ret", "MVN": "block", "MVP": "block", "STP": "stop"}


def _bytes(operand, mode):
    if operand in ("", "A"):
        return 0
    if operand == "#m":
        return 1 if mode & A8 else 2
    if operand == "#x":
        return 1 if mode & X8 else 2
    if operand.startswith("al"):
        return 3
    return 2 if operand in ("bb", "rl", "#w") or "a" in operand else 1


def _describe(op, mode):
    name, _, operand = _REST[op].partition("_")
    if name == ".":
        name, operand = _EIGHT[op >> 5], _WAY[op & 0x1F]
    flow = "branch" if name in BRANCH else _FLOW.get(name, "next")
    if operand in ("(a)", "[a]", "(a,X)") and flow == "jump":
        flow = "computed"
    return Insn(op, mode, 1 + _bytes(operand, mode), name, operand, flow)


INSNS = {mode: tuple(_describe(op, mode) for op in range(256)) for mode in MODES}


def decode(read_byte, addr, mode):
    """The instruction at a 24-bit address, or None where one of its bytes isn't known. read_byte(addr) gives a
    byte or None. The program counter stays in its bank."""
    def at(k):
        return read_byte((addr & 0xFF0000) | (addr + k & 0xFFFF))
    op = at(0)
    if op is None or any(at(k) is None for k in range(INSNS[mode][op].length)):
        return None
    return INSNS[mode][op]
