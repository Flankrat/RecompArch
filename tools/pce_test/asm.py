# SPDX-License-Identifier: GPL-3.0-or-later
"""A few lines of HuC6280 assembler, for test programs written in Python.

    a = Asm(0xE000)
    a("LDA", "#", 5); a.label("loop"); a("BNE", "rel", "loop"); a("RMB3", "zp", 0x10)
    code = a.bytes()

The operand is a number, a label's name (its address; "<name" and ">name" are its halves) or, for the modes with several,
a tuple. Modes are named as in tools/huc6280/isa.py.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from huc6280.isa import TABLE  # noqa: E402

OPS = {}
for insn in reversed(TABLE):  # (of several opcodes with one name the lowest counts)
    OPS[insn.text.split()[0], insn.mode] = insn.op


class Asm:
    def __init__(self, org):
        self.org, self.out, self.labels, self.later = org, bytearray(), {}, []

    @property
    def here(self):
        return self.org + len(self.out)

    def label(self, name):
        assert name not in self.labels, name
        self.labels[name] = self.here

    def __call__(self, name, mode="", *values):
        """One instruction."""
        self.out.append(OPS[name, mode])
        kinds = {"": "", "a": "", "rel": "r", "zprel": "br", "#abs": "bw", "#absx": "bw", "#zp": "bb", "#zpx": "bb", "block": "www"}.get(
            mode, "w" if "abs" in mode else "b")
        assert len(kinds) == len(values), (name, mode, values)
        for kind, v in zip(kinds, values):
            self.value(kind, v)

    def value(self, kind, v):
        """kind: b a byte, w two, r the distance from behind it."""
        if isinstance(v, str):
            self.later.append((len(self.out), kind, v))
            v = 0
        elif kind == "r":
            v = v - (self.here + 1) & 0xFF
        self.out += v.to_bytes(2 if kind == "w" else 1, "little")

    def bytes(self):
        for at, kind, name in self.later:
            v = self.labels[name.lstrip("<>")]
            if name[0] in "<>":
                v = v & 0xFF if name[0] == "<" else v >> 8
            if kind == "r":
                v -= self.org + at + 1
                assert -128 <= v < 128, "%s is too far away" % name
                v &= 0xFF
            self.out[at:at + (2 if kind == "w" else 1)] = v.to_bytes(2 if kind == "w" else 1, "little")
        self.later = []
        return bytes(self.out)
