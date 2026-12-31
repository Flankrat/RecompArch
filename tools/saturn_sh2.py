# SPDX-License-Identifier: GPL-2.0-or-later
#
# The clock rules: sh7095.inc, sh7095_ops.inc (Mednafen 1.32.1)
#  Copyright (C) 2015-2020 Mednafen Team
#
# This program is free software; you can redistribute it and/or
# modify it under the terms of the GNU General Public License
# as published by the Free Software Foundation; either version 2
# of the License, or (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program; if not, write to the Free Software Foundation, Inc.,
# 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
#
# Modified for RecompArch (Dec 2026): written again as a code generator.
"""Compiles the SH-2 code of a Saturn program ahead of time.

  python tools/saturn_sh2.py PROGRAM -o FOLDER [--entry ADDRESS ...] [--files N] [--report]
  python tools/saturn_sh2.py PROGRAM -o FOLDER --library FILE [--cxx clang]

PROGRAM is what runtime/saturn/program.cpp reads: a big-endian SuperH ELF file, or plain code for 0x06004000. Or a disc image
(.cue, .iso): then it is the disc's first program, at the address its header names (tools/saturn_ip.py). FOLDER gets
C files, one function per piece of guest code, and a table of them (saturn_library). --library also compiles them into a
shared library the Saturn family loads (runtime/saturn/saturn.h, UseCode); on a player's PC tools/build_rom_code.py does
that (CORE below). --report says how much of the program was found.

What an instruction does comes from the shared SuperH table (tools/superh/isa.py), finding the code from tools/superh/
flow.py. This file adds what only the Saturn needs: the console's clock, exact at every instruction, so the two
processors, DMA and the other chips keep the order Mednafen's interpreter gives them, and leaving or entering a piece
between any two instructions. runtime/saturn/sh2_code.h explains the meeting point with the interpreter.

The clock rules (when an instruction waits, and for how long) follow the interpreter of Mednafen 1.32.1, src/ss/
sh7095.inc and sh7095_ops.inc, Copyright (C) 2015-2020 Mednafen Team, GPL-2.0-or-later. Modified for RecompArch
(Dec 2026): written again as a code generator.

What is left to the interpreter: TRAPA, RTE, SLEEP, TAS.B, illegal instructions, and branches with one of those (or
with an instruction that both keeps interrupts out and reaches memory or SR) in the delay slot. Code the finder doesn't
find runs in the interpreter too, as does code that isn't what memory holds.
"""
import argparse
import os
import re
import struct
import subprocess
import sys

if __package__ in (None, ''):
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import blood_run     # noqa: E402
import blood_superh  # noqa: E402  (the slow part in Blood; falls back to what is here)
from superh import cgen, flow, isa  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BEFORE, SLOT, GONE, FETCHED, HOLD, GIVE = 1, 2, 3, 4, 5, 6      # sh2_code.h, SatLeft
CODE, ENTRY = 1, 2                                              # sh2_code.h, SatWord

LOADS = re.compile(r'^mov\.[bwl] @.*,(Rn|R0)$')
MULTIPLY = {'mul.l Rm,Rn': 4, 'dmulu.l Rm,Rn': 4, 'dmuls.l Rm,Rn': 4, 'mulu.w Rm,Rn': 2, 'muls.w Rm,Rn': 2}


class Image:
    """A program in the console's memory, as flow.py wants it."""
    arch = isa.SH2

    def __init__(self, parts, entries):
        self.parts, self.entries = parts, entries

    def read(self, addr, size):
        for start, data in self.parts:
            if start <= addr and addr + size <= start + len(data):
                return int.from_bytes(data[addr - start:addr - start + size], 'big')
        return None


def read_program(data):
    """An Image from a program file (as runtime/saturn/program.cpp)."""
    if data[:4] != b'\x7fELF':
        return Image([(0x06004000, data)], [0x06004000])
    if len(data) < 52 or data[4] != 1 or data[5] != 2 or struct.unpack('>H', data[18:20])[0] != 42:
        raise ValueError("this ELF file isn't for the Saturn (32-bit, big-endian SuperH)")
    entry, table = struct.unpack('>II', data[24:32])
    size, count = struct.unpack('>HH', data[42:46])
    if size < 32 or table + size * count > len(data):
        raise ValueError('this ELF file is cut off or damaged: its table of parts lies outside')
    parts = []
    for i in range(count):
        kind, offset, address, _, in_file, in_memory = struct.unpack('>6I', data[table + i * size:table + i * size + 24])
        if kind == 1 and in_memory:
            parts.append((address, data[offset:offset + in_file]))
    return Image(parts, [entry])


def read_disc(path):
    """An Image with the first program of a player's disc."""
    import saturn_ip
    from disc import image as images, iso9660
    try:
        with images.open_image(path) as disc:
            files = iso9660.FileSystem(disc)
            plan = saturn_ip.boot_plan(disc.read_data, lambda: [(f.name, f.lba, f.size, f.is_dir) for f in files.root()])
            data = disc.read_data(plan.sector, (plan.size + saturn_ip.SECTOR - 1) // saturn_ip.SECTOR)[:plan.size]
    except (images.DiscError, iso9660.FileSystemError) as e:
        raise ValueError(str(e))
    return Image([(plan.address, data)], [plan.address])


def find(image, entries=()):
    """{start: Function}: everything flow.py finds from the entries, then from tables of functions."""
    known = set(image.entries) | set(entries)
    made = blood_superh.find(image, image.parts, known) if type(image) is Image else None
    if made is None:
        return _search(image, known)
    if blood_run.checking():
        blood_superh.same_functions(_search(image, set(known)), made)
    return made


def _search(image, known):
    functions = flow.find(image, known)
    while True:
        more = {p for start, data in image.parts for p in flow.pointers(image, start, start + len(data), functions)} - known
        if not more:
            return functions
        known |= more
        functions = flow.find(image, known)


def for_interpreter(insn):
    return insn is None or insn.row.flow in (isa.RTE, isa.TRAP, isa.STOP) or 'TAS(' in insn.row.body


def hold_bus(row):
    """Keeps interrupts out and reaches memory or SR: what was fetched depends on what the access did."""
    return 'hold' in row.flags and bool(row.flags & {'mem', 'sr'})


class Piece:
    """One flow.Function as C."""

    def __init__(self, func, image, name):
        self.func, self.image, self.name = func, image, name
        self.code = {}
        for b in func.blocks.values():
            for (pc, insn), word in zip(b.insns, b.words):
                self.code[pc] = insn
        self.order = self._reach()
        self.start = min(self.order)
        # memory must hold every instruction and the one after it (it is fetched along with it)
        needed = {a + d for a in self.order for d in (0, 2)}
        for a, insn in self.order.items():
            if not for_interpreter(insn) and insn.row.delayed:
                needed.add(a + 2)
        self.words = (max(needed) + 2 - self.start) // 2
        self.needed = needed
        self.used, self.written, self.control = set(), set(), set()

    def _own(self, pc, insn):
        """Whether the interpreter has to do this one."""
        if for_interpreter(insn):
            return True
        if not insn.row.delayed:
            return False
        slot = self.code.get(pc + 2)
        return for_interpreter(slot) or not isa.slot_ok(slot.row, isa.SH2) or hold_bus(slot.row)

    def _reach(self):
        """The addresses run as ordinary instructions (not only in a delay slot), in order."""
        self.entries = {b for b in self.func.blocks}
        out, work = {}, sorted(self.entries)
        self.given = set()
        while work:
            pc = work.pop()
            if pc in out or pc not in self.code or self.image.read(pc + 2, 2) is None:
                continue
            insn = self.code[pc]
            out[pc] = insn
            if self._own(pc, insn):
                self.given.add(pc)
                self.entries.discard(pc)
                continue
            r = insn.row
            if r.flow in (isa.SEQ, isa.COND):
                work.append(pc + 2)
            t = isa.branch_target(insn, pc)
            if t is not None and t in self.code:
                self.entries.add(t)
                work.append(t)
        self.entries &= set(out) - self.given
        return dict(sorted(out.items()))

    # ---- places
    def at(self, pc, kind):
        return f'{(pc - self.start) // 2 << 3 | kind}u'

    def go(self, target, kind=BEFORE):
        """Lines that carry on at a known address after an instruction."""
        if target in self.order:
            return [f'SAT_CHECK({self.at(target, kind)});', f'goto L_{target:08X};']
        return [f'c->PC = {cgen._hex(target + 4)};', f'SAT_LEAVE({GONE}u);']

    # ---- one instruction
    def body(self, insn, pcb):
        """Its C from the shared table, with the Saturn's order of clock and bus."""
        r = insn.row
        values = {'N': str(insn.n), 'M': str(insn.m), 'I': f'{insn.i:#x}u', 'D': f'{insn.d}u', 'PCB': pcb}
        text = r.body
        self._note(insn)
        if r.name.startswith('mac.'):      # (Rm's word first, as Mednafen found on the console; the table has Rn's first)
            size, f = (4, 'sat_macl') if r.name.startswith('mac.l') else (2, 'sat_macw')
            m, n = f'SH_R({insn.m})', f'SH_R({insn.n})'
            return (f'{{ const uint32_t x = SH_RD{size * 8}(cpu, {m}); {m} += {size}; const uint32_t y = SH_RD{size * 8}(cpu, {n}); '
                    f'{n} += {size}; {f}(cpu, x, y); ts += 1; }}')
        if r.name == 'div1 Rm,Rn' and insn.n == insn.m:
            return f'{{ sat_div1_same(cpu, {insn.n}); }}'
        text = text.replace('; WR8(a, v ', '; ts += 1; WR8(a, v ')      # AND.B, OR.B, XOR.B
        if '(disp,PC),Rn' in r.name:
            text = text.replace('RD16(', 'SAT_POOL16(').replace('RD32(', 'SAT_POOL32(')
        text = cgen.to_c(text, isa.SH2, values)
        if r.name.endswith('@(R0,GBR)'):
            text += ' ts += 2;' if r.name.startswith('tst') else ' ts += 1;'
        return f'{{ {text} }}' if text else ''

    def _note(self, insn):
        r = insn.row
        read, written = isa.registers(insn)
        self.used |= read
        self.written |= written
        text = f'{r.body} {r.target or ""} {r.cond or ""}'
        for name in ('T', 'SR', 'GBR', 'VBR', 'PR', 'MACH', 'MACL'):
            if re.search(rf'\b{name}\b', text):
                self.control.add(name)
        if re.search(r'DIV|MAC|SETSR|GETSR', text):
            self.control |= {'T', 'SR'}
        if 'MACW' in text or 'MACLL' in text:
            self.control |= {'MACH', 'MACL'}

    def instruction(self, insn, pcb, fetch, facts):
        """The lines of one instruction with its clock. fetch: whether the word fetched meanwhile is the first half of
        a long word (then it waits for the memory stage): True, False or a C condition. facts: what is known not to
        wait any more: registers' numbers, and 'M' for the memory stage."""
        r, out = insn.row, []

        def fetched():
            if fetch is not False and 'M' not in facts:
                out.append('SAT_WAIT(ma);' if fetch is True else f'if ({fetch}) SAT_WAIT(ma);')
                if fetch is True:
                    facts.add('M')
            out.append('ts += 1;')

        body = self.body(insn, pcb)
        cycles = MULTIPLY.get(r.name)
        mem = 'mem' in r.flags
        if 'hold' in r.flags:                       # these fetch after they have done their work
            if r.name.startswith('ldc.l'):
                out.append('ts += 1;')
            out.append(body)
            if 'sr' in r.flags:
                out.append('c->SR = cpu->sr; SAT_TO_BUS(); c->sr_written(c); SAT_FROM_BUS();')
            if r.name.startswith(('ldc.l', 'stc.l')):
                out.append('ts += 1;')
            if mem:
                facts.discard('M')
            fetched()
            return out
        if cycles == 4:
            out.append('ts += 1; SAT_MULTIPLY(4);')
            facts.discard('M')
            fetched()
            out.append(body)
            return out
        fetched()
        if cycles:
            out += ['SAT_MULTIPLY(2);', body]
            facts.discard('M')
            return out
        if not mem and r.body:                      # arithmetic waits for registers still being loaded
            text = r.body
            for reg in ([insn.n] if re.search(r'\bN\b', text) else []) + ([insn.m] if re.search(r'\bM\b', text) else []) + \
                    ([0] if 'R(0)' in text else []):
                if reg not in facts:
                    out.append(f'SAT_USES({reg});')
                    facts.add(reg)
        if body:
            out.append(body)
        if mem:
            facts.discard('M')
            load = LOADS.match(r.name)
            if load:
                reg = insn.n if load.group(1) == 'Rn' else 0
                out.append(f'SAT_LOADED({reg});')
                facts.discard(reg)
        return out

    def emit(self):
        out, slots, entries = [], {}, []
        order = list(self.order)
        facts = set()
        for k, pc in enumerate(order):
            insn = self.order[pc]
            if pc in self.entries or k == 0 or order[k - 1] != pc - 2 or self.order[pc - 2] is None or \
                    pc - 2 in self.given or self.order[pc - 2].row.flow not in (isa.SEQ, isa.COND):
                facts = set()
            out.append(f'L_{pc:08X}:; // {isa.text(insn, pc)}')
            if pc in self.given:
                out.append(f'SAT_LEAVE({self.at(pc, GIVE)});')
                continue
            entries.append(f'case {self.at(pc, BEFORE)}: goto L_{pc:08X};')
            r = insn.row
            follows = order[k + 1] if k + 1 < len(order) else None

            def after(kind=BEFORE):
                if pc + 2 in self.order:
                    out.append(f'SAT_CHECK({self.at(pc + 2, kind)});')
                    if follows != pc + 2:
                        out.append(f'goto L_{pc + 2:08X};')
                else:
                    out.extend(self.go(pc + 2))

            aligned = pc % 4 == 0
            if r.flow == isa.SEQ:
                out.append('prev = ts; n++;')
                out += self.instruction(insn, cgen._hex(pc + 4), aligned, facts)
                after(HOLD if hold_bus(r) else BEFORE)
                continue
            values = {'N': str(insn.n), 'M': str(insn.m), 'D': f'{insn.d}u', 'PCB': cgen._hex(pc + 4)}
            target = isa.branch_target(insn, pc)
            self._note(insn)
            wait = 'SAT_WAIT(ma); '
            if r.flow == isa.COND:
                out.append('prev = ts; n++;')
                if aligned and 'M' not in facts:
                    out.append('SAT_WAIT(ma);')
                    facts.add('M')
                out.append('ts += 1;')
                first = '' if 'M' in facts else wait
                out.append(f'if ({cgen.to_c(r.cond, isa.SH2, values)}) {{')
                if r.delayed:
                    out.append(f'{first}ts += 1;')
                    out.append(f'if (SH_UNLIKELY(ts >= stop)) {{ c->PC = {cgen._hex(target + 2)}; SAT_LEAVE({self.at(pc + 2, SLOT)}); }}')
                    out.append(f'held = false; goto S_{pc:08X};')
                    slots[pc] = (target, set(facts) | {'M'})
                else:
                    out.append(f'{first}ts += 2;')
                    out += self.go(target)
                out.append('}')
                after()
                continue
            # always taken, with a delay slot
            if target is None:
                out.append(f'target = {cgen.to_c(r.target, isa.SH2, values)};')
                out.append(f'if (SH_UNLIKELY(target & 1)) SAT_LEAVE({self.at(pc, GIVE)});')
            out.append('prev = ts; n++;')
            out.append('ts += 1; SAT_WAIT(ma); ts += 1;')
            if r.body:
                out.append(cgen.to_c(r.body, isa.SH2, values))
            where = cgen._hex(target + 2) if target is not None else 'target + 2'
            out.append(f'if (SH_UNLIKELY(ts >= stop)) {{ c->PC = {where}; SAT_LEAVE({self.at(pc + 2, SLOT)}); }}')
            out.append(f'held = false; goto S_{pc:08X};')
            slots[pc] = (target, set(facts) | {'M'})
        for pc, (target, facts) in slots.items():
            slot = self.code[pc + 2]
            out.append(f'S_{pc:08X}:; //   {isa.text(slot, pc + 2)}')
            entries.append(f'case {self.at(pc + 2, SLOT)}: ' + ('' if target is not None else 'target = c->PC - 2; ') + f'held = true; goto S_{pc:08X};')
            inside = target is not None and target in self.order
            to = cgen._hex(target) if target is not None else 'target'
            mem = 'mem' in slot.row.flags
            out.append('prev = ts; n++;')
            if not inside and mem:                  # fetched before the access, which may change them
                out.append(f'c->fetch(c, {to}, held);')
            pcb = cgen._hex(target + 2) if target is not None else '(target + 2)'
            fetch = (target + 2) % 4 == 0 if target is not None else '!((target + 2) & 2)'
            out += self.instruction(slot, pcb, fetch, facts)
            if inside:
                out += self.go(target)
                continue
            out.append(f'c->PC = {to} + 4;')
            if mem:
                out.append(f'SAT_LEAVE({FETCHED}u);')
            else:
                out.append(f'if (held) {{ c->fetch(c, {to}, true); SAT_LEAVE({FETCHED}u); }}')
                out.append(f'SAT_LEAVE({GONE}u);')
        return self._function(out, entries)

    def _function(self, lines, entries):
        regs = sorted(self.used | self.written)
        sr = self.control & {'T', 'SR'}
        fields = [x for x in ('GBR', 'VBR', 'PR', 'MACH', 'MACL') if x in self.control]
        head = [f'// {self.start:08X}-{self.start + self.words * 2:08X}', f'void {self.name}(Sh2* c, uint32_t at)', '{',
                '    ShCpu registers; ShCpu* const cpu = &registers;',
                '    int32_t ts = c->timestamp, ma = c->MA_until, stop = c->stop, prev = ts;',
                '    uint32_t left, target = 0, n = 0; bool held = false;', '    (void)target; (void)held; (void)ma;']
        head += [f'    cpu->r[{r}] = c->R[{r}];' for r in regs]
        head += [f'    cpu->{x.lower()} = c->{x};' for x in fields]
        if sr:
            head.append('    cpu->sr = c->SR & ~1u; cpu->t = c->SR & 1;')
        head += ['    switch (at)', '    {'] + ['    ' + e for e in entries] + ['    default: left = (at & ~7u) | kSatGive; goto out;', '    }']
        tail = ['out:']
        tail += [f'    c->R[{r}] = cpu->r[{r}];' for r in sorted(self.written)]
        tail += [f'    c->{x} = cpu->{x.lower()};' for x in fields]
        if sr:
            tail.append('    c->SR = cpu->sr | cpu->t;')
        tail += ['    c->timestamp = ts; c->MA_until = ma; c->prev = prev; c->left_at = left; c->compiled += n;', '}']
        return '\n'.join(head + ['    ' + x if not x.startswith(('L_', 'S_')) else x for x in lines] + tail) + '\n'

    def table(self):
        code, kind = [], []
        for i in range(self.words):
            a = self.start + i * 2
            v = self.image.read(a, 2) if a in self.needed else None
            code.append(v or 0)
            kind.append((CODE if v is not None else 0) | (ENTRY if a in self.entries else 0))
        return (f'const uint16_t {self.name}_code[] = {{{",".join(map(str, code))}}};\n'
                f'const uint8_t {self.name}_kind[] = {{{",".join(map(str, kind))}}};\n')

    def row(self):
        return f'{{{cgen._hex(self.start)}, {self.words}, {self.name}_code, {self.name}_kind, {self.name}}},'


HEAD = '''// GENERATED by tools/saturn_sh2.py from a program's machine code; don't edit, don't publish: it is that program's code.
#define SATURN_GENERATED
#include "saturn/sh2_code.h"
#pragma GCC visibility push(hidden)
'''


def pieces(image, functions):
    out = [Piece(f, image, f'sat_{start:08X}') for start, f in sorted(functions.items()) if f.blocks and image.read(start + 2, 2) is not None]
    return [p for p in out if p.entries]


def written(image, functions):
    """The same list, only to write it out: from the Blood program when it can be used."""
    made = blood_superh.saturn(image, functions) if type(image) is Image else None
    if made is None:
        return pieces(image, functions)
    if blood_run.checking():
        blood_superh.same_texts(*([f'{len(p.order)} {p.row()}\n{p.emit()}{p.table()}' for p in x] for x in (pieces(image, functions), made)), 'function')
    return made


def generate(image, functions, files=1):
    """[text of a C file]: the pieces spread over `files` files of about equal size; the last has the table."""
    todo = written(image, functions)
    total = sum(len(p.order) for p in todo) or 1
    texts, size, k = [[HEAD]], 0, 0
    for p in todo:
        if len(texts) < files and size * files >= total * (k + 1):
            k += 1
            texts.append([HEAD])
        texts[-1] += [p.emit(), p.table()]
        size += len(p.order)
    # (plain data, so that the library needs no code that runs when it is loaded, and no C++ library)
    table = [HEAD] + [f'void {p.name}(Sh2*, uint32_t); extern const uint16_t {p.name}_code[]; extern const uint8_t {p.name}_kind[];' for p in todo]
    table += ['static const SatCode pieces[] = {', *([p.row() for p in todo] or ['{0, 0, 0, 0, 0},']), '};',
              f'const SatLibrary* saturn_library(void) {{ static const SatLibrary library = {{ SATURN_CODE_ABI, {len(todo)}, pieces }}; return &library; }}', '']
    return ['\n'.join(text) for text in texts] + ['\n'.join(table)]


def files_for(count):
    """How many files `count` instructions are spread over: a few seconds of compiling each, so that the hub's progress moves."""
    return max(1, count // 2000)


# What the family asks the library for
EXPORT = 'const SatLibrary* saturn_code(void) { return saturn_library(); }'


def recompile(rom, out_dir, missed):
    """[C file] of a program file's bytes, for tools/build_rom_code.py. missed isn't used yet: what the finder doesn't find runs
    in the interpreter, and the family keeps no list of it."""
    from build_rom_code import write_if_changed
    try:
        image = read_program(rom)
    except ValueError as e:
        raise OSError(str(e)) from e
    functions = find(image)
    todo = written(image, functions)
    count = sum(len(p.order) for p in todo)
    files = []
    for i, text in enumerate(generate(image, functions, files_for(count))):
        files.append(os.path.join(out_dir, f'saturn_code_{i}.c'))
        write_if_changed(files[-1], text)
    print(f'{count} instructions in {len(todo)} functions; {len(files)} files', flush=True)
    return files


# This console's entry for tools/build_rom_code.py's CORES
CORE = {
    'recompile': recompile,
    'header': 'saturn/sh2_code.h',
    'export': EXPORT,
    'declare': '',
    'flags': ('-I' + os.path.join(ROOT, 'runtime', 'saturn', 'kit'), '-fwrapv'),
    'files': ('tools/saturn_sh2.py', 'tools/blood_run.py', 'tools/blood_superh.py', *(f'tools/superh/{n}.py' for n in ('__init__', 'cgen', 'flow', 'isa')),
              'runtime/saturn/sh2_code.h', 'runtime/saturn/kit/string.h', 'runtime/superh/sh_state.h'),
}

LIBRARY_C = f'''// GENERATED by tools/saturn_sh2.py
#include "saturn/sh2_code.h"
#ifdef _WIN32
__declspec(dllexport)
#else
__attribute__((visibility("default")))
#endif
{EXPORT}
'''
FLAGS = ['-x', 'c', '-std=gnu11', '-O2', '-fwrapv', '-fno-strict-aliasing', '-fvisibility=hidden', '-w']


def build(cxx, folder, names, library, jobs=2):
    """Compiles the files into a shared library."""
    objects, running = [], []

    def wait(limit):
        while len(running) > limit:
            p = running.pop(0)
            if p.wait():
                raise SystemExit('saturn_sh2: the C compiler failed')
    for name in names:
        obj = os.path.join(folder, name + '.o')
        objects.append(obj)
        wait(jobs - 1)
        running.append(subprocess.Popen([cxx, *FLAGS, *([] if os.name == 'nt' else ['-fPIC']), '-I', os.path.join(ROOT, 'runtime'), '-c',
                                         os.path.join(folder, name), '-o', obj]))
    wait(0)
    subprocess.run([cxx, '-shared', '-o', library, *objects], check=True)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('program')
    ap.add_argument('-o', '--out', required=True, help='folder for the C files')
    ap.add_argument('--entry', action='append', default=[], type=lambda s: int(s, 0), help='one more address code starts at')
    ap.add_argument('--files', type=int, default=0, help='number of C files (default: by size)')
    ap.add_argument('--library', help='also compile them into this shared library')
    ap.add_argument('--cxx', default=os.environ.get('CXX', 'clang++'))
    ap.add_argument('--jobs', type=int, default=2)
    ap.add_argument('--report', action='store_true')
    a = ap.parse_args(argv)
    try:
        if a.program.lower().endswith(('.cue', '.iso')):
            image = read_disc(a.program)
        else:
            with open(a.program, 'rb') as f:
                image = read_program(f.read())
    except ValueError as e:
        raise SystemExit(f'saturn_sh2: {a.program}: {e}')
    functions = find(image, a.entry)
    count = sum(len(p.order) for p in written(image, functions))
    texts = generate(image, functions, a.files or files_for(count)) + [LIBRARY_C]
    os.makedirs(a.out, exist_ok=True)
    names = [f'saturn_code_{i}.c' for i in range(len(texts) - 1)] + ['library.c']
    for name, text in zip(names, texts):
        with open(os.path.join(a.out, name), 'w', encoding='utf-8', newline='\n') as f:
            f.write(text)
    if a.report:
        for start, data in image.parts:
            print(f'{start:08X}: {len(data)} bytes, {flow.coverage(functions, start, start + len(data))} of them found as code')
        print(f'{len(functions)} functions, {count} instructions')
    if a.library:
        build(a.cxx, a.out, names, a.library, a.jobs)
    return 0


if __name__ == '__main__':
    sys.exit(main())
