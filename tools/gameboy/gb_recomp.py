#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Recompiles a Game Boy game's ROM code into C (stage 1: the original Game Boy's processor).

It finds the code by following the program from its start, the interrupt handlers and the RST
addresses: through jumps, calls and, where the bank number is written just before, calls into
other ROM banks. What it can't see that way (jp hl tables, banks chosen by variables) is noted by
the running game (runtime/retro/retro_code.h) and given back with --missed. So is code the game
copies to RAM: the note holds a copy of that memory, and the compiled code is used only while RAM
holds the same bytes.

Every compiled instruction can be entered, and compiled code only ever runs where the console
really has that ROM bank mapped at that moment, so following a wrong path here costs a little
space and can't make the game go wrong.

Usage:
  python tools/gameboy/gb_recomp.py game.gb --out <folder> [--name game] [--missed <file>]
      [--max-function 1500] [--per-file 6000]
Output: <name>_<n>.c, <name>_index.c (exports `const GbrGame gbr_<name>`), built with
  clang -O2 -ffreestanding -I runtime/gameboy. Files whose text didn't change aren't written
  again, so a rebuild compiles only what changed.
--missed: the game's list (games/<Name>/missed_code.txt); this processor's lines start with sm83.
"""
import argparse
import os
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sm83  # noqa: E402

BANK = 0x4000


def pc_of(off):
    return off if off < BANK else BANK + (off & 0x3FFF)


class Program:
    """The ROM and the instructions found in it: self.code maps ROM offset -> instruction bytes."""

    def __init__(self, rom):
        self.rom = rom
        self.banks = max(2, (len(rom) + BANK - 1) // BANK)
        self.code = {}
        self.unresolved = set()        # ROM offsets of calls/jumps into a bank not known here

    pc = staticmethod(pc_of)

    def holds(self, off, n=1):
        """Whether the n bytes at off are there, in one bank"""
        return 0 <= off and off + n <= len(self.rom) and off // BANK == (off + n - 1) // BANK

    def bytes(self, off, n):
        return self.rom[off:off + n]

    def offset(self, bank, pc):
        """The ROM offset of address pc with `bank` mapped at 4000-7FFF (None: RAM, or unknown)"""
        if pc < BANK:
            return pc
        if pc >= 0x8000 or bank is None or bank == 0:
            return None
        off = (bank % self.banks) * BANK + (pc & 0x3FFF)
        return off if off < len(self.rom) else None

    def find(self, entries):
        """Follows the code from (ROM offset, bank mapped at 4000 if known) pairs."""
        only_bank = 1 if self.banks == 2 else None
        work = [(off, off // BANK if off >= BANK else bank or only_bank) for off, bank in entries]
        while work:
            off, bank = work.pop()
            a = None                                       # A's value, when just loaded
            while off is not None and off not in self.code:
                pc = self.pc(off)
                n = sm83.length(self.bytes(off, 1)[0]) if self.holds(off) else 0
                # an instruction reaching over the end of its bank: its last bytes depend on
                # what is mapped next; the interpreter runs it
                if not n or not self.holds(off, n):
                    break
                code = self.bytes(off, n)
                self.code[off] = code
                op = code[0]
                kind, target = sm83.flow(code, pc)
                if target is not None:
                    t = self.offset(bank, target)
                    if t is not None:
                        work.append((t, bank))
                    elif BANK <= target < 0x8000:
                        self.unresolved.add(off)
                if kind in ('jump', 'ret', 'computed') or op in sm83.ILLEGAL:
                    break
                # ld a,n followed by a write to the bank register: the bank for what follows
                if op == 0x3E:
                    a = code[1]
                elif op == 0xEA and a is not None and off < BANK and 0x20 <= code[2] < 0x40:
                    if only_bank is None:
                        bank = a % self.banks or 1
                elif op not in (0x00, 0xEA, 0xE0, 0xF3, 0xFB):
                    a = None
                nxt = off + n
                off = nxt if self.holds(off, n + 1) else None

    def functions(self, limit):
        """Groups instructions that reach each other without calls into functions: sorted lists of
        ROM offsets, at most `limit` long (longer ones are cut; crossing a cut goes through the
        dispatcher, which is only slower)."""
        parent = {o: o for o in self.code}

        def root(o):
            while parent[o] != o:
                parent[o] = parent[parent[o]]
                o = parent[o]
            return o
        for off, code in self.code.items():
            for t in self.successors(off, code):
                if t in parent:
                    parent[root(t)] = root(off)
        groups = {}
        for off in sorted(self.code):
            if self.code[off][0] not in sm83.HANDED_OVER:
                groups.setdefault(root(off), []).append(off)
        out = []
        for g in groups.values():
            out += [g[i:i + limit] for i in range(0, len(g), limit)]
        return sorted(out)

    def successors(self, off, code):
        """Where the program goes from here without leaving the bank (calls aside)"""
        kind, target = sm83.flow(code, self.pc(off))
        out = []
        if kind not in ('jump', 'ret', 'computed'):
            out.append(off + len(code))
        if kind in ('jump', 'branch'):
            out.append(self.offset(off // BANK, target))
        return [t for t in out if t is not None and t // BANK == off // BANK]


class RamCode(Program):
    """Code seen in RAM: a copy of the memory around it. Offsets are addresses here."""

    def __init__(self, first, data):
        super().__init__(data)
        self.first = first

    def pc(self, off):
        return off

    def holds(self, off, n=1):
        return self.first <= off and off + n <= self.first + len(self.rom)

    def bytes(self, off, n):
        return self.rom[off - self.first:off - self.first + n]

    def offset(self, bank, pc):
        return pc if pc >= 0x8000 and self.holds(pc) else None

    def find(self, entries):
        super().find([(e, None) for e in entries])


def emit_function(prog, offs, name):
    inside = {o: i for i, o in enumerate(offs)}
    bank = offs[0] // BANK
    out = [f'static void {name}(GbrCtx* c, uint32_t label)', '{',
           '    uint16_t* const r = c->r;', '    const GbrHost* const h = c->h;',
           '    switch (label)', '    {']
    out += [f'    case {i}: goto L{prog.pc(o):04X};' for i, o in enumerate(offs)]
    out += ['    default: return;', '    }']

    def goto(target):
        t = prog.offset(bank, target)
        if t in inside:
            return f'goto L{target:04X};'
        return f'{{ PC = {target:#06x}; return; }}'
    for i, off in enumerate(offs):
        code, pc = prog.code[off], prog.pc(off)
        body = sm83.emit(code, sm83.Fixed(code, pc, goto))
        out.append(f'L{pc:04X}: NEXT({pc:#06x}, {code[0]:#04x}); {body}')
        nxt = off + len(code)
        falls = sm83.flow(code, pc)[0] not in ('jump', 'ret', 'computed', 'call')
        if falls and (i + 1 == len(offs) or offs[i + 1] != nxt):
            out.append('    ' + goto((pc + len(code)) & 0xFFFF))
    out.append('}')
    out.append(f'static const uint32_t {name}_at[] = {{ {", ".join(hex(o) for o in offs)} }};')
    return '\n'.join(out) + '\n'


HEAD = ('/* Made by tools/gameboy/gb_recomp.py from the player\'s own game: never publish it. */\n'
        '#include "gbr_abi.h"\n\n')


def write_if_changed(path, text):
    try:
        with open(path, encoding='utf-8') as f:
            if f.read() == text:
                return
    except OSError:
        pass
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)


def read_missed(path):
    """The game's list of code that ran uncompiled: (ROM offsets, [(address, first byte, bytes)]).
    A line that can't be read is skipped: the list only ever makes more code compiled."""
    places, ram = [], []
    try:
        with open(path, encoding='utf-8', errors='replace') as f:
            lines = f.read().splitlines()
    except OSError:
        return places, ram
    for line in lines:
        w = line.split()
        try:
            if len(w) == 4 and w[:2] == ['sm83', 'rom']:
                places.append(int(w[2], 16))
            elif len(w) == 6 and w[:2] == ['sm83', 'ram']:
                addr, first, data = int(w[2], 16), int(w[4], 16), bytes.fromhex(w[5])
                if 0x8000 <= first <= addr < first + len(data) <= 0x10000:
                    ram.append((addr, first, data))
        except ValueError:
            continue
    return places, ram


def ram_pieces(notes, limit):
    """[(first address, bytes, used flags, function's addresses, RamCode)]: the code in each
    noted copy of RAM, following it from where it was entered. Copies whose code is the same are
    one piece."""
    out, seen = [], set()
    for addr, first, data in notes:
        prog = RamCode(first, data)
        prog.find([addr])
        for offs in prog.functions(limit):
            code = {a + i: b for a in offs for i, b in enumerate(prog.code[a])}
            lo, hi = min(code), max(code) + 1
            body = bytes(code.get(a, 0) for a in range(lo, hi))
            used = bytes(a in code for a in range(lo, hi))
            if (lo, body, used) not in seen:
                seen.add((lo, body, used))
                out.append((lo, body, used, offs, prog))
    # a note made on the way back from an interrupt holds the end of a routine that another note
    # holds whole: only the whole one is kept
    out.sort(key=lambda p: -len(p[3]))
    kept = []
    for p in out:
        code = {a: p[4].code[a] for a in p[3]}
        if not any(all(q[4].code.get(a) == c and a in q[3] for a, c in code.items()) for q in kept):
            kept.append(p)
    return kept


def recompile(rom, name, out_dir, missed=((), ()), max_function=1500, per_file=6000):
    """Writes the C files; returns (files, Program, functions). missed: read_missed's answer."""
    prog = Program(rom)
    start = [(0x100, None)] + [(a, None) for a in range(0, 0x68, 8)] + [(o, None) for o in missed[0]]
    prog.find([e for e in start if e[0] < len(rom)])
    funcs = prog.functions(max_function)
    os.makedirs(out_dir, exist_ok=True)
    files, table, pieces, decls = [], [], [], []
    text, size = HEAD, 0

    def flush():
        nonlocal text, size
        if size:
            path = os.path.join(out_dir, f'{name}_{len(files)}.c')
            write_if_changed(path, text)
            files.append(path)
        text, size = HEAD, 0
    for offs in funcs:
        fn = f'f_{offs[0] // BANK:02x}_{pc_of(offs[0]):04x}'
        sym = f'gbr_{name}_{fn}'
        text += emit_function(prog, offs, fn)
        text += f'const RetroFunc {sym} = {{ (RetroFn){fn}, {fn}_at, 0, {len(offs)} }};\n\n'
        decls.append(f'extern const RetroFunc {sym};')
        table.append(sym)
        size += len(offs)
        if size >= per_file:
            flush()
    flush()
    ram = ram_pieces(missed[1], max_function)
    for i, (lo, body, used, offs, rp) in enumerate(ram):
        fn, sym = f'r{i}_{lo:04x}', f'gbr_{name}_r{i}_{lo:04x}'
        text += emit_function(rp, offs, fn)
        text += f'static const uint8_t {fn}_bytes[] = {{ {", ".join(map(str, body))} }};\n'
        text += f'static const uint8_t {fn}_used[] = {{ {", ".join(map(str, used))} }};\n'
        text += (f'const RetroPiece {sym} = {{ {lo:#x}, {len(body)}, {fn}_bytes, {fn}_used, '
                 f'{{ (RetroFn){fn}, {fn}_at, 0, {len(offs)} }} }};\n\n')
        decls.append(f'extern const RetroPiece {sym};')
        pieces.append(sym)
        size += len(offs)
    flush()
    index = HEAD + '\n'.join(decls) + '\n\n'
    index += f'static const RetroFunc* const s_funcs[] = {{ {", ".join("&" + t for t in table) or "0"} }};\n'
    index += f'static const RetroPiece* const s_pieces[] = {{ {", ".join("&" + t for t in pieces) or "0"} }};\n'
    index += (f'const GbrGame* gbr_{name}(void)\n{{\n'
              f'    static const GbrGame g = {{ GBR_ABI, {len(rom)}, {zlib.crc32(rom):#010x}, {len(table)}, s_funcs, '
              f'{len(pieces)}, s_pieces, {sum(len(f) for f in funcs) + sum(len(p[3]) for p in ram)} }};\n'
              f'    return &g;\n}}\n')
    path = os.path.join(out_dir, f'{name}_index.c')
    write_if_changed(path, index)
    files.append(path)
    return files, prog, funcs


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('rom')
    ap.add_argument('--out', required=True)
    ap.add_argument('--name', default='game')
    ap.add_argument('--missed')
    ap.add_argument('--max-function', type=int, default=1500)
    ap.add_argument('--per-file', type=int, default=6000)
    a = ap.parse_args()
    with open(a.rom, 'rb') as f:
        rom = f.read()
    if len(rom) < 0x150:
        sys.exit(f'{a.rom}: too small to be a Game Boy game')
    files, prog, funcs = recompile(rom, a.name, a.out, read_missed(a.missed) if a.missed else ((), ()),
                                   a.max_function, a.per_file)
    print(f'{len(prog.code)} instructions in {len(funcs)} functions, {prog.banks} banks, '
          f'{len(prog.unresolved)} calls into a bank not known ahead; {len(files)} files')


if __name__ == '__main__':
    main()
