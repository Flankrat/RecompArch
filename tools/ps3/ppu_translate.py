#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Translates a PlayStation 3 program's main-processor code into C++ (see runtime/ps3/ppu/ppu_run.h).

  ppu_translate.py PROGRAM.elf -o FOLDER [--per-file 500]

A function here is everything reachable from its start without passing the start of another one; code that
two functions share is written out twice (in moderation: see MOST_COPIES). So it doesn't matter for the result where exactly the console's
compiler drew the lines, only for speed: whatever isn't found is interpreted.
What an instruction does is not decided here: each becomes a call of its op_ function in ppu_ops.h.
"""
import argparse
import collections
import json
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import ppu_isa as isa  # noqa: E402
import ps3_program  # noqa: E402

LONGEST = 60000  # instructions in one function; what is beyond becomes a jump to a function of its own
# How many instructions all functions together may hold, as a multiple of the program's. Compilers share little
# (1.0 in the test programs); beyond this, shared code becomes a function of its own instead of one more copy.
MOST_COPIES = 4
CTR, LR = 9, 8


def spr(w):
    return isa.ra(w) | isa.rb(w) << 5


class Finder:
    """Finds functions, their instructions and their jump tables."""

    def __init__(self, program):
        self.p = program
        self.words = {}
        self.tocs = dict(program.functions)
        if not program.is_module:
            self.tocs[program.entry] = program.toc or 0
        self.usual_toc = program.toc or (collections.Counter(self.tocs.values()).most_common(1) or [(0, 0)])[0][0]
        self.functions = {}  # start: {address: name}
        self.tables = {}  # address of a bctr: its targets
        self.kept = 0  # instructions in all functions, copies included
        self.most = MOST_COPIES * sum((b - a) // 4 for a, b in program.code)
        self.owner = {}  # address: the last function that took it in
        self.unresolved = set()  # addresses of bctr that may be tables but weren't understood
        self.guessed = set()

    def word(self, at):
        w = self.words.get(at)
        if w is None:
            w = self.words[at] = self.p.u32(at) or 0
        return w

    # ---- following the code from one start
    def explore(self, start, starts):
        code, calls, todo = {}, set(), [start]
        toc = self.tocs.get(start) or self.usual_toc
        while todo:
            at = todo.pop()
            if self.kept > self.most and at != start and self.owner.get(at, start) != start and at not in code:
                calls.add(at)  # too much is there twice already
                continue
            while at not in code and self.p.is_code(at) and not (at in starts and at != start) and len(code) < LONGEST:
                w = self.word(at)
                name = code[at] = isa.decode(w)
                if name is None:
                    break
                if name in ("b", "bc"):
                    target = isa.branch_target(w, at)
                    if w & 1:
                        if target != at + 4:
                            calls.add(target)
                    else:
                        todo.append(target)
                        if name == "b" or isa.always(w):
                            break
                elif name == "bclr":
                    if not w & 1 and isa.always(w):
                        break
                elif name == "bcctr" and not w & 1:
                    targets = self.tables.get(at)
                    if targets is None:
                        targets = self.jump_table(at, toc)
                        if targets:
                            self.tables[at] = targets
                            self.unresolved.discard(at)
                        else:
                            self.unresolved.add(at)
                    todo.extend(targets or ())
                    if isa.always(w):
                        break
                elif name in ("tw", "twi", "td", "tdi") and isa.rt(w) == 31:
                    break  # a trap that always strikes
                at += 4
        return code, calls

    # ---- jump tables: "bctr" to one of a list of places
    def writer(self, reg, at, limit=300):
        """The nearest instruction before `at` that sets a register, or None."""
        for a in range(at - 4, max(at - 4 * limit, 0), -4):
            if not self.p.is_code(a):
                return None
            w = self.word(a)
            name = isa.decode(w)
            if name is None:
                return None
            if name == "mtspr" and reg == ("spr", spr(w)):
                return a
            if reg in isa.written(w):
                return a
            if w & 1 and name in ("b", "bc", "bclr", "bcctr") and reg not in (1, 2) and not (isinstance(reg, int) and 14 <= reg):
                if not (name == "bc" and isa.branch_target(w, a) == a + 4):
                    return None  # a call: only registers 14 to 31 are still the same after it
        return None

    def constant(self, reg, at, toc, depth=0):
        """What a register always holds at `at`, as far as the few instructions compilers use for it show."""
        if reg == 2:
            return toc or None
        a = self.writer(reg, at) if depth < 8 else None
        if a is None:
            return None
        w = self.word(a)
        name = isa.decode(w)

        def of(r):
            return self.constant(r, a, toc, depth + 1)
        if name in ("addi", "addis"):
            base = 0 if isa.ra(w) == 0 else of(isa.ra(w))
            return None if base is None else (base + (isa.si(w) << (16 if name == "addis" else 0))) & 0xFFFFFFFF
        if name in ("ori", "oris"):
            base = of(isa.rt(w))
            return None if base is None else base | (w & 0xFFFF) << (16 if name == "oris" else 0)
        if name == "or_" and isa.rt(w) == isa.rb(w):
            return of(isa.rt(w))
        if name in ("lwz", "ld"):
            base = of(isa.ra(w)) if isa.ra(w) else 0
            if base is None:
                return None
            place = (base + (isa.si(w) if name == "lwz" else isa.si(w) & ~3)) & 0xFFFFFFFF
            return self.p.u32(place) if name == "lwz" else self.p.u32(place + 4)
        return None

    def jump_table(self, at, toc):
        a = self.writer(("spr", CTR), at)
        if a is None:
            return None
        reg = isa.rt(self.word(a))
        load, plus = None, 0
        for _ in range(6):  # from the count register back to the load from the table
            a = self.writer(reg, a)
            if a is None:
                return None
            w = self.word(a)
            name = isa.decode(w)
            if name == "extsw" or name == "or_" and isa.rt(w) == isa.rb(w):
                reg = isa.rt(w)
            elif name == "rldicl" and (w & 0x7E0) == 0x20 and isa.rb(w) == 0 and not w & 2:
                reg = isa.rt(w)
            elif name == "add":
                left, right = isa.ra(w), isa.rb(w)
                base, reg = self.constant(left, a, toc), right
                if base is None:
                    base, reg = self.constant(right, a, toc), left
                if base is None:
                    return None
                plus = (plus + base) & 0xFFFFFFFF
            elif name in ("lwax", "lwzx"):
                load = a
                break
            else:
                return None
        if load is None:
            return None
        w = self.word(load)
        table = self.constant(isa.ra(w), load, toc) if isa.ra(w) else None
        if table is None:
            table = self.constant(isa.rb(w), load, toc)
        if table is None:
            return None
        count = None  # the check that the number isn't too large stands shortly before
        for b in range(load, load - 4 * 40, -4):
            if self.p.is_code(b) and isa.decode(self.word(b)) == "cmpli":
                count = (self.word(b) & 0xFFFF) + 1
                break
        targets = []
        for k in range(min(count or 1024, 4096)):
            place = table + 4 * k
            v = self.p.u32(place)
            if v is None or place in targets:
                break
            target = (v + plus) & 0xFFFFFFFF
            if not self.p.is_code(target):
                break
            targets.append(target)
        return sorted(set(targets)) or None

    # ---- all of them
    def find(self, gaps=True):
        starts = {a for a in self.tocs if self.p.is_code(a)}
        while True:
            self._explore_all(starts)
            if not gaps or not self._gaps(starts):
                break
        return self

    def _explore_all(self, starts):
        todo = [a for a in starts if a not in self.functions]
        while todo:
            fresh = set()
            for a in todo:  # (grows meanwhile)
                self.kept -= len(self.functions.get(a, ()))
                code, calls = self.explore(a, starts)
                self.functions[a] = code
                self.kept += len(code)
                self.owner.update(dict.fromkeys(code, a))
                for t in calls:
                    if t not in starts and self.p.is_code(t):
                        starts.add(t)
                        self.tocs.setdefault(t, self.tocs.get(a) or self.usual_toc)
                        fresh.add(t)
                        todo.append(t)
            # A new start may lie in the middle of what an earlier function took for its own. Looked at once for all of
            # them: a chain of a thousand calls would otherwise go through everything a thousand times.
            todo = [a for a, code in self.functions.items() if fresh and any(at in fresh and at != a for at in code)]

    def _gaps(self, starts):
        """Code between functions that nothing refers to in a way seen here. Only what looks like code throughout."""
        known = set()
        for code in self.functions.values():
            known.update(code)
        fresh = False
        for first, end in self.p.code:
            at = first
            while at < end:
                w = self.word(at)
                if at in known or w in (0, 0x60000000):
                    at += 4
                    continue
                if at in self.guessed:
                    at += 4
                    continue
                self.guessed.add(at)
                code, _ = self.explore(at, starts)
                if None not in code.values() and len(code) > 1:
                    starts.add(at)
                    self.tocs.setdefault(at, self.usual_toc)
                    known.update(code)
                    fresh = True
                at += 4
        return fresh


def write_function(f, start, starts, out):
    code = f.functions[start]
    order = sorted(code)
    labels = set()
    for at in order:
        w, name = f.word(at), code[at]
        if name in ("b", "bc") and not w & 1:
            labels.add(isa.branch_target(w, at))
        elif name == "bcctr" and not w & 1:
            labels.update(f.tables.get(at, ()))

    def jump(target):
        if target in code:
            labels.add(target)
            return f"goto L_{target:08X};"
        if target in starts:
            return f"PPU_TAIL ppu_{target:08X}(c);"
        return f"PPU_JUMP(0x{target:08X}u)"

    def call(target):
        return f"ppu_{target:08X}(c)" if target in starts else f"ps3::Go(c, 0x{target:08X}u)"

    lines = []  # (address or None, text)
    done = 0  # instructions not yet taken off the thread's budget

    def pay():
        nonlocal done
        if done:
            lines.append((None, f"c.budget -= {done};"))
            done = 0

    if order[0] != start:
        lines.append((None, jump(start)))
    for k, at in enumerate(order):
        w, name, behind = f.word(at), code[at], at + 4
        test = f"if (ps3::BranchTaken(c, 0x{w:08X}u)) "
        falls = True
        if at in labels:
            pay()  # by those who come from above
        first = len(lines)
        done += 1
        if name in ("b", "bc", "bclr", "bcctr", "sc", "tw", "twi", "td", "tdi", "mftb", "mfspr", None):
            pay()
        if name is None:
            text = f"ps3::g_ppu_fault(c, 0x{at:08X}u, ps3::PpuFault::NotAnInstruction);"
        elif name in ("b", "bc"):
            target, sure = isa.branch_target(w, at), name == "b" or isa.always(w)
            if w & 1 and target == behind:
                text = ("" if sure else f"ps3::BranchTaken(c, 0x{w:08X}u); ") + f"c.lr = 0x{behind:08X}u;"
            elif w & 1:
                text = f"{{ PPU_STOP_POINT PPU_CALL({call(target)}, 0x{behind:08X}u) }}"
                text = text if sure else f"{test}{text} else c.lr = 0x{behind:08X}u;"
            else:
                go = ("PPU_STOP_POINT " if target <= at else "") + jump(target)
                text = f"{{ {go} }}" if sure and target <= at else go if sure else f"{test}{{ {go} }}"
                falls = not sure
        elif name in ("bclr", "bcctr"):
            where = f"uint32_t(c.{'lr' if name == 'bclr' else 'ctr'}) & ~3u"
            sure = isa.always(w)
            if w & 1:
                text = f"{{ const uint32_t to = {where}; if (to != 0x{behind:08X}u) PPU_STOP_POINT PPU_CALL(ps3::Go(c, to), 0x{behind:08X}u) }}"
                text = text if sure else f"{test}{text} else c.lr = 0x{behind:08X}u;"
            else:
                if name == "bclr":
                    text = "PPU_RETURN"
                else:
                    cases = " ".join(f"case 0x{t:08X}u: {jump(t)}" for t in f.tables.get(at, ()))
                    cases = f"switch (to) {{ {cases} }} " if cases else ""
                    text = f"{{ const uint32_t to = {where}; if (to <= 0x{at:08X}u) PPU_STOP_POINT {cases}PPU_JUMP(to) }}"
                text = text if sure else f"{test}{text}"
                falls = not sure
        elif name == "sc":
            text = "ps3::g_ppu_system_call(c);"
        elif name in ("tw", "twi", "td", "tdi"):
            text = f"if (ps3::TrapStrikesHere(c, 0x{w:08X}u)) ps3::g_ppu_fault(c, 0x{at:08X}u, ps3::PpuFault::Trap);"
        else:
            text = f"ps3::op_{name}(c, 0x{w:08X}u);"
        if at in labels and len(lines) > first:  # what was paid just now belongs behind the label
            lines[first:] = [(at, lines[first][1]), *lines[first + 1:], (None, text)]
        else:
            lines.append((at, text))
        if falls and (k + 1 == len(order) or order[k + 1] != behind):
            pay()
            lines.append((None, jump(behind)))
    out.append(f"void ppu_{start:08X}(ps3::Ppu& c)\n{{")
    for at, text in lines:
        if at in labels:
            out.append(f"L_{at:08X}:;")
        out.append("    " + text)
    out.append("}")


def translate(program, folder, per_file=500, gaps=True):
    f = Finder(program).find(gaps)
    starts = set(f.functions)
    order = sorted(starts)
    folder.mkdir(parents=True, exist_ok=True)
    head = "// Made by tools/ps3/ppu_translate.py from a program on this machine. Contains that program: not to be passed on.\n"
    names = "".join(f"void ppu_{a:08X}(ps3::Ppu& c);\n" for a in order)
    (folder / "ppu_functions.h").write_text(f'{head}#pragma once\n#include "ppu_run.h"\n{names}', encoding="utf-8")
    files = []
    for k in range(0, len(order), per_file):
        out = [head + '#include "ppu_functions.h"']
        for a in order[k:k + per_file]:
            write_function(f, a, starts, out)
        files.append(folder / f"ppu_code_{k // per_file}.cpp")
        files[-1].write_text("\n".join(out) + "\n", encoding="utf-8")
    entries = "".join(f"    {{ 0x{a:08X}u, ppu_{a:08X} }},\n" for a in order)
    files.append(folder / "ppu_table.cpp")
    files[-1].write_text(f'{head}#include "ppu_functions.h"\nextern const ps3::PpuFunctionEntry g_translated[] = {{\n{entries}}};\n'
                         f"extern const size_t g_translated_count = {len(order)};\n", encoding="utf-8")
    return f, files


def summary(f):
    code = set()
    for c in f.functions.values():
        code.update(c)
    size = sum((b - a) // 4 for a, b in f.p.code)
    return {"functions": len(f.functions), "from_gaps": len(f.guessed & set(f.functions)), "instructions": len(code), "code_words": size,
            "not_instructions": sum(1 for c in f.functions.values() for n in c.values() if n is None),
            "jump_tables": len(f.tables), "jumps_not_understood": len(f.unresolved - set(f.tables))}


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("program", type=pathlib.Path)
    a.add_argument("-o", "--output", type=pathlib.Path, required=True)
    a.add_argument("--per-file", type=int, default=500)
    a.add_argument("--no-gaps", action="store_true", help="don't look for functions nothing seems to refer to")
    o = a.parse_args()
    try:
        program = ps3_program.read_program(o.program.read_bytes())
    except ps3_program.NotReadable as e:
        sys.exit(str(e))
    f, _ = translate(program, o.output, o.per_file, not o.no_gaps)
    print(json.dumps(summary(f)))


if __name__ == "__main__":
    main()
