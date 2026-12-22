# SPDX-License-Identifier: GPL-3.0-or-later
"""Translates a PlayStation 2 program (an ELF for the main processor) into C++.

The first, small version: it proves that code built ahead gives the console's results, and measures
how much of a program can be found ahead. The shared MIPS code finder (tools/mips/flow.py) takes over
its search and its handling of jumps in the next stage; what the instructions mean stays as it is
(runtime/ps2/ee_ops.h).

How code is found: from the program's start, every branch, jump and call is followed. Numbers in the
program's data, and addresses put together by two instructions, that point at something that reads as
code are taken as starts too (function pointers, jump tables). What is missed is not lost: the running
program leaves for the interpreter there and comes back at the next known place.

The result has one C++ function per function of the program and a table of the places it can be
entered. Every call and return goes through that table, so threads can switch anywhere.

Usage:
  python tools/ps2/ee_translate.py GAME.ELF out.cpp [--report]
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "mips"))
import r5900  # noqa: E402

RAM = 32 << 20
SCRATCHPAD = 16 << 10


class ElfError(Exception):
    pass


def read_program(data):
    """(entry, [(address, bytes)]) of an ELF for the main processor. C++ twin: ps2::ReadProgram."""
    if len(data) < 52 or data[:7] != b"\x7fELF\x01\x01\x01":
        raise ElfError("not a 32-bit little-endian ELF file")
    kind, machine, _, entry, phoff = struct.unpack_from("<HHIII", data, 16)
    phsize, phnum = struct.unpack_from("<HH", data, 42)
    if machine != 8 or kind != 2:
        raise ElfError("not a program for the PlayStation 2's main processor")
    if phsize != 32 or phoff + phnum * 32 > len(data):
        raise ElfError("the program table is cut off")
    parts, together = [], 0
    for n in range(phnum):
        ptype, off, va, _, fsz, msz = struct.unpack_from("<6I", data, phoff + n * 32)
        if ptype != 1 or fsz == 0:
            continue
        if off + fsz > len(data) or fsz > msz:
            raise ElfError("a part of the program lies past the end of the file")
        scratchpad = va >> 28 == 7  # else RAM, seen at 0, 0x2..., 0x3... (uncached), 0x8... or 0xA... (the kernel's view)
        where, room = va & (0x0FFFFFFF if va >> 28 in (3, 7) else 0x1FFFFFFF), SCRATCHPAD if scratchpad else RAM
        if where + msz > room:
            raise ElfError(f"part {n} of the program doesn't fit the console's memory")
        together += fsz  # many parts may name the same place in the file
        if together > RAM + SCRATCHPAD:
            raise ElfError("the parts of the program together are bigger than the console's memory")
        parts.append((va, data[off:off + fsz]))
    if entry & 3 or not any(va <= entry < va + len(blob) for va, blob in parts):
        raise ElfError("the program's start address lies outside it" if parts else "the program is empty")
    return entry, parts


class Finder:
    """Which addresses are code, and where it can be entered."""

    def __init__(self, entry, parts):
        self.words = {}
        for va, blob in parts:
            va4 = (va + 3) & ~3
            blob = blob[va4 - va:]
            for n, w in enumerate(struct.unpack_from(f"<{len(blob) // 4}I", blob)):
                self.words[va4 + n * 4] = w
        self.code = {}       # address -> table row
        self.starts = set()  # functions
        self.leaders = set()  # places that can be entered or jumped to
        self.slots = set()   # addresses only seen as a delay slot
        self.todo = []
        self.entry = entry
        self.start(entry)
        self.follow()
        # Pointers in the data, until no new code turns up.
        tried = set()
        while True:
            found = [w for a, w in self.words.items()
                     if a not in self.code and w not in tried and w in self.words and not w & 3]
            found += [a for a in self.pairs() if a not in tried]
            tried.update(found)
            for a in found:
                if a not in self.code and self.reads_as_code(a):
                    self.start(a)
                elif a in self.code:
                    self.leaders.add(a)
            if not self.todo:
                break
            self.follow()

    def start(self, a):
        self.starts.add(a)
        self.lead(a)

    def lead(self, a):
        if a in self.words and a not in self.leaders:
            self.leaders.add(a)
            self.todo.append(a)

    def reads_as_code(self, a):
        """Does a straight run from here reach a jump without a word that is no instruction?"""
        for n in range(400):
            w = self.words.get(a + n * 4)
            if w is None:
                return False
            row = r5900.lookup(w)
            if row is None or (n == 0 and w == 0):
                return False
            if row[3] in (r5900.JUMP, r5900.JUMPREG):
                return True
        return False

    def pairs(self):
        """Addresses put together by lui and addiu / ori close behind it."""
        out = set()
        for a, row in self.code.items():
            if row[0] != "lui":
                continue
            w = self.words[a]
            reg, high = w >> 16 & 31, (w & 0xFFFF) << 16
            for b in range(a + 4, a + 40, 4):
                v = self.words.get(b, 0)
                if v >> 26 in (9, 13) and v >> 21 & 31 == reg:
                    low = v & 0xFFFF
                    t = (high | low) if v >> 26 == 13 else (high + low - (0x10000 if low & 0x8000 else 0)) & 0xFFFFFFFF
                    if t in self.words and not t & 3:
                        out.add(t)
        return out

    def follow(self):
        while self.todo:
            a = self.todo.pop()
            while a in self.words and a not in self.code:
                w = self.words[a]
                row = r5900.lookup(w)
                if row is None:
                    break
                self.code[a] = row
                flow = row[3]
                if flow == r5900.PLAIN:
                    a += 4
                    continue
                if flow == r5900.TRAP:
                    self.lead(a + 4)
                    break
                self.slots.add(a + 4)
                if flow != r5900.JUMPREG:
                    t = r5900.branch_target(w, a)
                    if row[0] == "jal" and t in self.words:
                        self.start(t)
                    else:
                        self.lead(t)
                if flow in (r5900.BRANCH, r5900.LIKELY) or links(row):
                    self.lead(a + 8)
                break


def links(row):
    return row[0] in ("jal", "jalr") or row[0].startswith(("bltzal", "bgezal"))


class Writer:
    """Compiles what lies in the same view of the memory as the program's start; the table of places to enter
    has a line for every address in between, so it can't reach from one view to another. The interpreter
    runs the rest."""

    def __init__(self, finder):
        self.f = finder
        starts = sorted(finder.starts)
        self.owner = {}  # leader -> the function it lies in
        n = -1
        for a in sorted(finder.leaders):
            while n + 1 < len(starts) and starts[n + 1] <= a:
                n += 1
            if a in finder.code and self.can_compile(a) and a // RAM == finder.entry // RAM:
                self.owner[a] = starts[max(n, 0)]
        self.compiled = set()

    def slot(self, a):
        """The table row of the delay slot after `a`, or None when only the interpreter may do it."""
        w = self.f.words.get(a + 4)
        row = r5900.lookup(w) if w is not None else None
        return row if row and row[3] in (r5900.PLAIN, r5900.TRAP) else None

    def can_compile(self, a):
        row = self.f.code[a]
        return row[3] in (r5900.PLAIN, r5900.TRAP) or self.slot(a) is not None

    def op(self, a):
        w = self.f.words[a]
        self.compiled.add(a)
        return f"ee::op_{r5900.lookup(w)[0]}(s, 0x{w:08X}u);"

    def slot_and_go(self, a, to):
        """The delay slot of the branch at `a`, then on to `to`."""
        if self.slot(a)[3] == r5900.PLAIN:
            return f"{self.op(a + 4)} {self.go(a, to)}"
        # A trap (the "break" compilers put after a division): it must know where the program goes on.
        return (f"s.pc = 0x{to:08X}u; {self.op(a + 4)} if (s.pc != 0x{to:08X}u || s.cycles >= s.until) return; "
                f"{self.go(a, to)}")

    def go(self, frm, to):
        if self.owner.get(to) != self.here:
            return f"{{ s.pc = 0x{to:08X}u; return; }}"
        if to <= frm:  # a loop: look at the clock
            return f"{{ s.pc = 0x{to:08X}u; if (s.cycles >= s.until) return; goto L_{to:08X}; }}"
        return f"goto L_{to:08X};"

    def block(self, a, out):
        out.append(f"L_{a:08X}:")
        count = 0
        while True:
            row = self.f.code.get(a)
            if row is None or not self.can_compile(a):
                out.append(f"    s.cycles += {count}; s.pc = 0x{a:08X}u; return;")
                return
            name, flow, w = row[0], row[3], self.f.words[a]
            if flow == r5900.PLAIN:
                count += 1
                if name == "mfc0":  # may read the clock
                    out.append(f"    s.cycles += {count};")
                    count = 0
                out.append("    " + self.op(a))
                a += 4
                if a in self.owner:
                    out.append(f"    s.cycles += {count};")
                    out.append("    " + self.go(a - 4, a))
                    return
                continue
            if flow == r5900.TRAP:
                out.append(f"    s.cycles += {count + 1}; s.pc = 0x{a + 4:08X}u; {self.op(a)}")
                out.append(f"    if (s.pc != 0x{a + 4:08X}u || s.cycles >= s.until) return;")
                out.append("    " + self.go(a, a + 4))
                return
            self.compiled.add(a)
            out.append(f"    s.cycles += {count + 2};")
            link = f" ee::Link(s, {w >> 11 & 31 if name == 'jalr' else 31}, 0x{a:08X}u);" if links(row) else ""
            if flow == r5900.JUMPREG:
                out.append(f"    {{ const uint32_t to = ee::op_{name}(s, 0x{w:08X}u);{link}")
                out.append(f"      s.pc = to; {self.op(a + 4)} return; }}")
                return
            to = r5900.branch_target(w, a)
            if flow == r5900.JUMP:
                out.append(f"   {link} {self.slot_and_go(a, to)}")
                return
            out.append(f"    {{ const bool t = ee::op_{name}(s, 0x{w:08X}u);{link}")
            out.append(f"      if (t) {{ {self.slot_and_go(a, to)} }}")
            if flow == r5900.LIKELY:
                out.append(f"      s.cycles--; {self.go(a, a + 8)} }}")
            else:
                out.append(f"      {self.slot_and_go(a, a + 8)} }}")
            return

    def write(self):
        out = ["// Made by tools/ps2/ee_translate.py from a program file. Don't publish: it is that program.",
               '#include "ps2/ee_ops.h"', "", "namespace", "{"]
        by_function = {}
        for a, fn in self.owner.items():
            by_function.setdefault(fn, []).append(a)
        for fn, leaders in sorted(by_function.items()):
            self.here = fn
            out += [f"void f_{fn:08X}(ee::State& s)", "{", "    switch (s.pc)", "    {"]
            out += [f"    case 0x{a:08X}u: goto L_{a:08X};" for a in sorted(leaders)]
            out += ["    default: return;", "    }"]
            for a in sorted(leaders):
                self.block(a, out)
            out.append("}")
        out += ["} // namespace", ""]
        low, high = min(self.owner), max(self.owner)
        out.append("#if defined(_WIN32)\n#define EXPORT extern \"C\" __declspec(dllexport)\n#else")
        out.append("#define EXPORT extern \"C\" __attribute__((visibility(\"default\")))\n#endif")
        out.append(f"EXPORT const uint32_t ee_base = 0x{low:08X}u, ee_count = {(high - low) // 4 + 1};")
        out.append(f"EXPORT void (*ee_entry[{(high - low) // 4 + 1}])(ee::State&) = {{}};")
        out.append("// Filled when the library is loaded, so that the gaps between two parts take no room in this file.")
        out.append("static const struct { uint32_t address; void (*function)(ee::State&); } places[] = {")
        out += [f"    {{0x{a:08X}u, f_{fn:08X}}}," for a, fn in sorted(self.owner.items())]
        out += ["};", "static const bool filled = [] {", "    for (const auto& p : places)",
                "        ee_entry[(p.address - ee_base) / 4] = p.function;", "    return true;", "}();"]
        return "\n".join(out) + "\n"


def translate(data):
    """(C++ text, facts) of a program file's bytes."""
    entry, parts = read_program(data)
    finder = Finder(entry, parts)
    writer = Writer(finder)
    if entry not in writer.owner:
        raise ElfError("there is no code at the program's start address")
    text = writer.write()
    return text, {"instructions found": len(set(finder.code) | finder.slots), "compiled": len(writer.compiled),
                  "functions": len(finder.starts), "places to enter": len(writer.owner)}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("elf")
    ap.add_argument("out")
    ap.add_argument("--report", action="store_true", help="say how much was found")
    a = ap.parse_args()
    with open(a.elf, "rb") as f:
        data = f.read()
    try:
        text, facts = translate(data)
    except ElfError as e:
        print(f"{a.elf}: {e}", file=sys.stderr)
        return 1
    with open(a.out, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    if a.report:
        print(", ".join(f"{k} {v}" for k, v in facts.items()))
    return 0


if __name__ == "__main__":
    sys.exit(main())
