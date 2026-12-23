# SPDX-License-Identifier: GPL-3.0-or-later
"""What the descriptions of the SPC700 and the 65816 (their semantics.py) share: the C lines of one
instruction, collected."""


class Lines:
    def __init__(self):
        self.lines, self.temps = [], 0

    def out(self, text):
        self.lines.append(text)

    def temp(self, expr, name="t"):
        """A new C variable holding `expr`; returns its name."""
        self.temps += 1
        v = "%s%d" % (name, self.temps)
        self.out("const uint32_t %s = %s;" % (v, expr))
        return v


def signed8(v):
    """A relative jump's byte as a Python number."""
    return v - ((v & 0x80) << 1)
