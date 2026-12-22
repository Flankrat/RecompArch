# SPDX-License-Identifier: GPL-3.0-or-later
"""The 68000's instruction set as data: decode(opcode) -> Insn.

This file knows which of the 65,536 opcode words exist, what they are called and where their
operands sit. What an instruction DOES is in semantics.py; how code is found is in flow.py.
Nothing here knows a console.

Written from Motorola's "M68000 Family Programmer's Reference Manual". Only the MC68000 (and
the MC68EC000, the same processor without the 6800 bus signals) is covered.
"""

from dataclasses import dataclass
from typing import Optional

# Addressing modes, by the name the manual uses.
DN, AN, IND, POST, PRE, D16, IDX, ABSW, ABSL, PCD16, PCIDX, IMM = (
    "Dn", "An", "(An)", "(An)+", "-(An)", "d16(An)", "d8(An,Xn)", "abs.w", "abs.l",
    "d16(PC)", "d8(PC,Xn)", "#")
_MODES = (DN, AN, IND, POST, PRE, D16, IDX)
_MODE7 = (ABSW, ABSL, PCD16, PCIDX, IMM)

ALL = frozenset(_MODES + _MODE7)
DATA = ALL - {AN}
MEMORY = ALL - {DN, AN}
CONTROL = frozenset((IND, D16, IDX, ABSW, ABSL, PCD16, PCIDX))
ALTERABLE = ALL - {PCD16, PCIDX, IMM}
DATA_ALT = ALTERABLE - {AN}
MEM_ALT = ALTERABLE - {DN, AN}
CONTROL_ALT = CONTROL - {PCD16, PCIDX}

CONDITIONS = ("T", "F", "HI", "LS", "CC", "CS", "NE", "EQ",
              "VC", "VS", "PL", "MI", "GE", "LT", "GT", "LE")


@dataclass(frozen=True)
class Field:
    """A number that sits in the opcode word: `value` for this opcode, and where it sits."""
    value: int
    shift: int
    bits: int = 3


@dataclass(frozen=True)
class Ea:
    """An operand: its addressing mode and (for the modes that have one) its register."""
    mode: str
    reg: Optional[Field] = None


@dataclass(frozen=True)
class Insn:
    op: int                      # the opcode word
    name: str                    # "MOVE", "ADD", "Bcc"...
    size: int = 0                # 1, 2, 4 bytes; 0: the instruction has no size
    src: Optional[Ea] = None
    dst: Optional[Ea] = None
    rx: Optional[Field] = None   # the register in bits 9-11
    ry: Optional[Field] = None   # the register in bits 0-2
    data: Optional[Field] = None  # small data in the opcode (ADDQ, MOVEQ, shift counts, TRAP...)
    cond: Optional[str] = None
    variant: str = ""            # what else changes the meaning ("reg", "mem", "to_mem"...)

    @property
    def form(self):
        """Everything but the register numbers and small data: opcodes with the same form run
        the same interpreter function, which takes the rest from the opcode word."""
        return (self.name, self.size, self.src and self.src.mode, self.dst and self.dst.mode,
                self.rx is not None, self.ry is not None, self.data is not None,
                self.cond, self.variant)

    @property
    def text(self):
        size = {0: "", 1: ".b", 2: ".w", 4: ".l"}[self.size]
        name = self.name if self.cond is None else self.name.replace("cc", self.cond.lower())
        ops = []
        if self.data is not None:
            ops.append("#%d" % self.data.value)
        for ea in (self.src, self.dst):
            if ea is not None:
                n = "" if ea.reg is None else str(ea.reg.value)
                ops.append(ea.mode.replace("An", "A" + n).replace("Dn", "D" + n))
        return (name + size + " " + ", ".join(ops)).strip()


def _ea(op, allowed, mode_shift=3, reg_shift=0):
    mode, reg = (op >> mode_shift) & 7, (op >> reg_shift) & 7
    if mode < 7:
        kind = _MODES[mode]
        return Ea(kind, Field(reg, reg_shift)) if kind in allowed else None
    if reg < 5 and _MODE7[reg] in allowed:
        return Ea(_MODE7[reg])
    return None


def _rx(op):
    return Field((op >> 9) & 7, 9)


def _ry(op):
    return Field(op & 7, 0)


_SIZE = {0: 1, 1: 2, 2: 4}


def decode(op) -> Optional[Insn]:
    """The instruction an opcode word starts, or None: the word is illegal on a 68000."""
    group = op >> 12
    return _GROUPS[group](op)


def _group0(op):  # immediates, bit operations, MOVEP
    ea_all = _ea(op, ALL)
    if op & 0x0100:
        if (op >> 3) & 7 == 1:  # MOVEP
            return Insn(op, "MOVEP", 4 if op & 0x40 else 2, rx=_rx(op), ry=_ry(op),
                        variant="to_mem" if op & 0x80 else "to_reg")
        name = ("BTST", "BCHG", "BCLR", "BSET")[(op >> 6) & 3]
        ea = _ea(op, DATA if name == "BTST" else DATA_ALT)
        return ea and Insn(op, name, 4 if ea.mode == DN else 1, dst=ea, rx=_rx(op), variant="reg")
    kind = (op >> 9) & 7
    if kind == 4:  # bit operations with the bit number in the next word
        name = ("BTST", "BCHG", "BCLR", "BSET")[(op >> 6) & 3]
        ea = _ea(op, (DATA - {IMM}) if name == "BTST" else DATA_ALT)
        return ea and Insn(op, name, 4 if ea.mode == DN else 1, dst=ea, variant="imm")
    if kind == 7:
        return None
    name = {0: "ORI", 1: "ANDI", 2: "SUBI", 3: "ADDI", 5: "EORI", 6: "CMPI"}[kind]
    size = _SIZE.get((op >> 6) & 3)
    if size is None:
        return None
    if op & 0x3F == 0x3C and name in ("ORI", "ANDI", "EORI") and size != 4:
        return Insn(op, name, size, variant="ccr" if size == 1 else "sr")
    ea = ea_all if ea_all and ea_all.mode in DATA_ALT else None
    return ea and Insn(op, name, size, dst=ea)


def _move(op):
    size = {1: 1, 3: 2, 2: 4}[op >> 12]
    src = _ea(op, ALL if size != 1 else DATA)
    if src is None:
        return None
    dst = _ea(op, ALTERABLE, 6, 9)
    if dst is None:
        return None
    if dst.mode == AN:
        return None if size == 1 else Insn(op, "MOVEA", size, src=src, dst=dst)
    return Insn(op, "MOVE", size, src=src, dst=dst)


def _group4(op):  # the miscellaneous ones
    if op & 0x01C0 == 0x01C0:
        ea = _ea(op, CONTROL)
        return ea and Insn(op, "LEA", 4, src=ea, rx=_rx(op))
    if op & 0x01C0 == 0x0180:
        ea = _ea(op, DATA)
        return ea and Insn(op, "CHK", 2, src=ea, rx=_rx(op))
    if op & 0x0100:
        return None
    top, size = (op >> 8) & 0xF, _SIZE.get((op >> 6) & 3)
    if top in (0, 2, 4, 6):
        if size is not None:
            ea = _ea(op, DATA_ALT)
            return ea and Insn(op, {0: "NEGX", 2: "CLR", 4: "NEG", 6: "NOT"}[top], size, dst=ea)
        if top == 0:
            ea = _ea(op, DATA_ALT)
            return ea and Insn(op, "MOVE_FROM_SR", 2, dst=ea)
        if top in (4, 6):
            ea = _ea(op, DATA)
            return ea and Insn(op, "MOVE_TO_CCR" if top == 4 else "MOVE_TO_SR", 2, src=ea)
        return None
    if top == 8:
        kind, mode = (op >> 6) & 3, (op >> 3) & 7
        if kind == 0:
            ea = _ea(op, DATA_ALT)
            return ea and Insn(op, "NBCD", 1, dst=ea)
        if kind == 1:
            if mode == 0:
                return Insn(op, "SWAP", 4, ry=_ry(op))
            ea = _ea(op, CONTROL)
            return ea and Insn(op, "PEA", 4, src=ea)
        if mode == 0:
            return Insn(op, "EXT", 2 if kind == 2 else 4, ry=_ry(op))
        ea = _ea(op, CONTROL_ALT | {PRE})
        return ea and Insn(op, "MOVEM", 2 if kind == 2 else 4, dst=ea, variant="to_mem")
    if top == 10:
        if size is not None:
            ea = _ea(op, DATA_ALT)
            return ea and Insn(op, "TST", size, dst=ea)
        ea = _ea(op, DATA_ALT)
        return ea and Insn(op, "TAS", 1, dst=ea)
    if top == 12:
        if not op & 0x80:
            return None
        ea = _ea(op, CONTROL | {POST})
        return ea and Insn(op, "MOVEM", 4 if op & 0x40 else 2, src=ea, variant="to_reg")
    if top == 14:
        kind = (op >> 6) & 3
        if kind == 2 or kind == 3:
            ea = _ea(op, CONTROL)
            return ea and Insn(op, "JSR" if kind == 2 else "JMP", 0, src=ea)
        if kind != 1:
            return None
        low = op & 0x3F
        if low < 0x10:
            return Insn(op, "TRAP", 0, data=Field(op & 15, 0, 4))
        if low < 0x20:
            return Insn(op, "LINK" if low < 0x18 else "UNLK", 0, ry=_ry(op))
        if low < 0x30:
            return Insn(op, "MOVE_USP", 4, ry=_ry(op), variant="to_usp" if low < 0x28 else "from_usp")
        name = {0x30: "RESET", 0x31: "NOP", 0x32: "STOP", 0x33: "RTE",
                0x35: "RTS", 0x36: "TRAPV", 0x37: "RTR"}.get(low)
        return name and Insn(op, name)
    return None


def _group5(op):  # ADDQ, SUBQ, Scc, DBcc
    size = _SIZE.get((op >> 6) & 3)
    if size is None:
        cond = CONDITIONS[(op >> 8) & 15]
        if (op >> 3) & 7 == 1:
            return Insn(op, "DBcc", 2, ry=_ry(op), cond=cond)
        ea = _ea(op, DATA_ALT)
        return ea and Insn(op, "Scc", 1, dst=ea, cond=cond)
    ea = _ea(op, ALTERABLE)
    if ea is None or (ea.mode == AN and size == 1):
        return None
    return Insn(op, "SUBQ" if op & 0x100 else "ADDQ", size, dst=ea, data=Field((op >> 9) & 7, 9))


def _group6(op):
    cond, short = CONDITIONS[(op >> 8) & 15], op & 0xFF
    name = {"T": "BRA", "F": "BSR"}.get(cond, "Bcc")
    return Insn(op, name, 1 if short else 2, cond=cond if name == "Bcc" else None,
                data=Field(short, 0, 8) if short else None)


def _moveq(op):
    return None if op & 0x100 else Insn(op, "MOVEQ", 4, rx=_rx(op), data=Field(op & 0xFF, 0, 8))


def _logic_div(op, name, div, bcd):  # groups 8 and C: OR/DIV/SBCD, AND/MUL/ABCD/EXG
    size = _SIZE.get((op >> 6) & 3)
    if size is None:
        ea = _ea(op, DATA)
        return ea and Insn(op, div[1] if op & 0x100 else div[0], 2, src=ea, rx=_rx(op))
    if op & 0x100:
        mode = (op >> 3) & 7
        if mode < 2:
            if size == 1:
                return Insn(op, bcd, 1, rx=_rx(op), ry=_ry(op), variant="mem" if mode else "reg")
            if name == "AND" and (size, mode) in ((2, 0), (2, 1), (4, 1)):
                kind = {(2, 0): "dd", (2, 1): "aa", (4, 1): "da"}[(size, mode)]
                return Insn(op, "EXG", 4, rx=_rx(op), ry=_ry(op), variant=kind)
            return None
        ea = _ea(op, MEM_ALT)
        return ea and Insn(op, name, size, dst=ea, rx=_rx(op), variant="to_mem")
    ea = _ea(op, DATA)
    return ea and Insn(op, name, size, src=ea, rx=_rx(op), variant="to_reg")


def _addsub(op, name):
    size = _SIZE.get((op >> 6) & 3)
    if size is None:
        return Insn(op, name + "A", 4 if op & 0x100 else 2, src=_ea(op, ALL), rx=_rx(op)) \
            if _ea(op, ALL) else None
    if op & 0x100:
        if (op >> 3) & 7 < 2:
            return Insn(op, name + "X", size, rx=_rx(op), ry=_ry(op), variant="mem" if op & 8 else "reg")
        ea = _ea(op, MEM_ALT)
        return ea and Insn(op, name, size, dst=ea, rx=_rx(op), variant="to_mem")
    ea = _ea(op, ALL if size != 1 else DATA)
    return ea and Insn(op, name, size, src=ea, rx=_rx(op), variant="to_reg")


def _groupB(op):  # CMP, CMPA, CMPM, EOR
    size = _SIZE.get((op >> 6) & 3)
    if size is None:
        ea = _ea(op, ALL)
        return ea and Insn(op, "CMPA", 4 if op & 0x100 else 2, src=ea, rx=_rx(op))
    if op & 0x100:
        if (op >> 3) & 7 == 1:
            return Insn(op, "CMPM", size, rx=_rx(op), ry=_ry(op))
        ea = _ea(op, DATA_ALT)
        return ea and Insn(op, "EOR", size, dst=ea, rx=_rx(op), variant="to_mem")
    ea = _ea(op, ALL if size != 1 else DATA)
    return ea and Insn(op, "CMP", size, src=ea, rx=_rx(op))


def _shift(op):
    size, kinds = _SIZE.get((op >> 6) & 3), ("AS", "LS", "ROX", "RO")
    way = "L" if op & 0x100 else "R"
    if size is None:
        if op & 0x800:
            return None
        ea = _ea(op, MEM_ALT)
        return ea and Insn(op, kinds[(op >> 9) & 3] + way, 2, dst=ea, variant="mem")
    name = kinds[(op >> 3) & 3] + way
    if op & 0x20:
        return Insn(op, name, size, rx=_rx(op), ry=_ry(op), variant="reg")
    return Insn(op, name, size, ry=_ry(op), data=Field((op >> 9) & 7, 9), variant="imm")


_GROUPS = (
    _group0, _move, _move, _move, _group4, _group5, _group6, _moveq,
    lambda op: _logic_div(op, "OR", ("DIVU", "DIVS"), "SBCD"),
    lambda op: _addsub(op, "SUB"),
    lambda op: Insn(op, "LINE_A"),
    _groupB,
    lambda op: _logic_div(op, "AND", ("MULU", "MULS"), "ABCD"),
    lambda op: _addsub(op, "ADD"),
    _shift,
    lambda op: Insn(op, "LINE_F"),
)


def extension_words(insn) -> int:
    """How many words follow the opcode word."""
    def of(ea):
        if ea is None:
            return 0
        if ea.mode == IMM:
            return 2 if insn.size == 4 else 1
        return {D16: 1, IDX: 1, PCD16: 1, PCIDX: 1, ABSW: 1, ABSL: 2}.get(ea.mode, 0)
    own = 0
    if insn.name in ("ORI", "ANDI", "SUBI", "ADDI", "EORI", "CMPI"):
        own = 2 if insn.size == 4 else 1
    elif insn.name in ("MOVEP", "MOVEM", "DBcc", "LINK", "STOP") or \
            (insn.name in ("BTST", "BCHG", "BCLR", "BSET") and insn.variant == "imm") or \
            (insn.name in ("BRA", "BSR", "Bcc") and insn.size == 2):
        own = 1
    return own + of(insn.src) + of(insn.dst)
