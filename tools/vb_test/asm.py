# SPDX-License-Identifier: GPL-3.0-or-later
"""A small V810 assembler for the test programs: Python calls instead of a text format.

    a = Asm(0x07000000)
    a.li(6, 0x0005F800)                  # any 32-bit constant, in two instructions
    a.label("loop")
    a.op("LD.H", 6, 10, 0x20)            # r10 = halfword at r6 + 0x20: always reg1, reg2, constant
    a.op("ST.H", 6, 10, 0x22)            # halfword at r6 + 0x22 = r10
    a.op("BNZ", to="loop")
    halves = a.done()                    # addresses filled in

Which instructions exist and how they are packed comes from tools/v810/isa.py, so what this writes is what
the decoder reads (test_vb_programs.py checks it).
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "v810"))

import isa  # noqa: E402

_PLAIN = {}
for _op, _row in isa.OPCODES.items():
    if _row[0] not in ("EXT", "BSTR"):
        _PLAIN.setdefault(_row[0], {})[_row[2] if len(_row) > 2 else None] = _op
_EXTENDED = {name: k for k, name in isa.EXTENDED.items()}
_BITS = {name: k for k, name in isa.BIT_STRINGS.items()}
_BRANCH = {"B" + name: k for k, name in enumerate(isa.CONDITIONS)}


class Asm:
    def __init__(self, base):
        self.base, self.halves, self.labels, self.fixes = base, [], {}, []

    def here(self):
        return self.base + 2 * len(self.halves)

    def label(self, name):
        assert name not in self.labels, name
        self.labels[name] = self.here()

    def op(self, name, reg1=0, reg2=0, imm=None, to=None):
        """reg1, reg2 and the constant as the instruction table names them; `to`: a label."""
        if name in _BRANCH:
            self.fixes.append((len(self.halves), to, "d9"))
            self.halves.append(4 << 13 | _BRANCH[name] << 9)
            return
        if name in _EXTENDED:
            self.halves += [0x3E << 10 | reg2 << 5 | reg1, _EXTENDED[name] << 10]
            return
        if name in _BITS:
            self.halves.append(0x1F << 10 | _BITS[name])
            return
        kinds = _PLAIN[name]
        if to is not None:
            self.fixes.append((len(self.halves), to, "d26"))
            self.halves += [kinds["d26"] << 10, 0]
        elif imm is None:
            self.halves.append(next(iter(kinds.values())) << 10 | reg2 << 5 | reg1)
        elif "s5" in kinds or "u5" in kinds:
            kind = "s5" if "s5" in kinds else "u5"
            assert (-16 if kind == "s5" else 0) <= imm < (16 if kind == "s5" else 32), (name, imm)
            self.halves.append(kinds[kind] << 10 | reg2 << 5 | imm & 31)
        else:
            kind = "s16" if "s16" in kinds else "u16"
            assert (-0x8000 if kind == "s16" else 0) <= imm < (0x8000 if kind == "s16" else 0x10000), (name, imm)
            self.halves += [kinds[kind] << 10 | reg2 << 5 | reg1, imm & 0xFFFF]

    def li(self, reg, value):
        """A 32-bit constant or a label's address."""
        if isinstance(value, str):
            self.fixes.append((len(self.halves), value, "li"))
            value = 0
        low = value & 0xFFFF
        self.op("MOVHI", 0, reg, (value - (low - 0x10000 if low >> 15 else low)) >> 16 & 0xFFFF)
        self.op("MOVEA", reg, reg, low - 0x10000 if low >> 15 else low)

    def call(self, name):
        self.op("JAL", to=name)

    def ret(self):
        self.op("JMP", 31)

    def word(self, value):
        """A word of data: a number or a label's address."""
        if isinstance(value, str):
            self.fixes.append((len(self.halves), value, "word"))
            value = 0
        self.halves += [value & 0xFFFF, value >> 16 & 0xFFFF]

    def align4(self):
        if self.here() & 2:
            self.halves.append(0)

    def done(self):
        for at, name, kind in self.fixes:
            to, h = self.labels[name], self.halves
            d = to - (self.base + 2 * at)
            if kind == "d9":
                assert -256 <= d < 256, "too far for a branch: " + name
                h[at] |= d & 0x1FE
            elif kind == "d26":
                h[at], h[at + 1] = h[at] | d >> 16 & 0x3FF, d & 0xFFFE
            elif kind == "word":
                h[at], h[at + 1] = to & 0xFFFF, to >> 16
            else:
                low = to & 0xFFFF
                h[at + 1] = (to + 0x8000) >> 16 & 0xFFFF
                h[at + 3] = low
        self.fixes = []
        return self.halves
