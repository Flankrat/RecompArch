# SPDX-License-Identifier: GPL-3.0-or-later
"""A few lines of Z80 assembler, for test programs written in Python.

    a = Asm(0)
    a("LD A,n", 5); a.label("loop"); a("DJNZ e", "loop"); a("LD (nn),A", 0xC000)
    code = a.bytes()

Instructions are written as in tools/z80/isa.py, whose table this reads: n is a byte, nn two, e where to jump, d the distance from
IX or IY. The operands follow in that order: numbers, or a label's name (its address; "<name" and ">name" are its halves).
"""

import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from z80.isa import describe  # noqa: E402

OPS = {}
for prefix in ("", "CB", "ED", "DD", "FD"):
    for op in range(256):
        if prefix or op not in (0xCB, 0xDD, 0xED, 0xFD):
            OPS.setdefault(describe(prefix, op).text, bytes.fromhex(prefix) + bytes([op]))


class Asm:
    def __init__(self, org):
        self.org, self.out, self.labels, self.later = org, bytearray(), {}, []

    @property
    def here(self):
        return self.org + len(self.out)

    def label(self, name):
        assert name not in self.labels, name
        self.labels[name] = self.here

    def __call__(self, text, *values):
        self.out += OPS[text]
        kinds = re.findall(r"\bnn\b|\bn\b|\be\b|\bd\b", text)
        assert len(kinds) == len(values), (text, values)
        for kind, v in zip(kinds, values):
            if isinstance(v, str):
                self.later.append((len(self.out), kind, v))
                v = 0
            self.out += (v & (0xFFFF if kind == "nn" else 0xFF)).to_bytes(2 if kind == "nn" else 1, "little")

    def raw(self, *data):
        """Bytes, or labels' addresses."""
        for v in data:
            if isinstance(v, str):
                self.later.append((len(self.out), "nn", v))
                v = bytes(2)
            self.out += bytes(v) if isinstance(v, (bytes, bytearray)) else bytes([v])

    def pad(self, address, value=0):
        assert self.here <= address, "%X is behind %X" % (self.here, address)
        self.out += bytes([value]) * (address - self.here)

    def bytes(self):
        for at, kind, name in self.later:
            v = self.labels[name.lstrip("<>")]
            if name[0] in "<>":
                v = v & 0xFF if name[0] == "<" else v >> 8
            if kind == "e":
                v -= self.org + at + 1
                assert -128 <= v < 128, "%s is too far away" % name
                v &= 0xFF
            self.out[at:at + (2 if kind == "nn" else 1)] = v.to_bytes(2 if kind == "nn" else 1, "little")
        self.later = []
        return bytes(self.out)
