# SPDX-License-Identifier: GPL-3.0-or-later
"""Recognises PPU instructions (PlayStation 3's main processor), from the one list in
runtime/ps3/ppu/ppu_isa.inc that the C++ side uses too."""
import functools
import pathlib
import re

_LIST = pathlib.Path(__file__).resolve().parents[2] / "runtime" / "ps3" / "ppu" / "ppu_isa.inc"
# form: which of the last 11 bits count, and how far the extended opcode is moved up
_FORMS = {"D": (0, 0), "DS": (3, 0), "X": (0x7FE, 1), "XO": (0x3FE, 1), "XS": (0x7FC, 2), "A": (0x3E, 1),
          "VA": (0x3F, 0), "VX": (0x7FF, 0), "VC": (0x3FF, 0)}
_OWN_PRIMARY = {"MD": 30, "XO": 31, "XS": 31, "VA": 4, "VX": 4, "VC": 4}


def _read():
    table = {}
    for line in _LIST.read_text(encoding="utf-8").splitlines():
        for form, inside in re.findall(r"\b([A-Z]+)\(([^)]*)\)", line.split("//")[0]):
            name, *numbers = [p.strip() for p in inside.split(",")]
            numbers = [int(n) for n in numbers]
            primary = _OWN_PRIMARY.get(form)
            if primary is None:
                primary = numbers.pop(0)
            x = numbers[0] if numbers else 0
            mask, up = ((0x1C, 2) if x < 8 else (0x1E, 1)) if form == "MD" else _FORMS[form]
            table.setdefault(primary, []).append((mask, x << up, name, form))
    return table


_TABLE = _read()


@functools.lru_cache(maxsize=1 << 18)
def _lookup(primary, low):
    for mask, value, name, form in _TABLE.get(primary, ()):
        if low & mask == value:
            return name, form
    return None, None


def decode(word):
    """The instruction's name as in ppu_isa.inc, or None."""
    return _lookup(word >> 26, word & 0x7FF)[0]


def rt(w): return w >> 21 & 31
def ra(w): return w >> 16 & 31
def rb(w): return w >> 11 & 31
def si(w): return (w & 0xFFFF) - ((w & 0x8000) << 1)


def branch_target(word, at):
    """Of b and bc."""
    if word >> 26 == 18:
        move = (word & 0x3FFFFFC) - ((word & 0x2000000) << 1)
    else:
        move = (word & 0xFFFC) - ((word & 0x8000) << 1)
    return (move + (0 if word & 2 else at)) & 0xFFFFFFFF


def always(word):
    """Whether a bc, bclr or bcctr goes in any case."""
    return rt(word) & 0x14 == 0x14


_LOADS = {"lwz", "lbz", "lhz", "lha", "ld", "lwa", "ldx", "lwzx", "lbzx", "lhzx", "lhax", "lwax", "lwbrx", "lhbrx", "ldbrx", "lwarx",
          "ldarx", "mfcr", "mfspr", "mftb"}
_SUMS = {"mulli", "subfic", "addic", "addic_rc", "addi", "addis"}


def written(word):
    """The general registers an instruction changes (a called function's not included)."""
    name, form = _lookup(word >> 26, word & 0x7FF)
    if name is None:
        return ()
    primary = word >> 26
    if name in _LOADS or name in _SUMS or form == "XO":
        return (rt(word),)
    if 20 <= primary <= 29 or primary == 30 or form == "XS":
        return (ra(word),)
    if name in ("lmw",):
        return tuple(range(rt(word), 32))
    if name in ("lswi", "lswx"):
        return tuple(range(32))
    if name.endswith("u") and 32 <= primary <= 62 or name.endswith("ux") and primary == 31:
        load = name.startswith("l") and not name.startswith("lf")
        return (rt(word), ra(word)) if load else (ra(word),)
    if form == "X" and primary == 31 and name in ("slw", "cntlzw", "sld", "and_", "cntlzd", "andc", "nor", "eqv", "xor_", "orc", "or_", "nand",
                                                  "srw", "srd", "sraw", "srad", "srawi", "extsh", "extsb", "extsw"):
        return (ra(word),)
    return ()
