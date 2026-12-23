# SPDX-License-Identifier: GPL-3.0-or-later
"""The NEC V30MZ's instructions as bytes: prefixes, how long each is, and where it goes on.

    insn = decode(read_byte, addr)      # read_byte(20-bit address) -> 0..255, or None

What they do is in semantics.py. The V30MZ (WonderSwan) runs the 80186's instructions; the extra ones of NEC's
older V20 and V30 aren't there. A byte that means nothing is an instruction that does nothing. From the public
WonderSwan documentation (WSdev wiki) and Core/WS/WsCpu.cpp of MesenCE (https://github.com/nesdev-org/MesenCE, commit
b21adf2), Copyright (C) 2014-2026 Sour, 2026 contributors, GPL-3.0-or-later.
"""

from dataclasses import dataclass

ES, CS, SS, DS = range(4)
SEGMENT_PREFIX = {0x26: ES, 0x2E: CS, 0x36: SS, 0x3E: DS}
PREFIXES = frozenset((*SEGMENT_PREFIX, 0xF0, 0xF2, 0xF3))
MOST_PREFIXES = 14  # more than anybody writes; the interpreter has no limit

ALU = ("ADD", "OR", "ADC", "SBB", "AND", "SUB", "XOR", "CMP")
CONDITION = ("O", "NO", "C", "NC", "Z", "NZ", "BE", "A", "S", "NS", "P", "NP", "L", "GE", "LE", "G")

NAMES = {0x8D: "LEA", 0x90: "NOP", 0x9A: "CALL far", 0xC2: "RET", 0xC3: "RET", 0xCA: "RET far", 0xCB: "RET far", 0xCC: "INT 3", 0xCD: "INT",
         0xCF: "IRET", 0xE0: "LOOPNZ", 0xE1: "LOOPZ", 0xE2: "LOOP", 0xE3: "JCXZ", 0xE8: "CALL", 0xE9: "JMP", 0xEA: "JMP far", 0xEB: "JMP",
         0xF4: "HLT", 0xA4: "MOVS", 0xA5: "MOVS", 0xA6: "CMPS", 0xA7: "CMPS", 0xAA: "STOS", 0xAB: "STOS", 0xAC: "LODS", 0xAD: "LODS",
         0xAE: "SCAS", 0xAF: "SCAS", 0x6C: "INS", 0x6D: "INS", 0x6E: "OUTS", 0x6F: "OUTS"}


def has_modrm(op):
    return (op < 0x40 and op & 7 < 4) or op in (0x62, 0x69, 0x6B, 0xC0, 0xC1, 0xC4, 0xC5, 0xC6, 0xC7) or 0x80 <= op <= 0x8F or \
        0xD0 <= op <= 0xD3 or op in (0xF6, 0xF7, 0xFE, 0xFF)


def constant_size(op, modrm):
    """Bytes of constants behind the opcode (and the address)."""
    if op < 0x40 and op & 7 in (4, 5):
        return 1 + (op & 1)
    if 0x70 <= op <= 0x7F or op in (0x6A, 0x6B, 0x80, 0x82, 0x83, 0xA8, 0xC0, 0xC1, 0xC6, 0xCD, 0xD4, 0xD5, 0xEB) or \
            0xB0 <= op <= 0xB7 or 0xD8 <= op <= 0xDF or 0xE0 <= op <= 0xE7:
        return 1
    if op in (0x68, 0x69, 0x81, 0xA9, 0xC2, 0xC7, 0xCA, 0xE8, 0xE9) or 0xA0 <= op <= 0xA3 or 0xB8 <= op <= 0xBF:
        return 2
    if op == 0xC8:
        return 3
    if op in (0x9A, 0xEA):
        return 4
    if op in (0xF6, 0xF7) and modrm >> 3 & 7 == 0:
        return 1 + (op & 1)
    return 0


def address_size(modrm):
    mode, rm = modrm >> 6, modrm & 7
    return 2 if mode == 2 or (mode == 0 and rm == 6) else 1 if mode == 1 else 0


@dataclass(frozen=True)
class Insn:
    data: bytes       # all of it, prefixes first
    prefixes: int     # how many
    over: int         # segment prefix: ES CS SS DS, or None
    rep: int          # 0 none, 1 REPNE, 2 REP / REPE
    op: int
    modrm: int        # or None

    @property
    def size(self):
        return len(self.data)

    @property
    def field(self):  # of the byte behind the opcode: a register, or which of eight instructions
        return self.modrm >> 3 & 7

    def constant(self, size, at=None):
        """The number in the last bytes (or at `at` from the end)."""
        end = len(self.data) if at is None else len(self.data) - at
        return int.from_bytes(self.data[end - size:end], "little")

    @property
    def string(self):  # INS OUTS MOVS CMPS STOS LODS SCAS: what REP repeats
        return 0x6C <= self.op <= 0x6F or 0xA4 <= self.op <= 0xA7 or 0xAA <= self.op <= 0xAF

    @property
    def moves_cs(self):
        return self.op == 0x8E and self.field & 3 == CS

    @property
    def text(self):  # for comments and tests: prefixes, name, all bytes
        name = ("%s" % ALU[self.op >> 3] if self.op < 0x40 and self.op & 7 < 6 else
                "J" + CONDITION[self.op & 15] if self.op >> 4 == 7 else
                NAMES.get(self.op, "op"))
        return "%s%s (%s)" % ({0: "", 1: "REPNE ", 2: "REP "}[self.rep], name, self.data.hex(" "))

    # --- where the program goes on
    @property
    def near(self):
        """Distance of a jump or call from the next instruction, or None."""
        if 0x70 <= self.op <= 0x7F or 0xE0 <= self.op <= 0xE3 or self.op == 0xEB:
            v = self.constant(1)
            return v - 256 if v > 127 else v
        return self.constant(2) if self.op in (0xE8, 0xE9) else None

    @property
    def far(self):
        """(segment, offset) of a far call or jump, or None."""
        return (self.constant(2), self.constant(2, 2)) if self.op in (0x9A, 0xEA) else None

    @property
    def calls(self):
        return self.op in (0x9A, 0xE8) or (self.op in (0xFE, 0xFF) and self.field in (2, 3))

    @property
    def ends(self):
        """Never goes on to the next instruction by itself (a call comes back there)."""
        return self.op in (0xE8, 0xE9, 0xEB, 0x9A, 0xEA, 0xC2, 0xC3, 0xCA, 0xCB, 0xCF, 0xCC, 0xCD, 0xF4) or \
            (self.op in (0xFE, 0xFF) and 2 <= self.field <= 5)

    @property
    def comes_back(self):
        """Ends, but what follows is entered later: calls, software interrupts, HLT."""
        return self.calls or self.op in (0xCC, 0xCD, 0xF4)


def decode(read_byte, addr):
    """The instruction at a 20-bit address, or None where bytes are missing."""
    data, over, rep = bytearray(), None, 0

    def take():
        b = read_byte((addr + len(data)) & 0xFFFFF)
        if b is None:
            raise EOFError
        data.append(b)
        return b

    try:
        op = take()
        while op in PREFIXES:
            if len(data) > MOST_PREFIXES:
                return None
            over = SEGMENT_PREFIX.get(op, over)
            rep = {0xF2: 1, 0xF3: 2}.get(op, rep)
            op = take()
        prefixes = len(data) - 1
        modrm = take() if has_modrm(op) else None
        for _ in range((address_size(modrm) if modrm is not None else 0) + constant_size(op, modrm or 0)):
            take()
    except EOFError:
        return None
    return Insn(bytes(data), prefixes, over, rep, op, modrm)
