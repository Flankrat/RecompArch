#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Recompiles a Genesis / Mega Drive game's file into C: its 68000 code, and the Z80 sound programs
earlier sessions of the game were heard running.

  python tools/genesis/md_recomp.py game.md --out <folder> [--missed <missed_code.txt>]

WHERE CODE IS. The 68000 starts at the addresses in the first 256 bytes of the file, and flow.py follows
it from there. What only a jump through a register leads to isn't seen that way. Three things find
more of it:
  - the game's list of missed code (runtime/retro/retro_code.h): places the interpreter had to run;
  - addresses the found code loads into a register or stores as they are (a routine handed to another);
  - what lies right behind a found routine: compilers and people put one routine behind the other.
The last two are guesses, so such a place has to look like code to its end (plausible()). A wrong guess
costs a function nobody enters, never a wrong result: compiled code only runs where the processor is.

SOUND PROGRAMS. The Z80's code isn't in a known place of the file, often packed. The game copies it into
the Z80's memory, and a session notes that memory when it runs there uncompiled. Notes of the same
program are put together here; several programs may use the same addresses. Many sound programs change
their own code (a number inside an instruction that says which channel is next): the instructions that
aren't the same in all notes are left to the interpreter, and the functions end before them. Otherwise
a function would fit one state of its bytes only, and every state would look like another program.

Code beyond the first 4 MB (a few games switch banks) and 68000 code in RAM stay interpreted.
"""

import argparse
import os
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from m68k import emit_blocks as m68k_blocks  # noqa: E402
from m68k.flow import ENDS, find_code, known_target  # noqa: E402
from m68k.isa import IMM, decode, extension_words  # noqa: E402
from z80 import emit_blocks as z80_blocks  # noqa: E402
from z80.flow import Code, find_code as find_z80_code  # noqa: E402

ROM_END = 0x400000
SOUND_RAM = 0x2000
HEAD = ('/* Made by tools/genesis/md_recomp.py from the player\'s own game: never publish it. */\n'
        '#include "sega_game.h"\n\n')


def rom_reader(rom):
    size = min(len(rom), ROM_END)

    def read_word(a):
        return rom[a] << 8 | rom[a + 1] if 0 <= a < size - 1 and not a & 1 else None
    return read_word


def plausible(read_word, start, known, limit=3000):
    """Whether what starts there reads like a routine: every way through it leads to a return, a jump or
    into known code, without a word that is no instruction."""
    if start & 1 or start < 0x200:
        return False
    todo, seen = [start], set()
    while todo:
        addr = todo.pop()
        while addr not in seen and addr not in known:
            op = read_word(addr)
            insn = decode(op) if op is not None else None
            # (0000 0000 is ORI.B #0,D0, which no program needs: it is empty space)
            if insn is None or insn.name in ("ILLEGAL", "LINE_A", "LINE_F") or (op == 0 and read_word(addr + 2) == 0):
                return False
            seen.add(addr)
            if len(seen) > limit:
                return False
            n = extension_words(insn)
            words = [read_word(addr + 2 + 2 * k) for k in range(n + 1)]
            if None in words:
                return False
            to = known_target(addr, insn, words)
            if to is not None:
                if to & 1 or (read_word(to) is None and to < 0xE00000):
                    return False
                if insn.name in ("BRA", "Bcc", "DBcc", "BSR"):
                    todo.append(to)
            if insn.name in ENDS:
                break
            addr += 2 + 2 * n
    return True


def find(rom, places=()):
    """All 68000 code of the file: (flow.Code, how many starts were guesses)."""
    read_word = rom_reader(rom)
    entries = [int.from_bytes(rom[4 * v:4 * v + 4], "big") for v in range(1, 64)]
    entries = {a for a in entries if a & 1 == 0 and 0x100 <= a < ROM_END} | set(places)
    code, guesses, looked_at, tried = find_code(read_word, sorted(entries)), 0, 0, set()
    while True:
        more = set()
        for addr, (insn, words) in list(code.insns.items())[looked_at:]:   # (in the order they were found)
            n = extension_words(insn)
            behind = addr + 2 + 2 * n
            if insn.name in ENDS and behind not in code.insns:
                while read_word(behind) in (0x4E71, 0) and behind < addr + 18:   # (filled up to a round address)
                    behind += 2
                more.add(behind)
            named = None
            if insn.name == "LEA" or insn.name == "PEA":
                named = known_address(insn.src, words, addr + 2)
            elif insn.size == 4 and insn.src is not None and insn.src.mode == IMM:
                named = words[0] << 16 | words[1]
            if named is not None and 0x200 <= named < ROM_END:
                more.add(named)
        looked_at = len(code.insns)
        new = [a for a in sorted(more - tried) if a not in code.insns and plausible(read_word, a, code.insns)]
        tried |= more
        if not new:
            return code, guesses
        guesses += len(new)
        find_code(read_word, new, code)


def known_address(ea, words, at):
    from m68k.flow import _constant
    return _constant(ea, words, at, {})


def read_missed(path):
    """The game's list of code that ran uncompiled: (addresses in the file, [(address, sound memory)]).
    A line that can't be read is skipped: the list only ever makes more code compiled."""
    places, sound = [], []
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            lines = f.read().splitlines()
    except OSError:
        return places, sound
    for line in lines:
        w = line.split()
        try:
            if len(w) == 4 and w[:2] == ["m68k", "rom"]:
                places.append(int(w[2], 16))
            elif len(w) == 6 and w[:2] == ["z80", "ram"]:
                addr, first, data = int(w[2], 16), int(w[4], 16), bytes.fromhex(w[5])
                if first == 0 and addr < len(data) <= SOUND_RAM:
                    sound.append((addr, data))
        except ValueError:
            continue
    return [p for p in places if not p & 1 and p < ROM_END], sound


def bytes_of(code):
    return {a + k for a, (_, n) in code.insns.items() for k in range(n)}


class SoundProgram:
    """One program in the sound memory, put together from notes: the memory of the first, the code
    reached from every place the notes entered it at, and the bytes of that code that change."""

    def __init__(self, data, code):
        self.data, self.code, self.known, self.changing = data, code, bytes_of(code), set()

    def read_byte(self, a):
        return self.data[a] if a < len(self.data) else None

    def take(self, data, theirs):
        """Whether the note (its memory, the code reached in it) is of this program: all the code known
        so far is there, but for a few bytes. What makes another program is measured, not known: here
        one byte in sixteen of all the code, or one in four of what the note reaches."""
        if len(data) != len(self.data):
            return False
        reached = bytes_of(theirs)
        differ = {a for a in self.known | reached if self.data[a] != data[a]}
        if 16 * len(differ) > len(self.known | reached) or 4 * len(differ & reached) > len(reached):
            return False
        self.changing |= differ
        self.known |= reached
        self.code.leaders |= theirs.leaders
        for addr, insn in theirs.insns.items():
            self.code.insns.setdefault(addr, insn)
        return True

    def settled(self):
        """The code whose bytes stay as they are, and the addresses of the other instructions."""
        left = {a for a, (_, n) in self.code.insns.items() if any(a + k in self.changing for k in range(n))}
        return Code({a: i for a, i in self.code.insns.items() if a not in left}, self.code.leaders), sorted(left)

    def functions(self, prefix):
        """As emit_blocks.emit_functions, and the table's lines for the instructions left out: no
        function and no bytes (sega_z80.c doesn't note such a place as missed)."""
        code, left = self.settled()
        return list(z80_blocks.emit_functions(self.read_byte, code, prefix)), [(a, "0", a, 0, 0) for a in left]


def sound_programs(notes):
    out = []
    for addr, data in notes:
        code = find_z80_code(lambda a: data[a] if a < len(data) else None, [addr])
        if not any(p.take(data, code) for p in out):
            out.append(SoundProgram(data, code))
    return out


def write_if_changed(path, text):
    try:
        with open(path, encoding="utf-8") as f:
            if f.read() == text:
                return
    except OSError:
        pass
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


def pieces(functions, limit, first=0, size=ROM_END):
    """Which functions share a C file: a stretch of the game's addresses, halved for as long as it holds
    more than `limit` instructions. functions: [(first address, instructions, text)] in the order of their
    addresses. Yields (first address of the stretch, its functions).

    Cut by address and not by counting along the way: several cores can compile the files, and a routine
    found later changes its own stretch and leaves all the other files as they were."""
    if len(functions) > 1 and sum(f[1] for f in functions) > limit:
        half = size // 2
        yield from pieces([f for f in functions if f[0] < first + half], limit, first, half)
        yield from pieces([f for f in functions if f[0] >= first + half], limit, first + half, size - half)
    elif functions:
        yield first, functions


def recompile(rom, name, out_dir, missed=((), ()), per_file=1000):
    """Writes the C files. Returns (files, what was found, in words). per_file: about how many
    instructions a file of 68000 code may hold (one function is never cut)."""
    code, guesses = find(rom, missed[0])
    os.makedirs(out_dir, exist_ok=True)
    files, m68k_rows, z80_rows, declared = [], [], [], []

    def write(which, texts):
        path = os.path.join(out_dir, f"{name}_{which}.c")
        write_if_changed(path, HEAD + "\n".join(texts))
        files.append(path)

    def add(functions, rows, cpu):
        """Takes the functions' lines for the table and their declarations; returns them for pieces()"""
        out = []
        for fn, body, table in functions:
            assert body.startswith("static void ")
            declared.append(f"HIDDEN void {fn}({cpu}* c);")
            rows += table
            out.append((table[0][2], body.count("\n    { /* "), "HIDDEN " + body[len("static "):]))
        return out
    m68k = add(m68k_blocks.emit_functions(rom_reader(rom), code, "m"), m68k_rows, "M68k")
    for first, group in pieces(m68k, per_file):
        write(f"{first:06X}", [f[2] for f in group])
    sounds, seen, left_out = sound_programs(missed[1]), set(), set()
    for i, p in enumerate(sounds):
        # (a routine two programs share is kept once)
        fresh = []
        functions, left = p.functions(f"s{i}")
        left_out |= set(left)
        for fn, body, table in functions:
            key = (table[0][2:], tuple(r[0] for r in table))
            if key not in seen:
                seen.add(key)
                fresh.append((fn, body, table))
        if fresh:
            write(f"sound{i}", [f[2] for f in add(fresh, z80_rows, "Z80")])

    def rows(kind, table):
        lines = "".join("    {0x%X, %s, 0x%X, %d, 0x%08Xu},\n" % r for r in sorted(table))
        return f"static const {kind}Block s_{kind.lower()}[] = {{\n{lines or '    {0, 0, 0, 0, 0},' + chr(10)}}};\n"
    index = ("#define M68K_IMPLEMENT\n#define Z80_IMPLEMENT\n" + HEAD + "\n".join(declared) + "\n\n" +
             rows("M68k", m68k_rows) + rows("Z80", z80_rows + sorted(left_out)) +
             "HIDDEN const SegaHost* sega_host;\n"
             f"const SegaGame* md_{name}(uint32_t abi, const SegaHost* host)\n{{\n"
             f"    static const SegaGame g = {{ SEGA_LIBRARY_ABI, {len(rom)}, {zlib.crc32(rom):#010x}, {len(m68k_rows)}, "
             f"{len(z80_rows) + len(left_out)}, s_m68k, s_z80 }};\n"
             "    if (abi != SEGA_LIBRARY_ABI) return 0;\n    sega_host = host;\n    return &g;\n}\n")
    path = os.path.join(out_dir, f"{name}_index.c")
    write_if_changed(path, index)
    files.append(path)
    sound = sum(len(p.code.insns) for p in sounds)
    return files, (f"{len(code.insns)} 68000 instructions ({guesses} routines were guesses), "
                   f"{len(code.computed)} jumps to places not known ahead, "
                   f"{len(sounds)} sound programs with {sound} instructions, {len(left_out)} of them change; {len(files)} files")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("rom")
    ap.add_argument("--out", required=True)
    ap.add_argument("--name", default="game")
    ap.add_argument("--missed")
    a = ap.parse_args()
    with open(a.rom, "rb") as f:
        rom = f.read()
    if len(rom) < 0x200:
        sys.exit(f"{a.rom}: too small to be a Genesis game")
    print(recompile(rom, a.name, a.out, read_missed(a.missed) if a.missed else ((), ()))[1])


if __name__ == "__main__":
    main()
