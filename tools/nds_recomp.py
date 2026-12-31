#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Turns a Nintendo DS game's own code into C++, both processors' programs, for runtime/nds/nds_code.h.

  python tools/nds_recomp.py game.nds --out <folder> [--name nds_game_code] [--comments]

writes  code_000.cpp ..   one C++ function for each function of the game, some thousand instructions to a file
        table.cpp         `extern const NdsCodeModule <name>;`: where each comes from
and prints how much it found. What it writes is the game's code in another form: never to be passed on.

nds_rom.py says which code a game file holds and where it runs: the programs, the parts they copy to fast
memory, the overlays. flow.py finds the functions in it, semantics.py says what an instruction does. This
file adds what a DS needs beyond that: the time of every instruction, a turn that can end behind any of
them, and leaving to the interpreter what isn't settled. The times are melonDS's (AddCycles_* in ARM.h
and ARM.cpp, commit 068ef39) and so are the cases below in which processors differ.

Left to the interpreter, one instruction at a time (`_is_hard`): system calls, everything about modes and
coprocessors, SWP, forms ARM calls unpredictable, and the stores of several registers whose result depends
on the processor (semantics.OPEN: settled in favour of not compiling them).
"""
import argparse
import os
import re
import sys
from dataclasses import dataclass, field

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import nds_rom  # noqa: E402
from arm import flow, isa, semantics  # noqa: E402
from arm.isa import PC  # noqa: E402

ARCH = {9: isa.V5TE, 7: isa.V4T}
PER_FILE = 6000         # instructions
HASH_START, HASH_FACTOR = 0xCBF29CE484222325, 0x100000001B3
HARD = ('SVC', 'MRS', 'MSR', 'SWP', 'SWPB', 'BKPT', 'UNDEF', 'COP', 'COP2')
JUMPS = ('B', 'BL', 'BLX', 'BX', 'BLX_REG', 'BLX_PAIR', 'BL_SUFFIX')


@dataclass
class Piece:
    """Code that is in memory together: what flow.py looks at in one go"""
    cpu: int
    segments: list
    entries: list
    name: str = ''


@dataclass
class Report:
    functions: int = 0
    instructions: int = 0
    hard: int = 0
    files: list = field(default_factory=list)


class _Context(semantics.Context):
    """Jumps become a call of the processor's own JumpTo"""

    def __init__(self, arch, thumb, leave):
        super().__init__(arch, thumb)
        self.leave = leave
        # LDRH and LDRSH at an odd address read the aligned halfword, unturned, on both processors: melonDS's
        # A_LDRH/A_LDRSH (src/ARMInterpreter_LoadStore.cpp, 068ef39) call DataRead16, which aligns. semantics.py turns it
        # for ARMv4T, as an Advance's ARM7TDMI does (mGBA), so the DS's ARM7 says otherwise here.
        self.vary.odd_half_turns = False

    def goto(self, value, thumb):
        return self.leave(f'({value}) | ({thumb})')


def _is_hard(insn, thumb, v5):
    """Is it better left to the interpreter?"""
    if insn.op in HARD or not insn.regular:
        return True
    if insn.op in ('LDM', 'STM'):
        held = insn.reglist >> insn.rn & 1
        if not insn.reglist or insn.mem.user or insn.rn == PC:
            return True
        if insn.op == 'LDM':
            return bool(held and thumb and insn.mem.writeback)
        # (which value of the base is stored, and what r15 is stored as, differs)
        return bool(insn.reglist >> PC & 1 or held and (insn.mem.writeback or not v5))
    if insn.op == 'BLX' and thumb or insn.op in ('BX', 'BLX_REG') and insn.rm == PC:
        return True
    return False


class _Function:
    def __init__(self, f, cpu, image, comments):
        self.f, self.image, self.comments = f, image, comments
        self.cpu, self.which, self.v5 = cpu, 0 if cpu == 9 else 1, cpu == 9
        self.cls = 'melonDS::ARMv5' if self.v5 else 'melonDS::ARMv4'
        self.thumb = f.thumb
        self.ahead = 4 if f.thumb else 8
        self.code = dict(f.code)
        self.bytes = sorted((a, i.size) for a, i in self.code.items())
        self.leaves = {}        # address -> label of the way out before it
        self.hard = 0

    def name(self):
        return f'f{self.cpu}_{self.f.entry:08x}{"t" if self.thumb else ""}'

    def ranges(self):
        out = []
        for a, size in self.bytes:
            if out and a <= sum(out[-1]):
                out[-1][1] = max(out[-1][1], a + size - out[-1][0])
            else:
                out.append([a, size])
        return out

    def hash(self):
        h = HASH_START
        for a, size in self.ranges():
            for k in range(a, a + size, 2):
                h = (h ^ self.image.read(k, 2)) * HASH_FACTOR & 0xFFFFFFFFFFFFFFFF
        return h

    # ---- time ----
    def code_time(self, a):
        """The time of fetching, as every plain instruction takes it"""
        if self.v5:
            return f'nds_code::Code9(cpu, 0x{a + self.ahead:08x}u)'
        return f'nds_code::Code7(cpu, {1 if self.thumb else 3})'

    def inner_time(self, a, more):
        """... with `more` cycles inside the processor"""
        if self.v5:
            return f'{self.code_time(a)} + {more}'
        return f'nds_code::Code7(cpu, {0 if self.thumb else 2}) + {more}'

    def data_time(self, a, store):
        if self.v5:
            return f'nds_code::Data9(cpu, {self.code_time(a)})'
        return f'nds_code::Data7<{"true" if store else "false"}>(cpu)'

    def multiply_time(self, i, a):
        if self.v5:
            return self.inner_time(a, 3 if i.sets_flags else 1)
        if self.thumb:      # (the first operand, which is the result's register as well)
            other = i.rs if i.rm == i.rd else i.rm
            return self.inner_time(a, f'nds_code::ThumbMultiply7(ARM_R({i.rd if i.rd in (i.rm, i.rs) else other}))')
        return self.inner_time(a, f'nds_code::Multiply7(ARM_R({i.rs}), {1 if i.op == "MUL" else 2}, {"false" if i.op[0] == "U" else "true"})')

    # ---- leaving ----
    def way_out(self, a):
        """The label where the processor is left ready for the instruction at a"""
        return self.leaves.setdefault(a, f'X_{a:08x}')

    def far(self, a, target, before='', after=''):
        """Goes to an address by the processor's own JumpTo; C++ that returns"""
        return (f'{{ const uint32_t jump = {target}; NDS_PACK(); cpu->R[15] = 0x{a + self.ahead:08x}u; {before}'
                f'nds_host::JumpTo_{self.cpu}(nds_code::As<{self.cls}>(cpu), jump); {after}NDS_DONE({self.which}, true) }}')

    def _word(self, a):
        """What the processor has already fetched from a, if it is the function's own code"""
        inside = any(start <= a and a + 4 <= start + size for start, size in self.run)
        return self.image.read(a, 4) if inside else None

    def write_way_out(self, a, more):
        ready = f'cpu->R[15] = 0x{a + (2 if self.thumb else 4):08x}u;'
        if not self.thumb:
            words = self._word(a), self._word(a + 4)
        elif self.v5 and a & 2:
            first, second = self._word(a - 2), self._word(a + 2)
            words = None if first is None else first >> 16, second
        elif self.v5:
            first = self._word(a)
            words = first, None if first is None else first >> 16
        else:
            inside = any(start <= a and a + 4 <= start + size for start, size in self.run)
            words = (self.image.read(a, 2), self.image.read(a + 2, 2)) if inside else (None, None)
        if None in words:
            fetch = f'nds_host::FillPipeline_{self.cpu}(nds_code::As<{self.cls}>(cpu));'
        else:
            fetch = f'cpu->NextInstr[0] = 0x{words[0]:x}u; cpu->NextInstr[1] = 0x{words[1]:x}u;'
        return f'{ready} {fetch} NDS_DONE({self.which}, {"true" if more else "false"})'

    # ---- instructions ----
    def near(self, a, to):
        """A jump to an instruction of this function"""
        t = 'true' if self.thumb else 'false'
        end = f'now += cy; if (now >= end) goto {self.way_out(to)}; goto I_{to:08x};'
        if self.v5:
            return [f'cy = nds_code::Near9<{t}>(cpu, 0x{to:08x}u); if (cy < 0) {self.far(a, f"0x{to | self.thumb:08x}u")}', end]
        return [f'cy = nds_code::Near7<{t}>(cpu, 0x{to:08x}u);', end]

    def jump(self, a, i):
        """Every way to go elsewhere that isn't a load or arithmetic -> lines that never fall through"""
        r15 = a + self.ahead
        if i.op in ('B', 'BL', 'BLX'):
            to, state = isa.target_of(i, a, self.thumb)
            if i.op == 'B':
                # (JumpTo looks at the upper byte of where it comes from)
                if to in self.code and to not in self.hard_ones and to >> 24 == r15 >> 24:
                    return self.near(a, to)
                return [self.far(a, f'0x{to | int(state):08x}u')]
            return [self.far(a, f'0x{to | int(state):08x}u', f'ARM_R(14) = 0x{a + 4:08x}u; ')]
        if i.op == 'BX':
            return [self.far(a, f'ARM_R({i.rm})')]
        return [self.far(a, f'ARM_R({i.rm})', after=f'ARM_R(14) = 0x{a + i.size | int(self.thumb):08x}u; ')]    # BLX_REG

    def memory(self, a, i, ctx):
        """-> (lines before, address of the first access)"""
        if i.ext:           # LDRD, STRD
            base = ctx.address(a + 8) if i.rn == PC else f'ARM_R({i.rn})'
            offset = f'{i.imm}u' if i.rm is None else f'ARM_R({i.rm})'
            at = f'{base} {"+" if i.up else "-"} {offset}' if i.pre else base
        elif i.op in ('LDM', 'STM'):
            total = 4 * bin(i.reglist).count('1')
            first = (4 if i.mem.index else 0) if i.mem.add else (-total if i.mem.index else 4 - total)
            at = f'ARM_R({i.rn}) + {first & 0xFFFFFFFF:#x}u'
        else:
            base, moved = semantics._Emitter(i, a, ctx).moved()
            at = moved if i.mem.index else base
        lines = [f'cpu->R[15] = 0x{a + self.ahead:08x}u;']      # (some registers ask where the code is)
        if self.v5:         # an access that isn't allowed is an exception: the interpreter's
            store = i.op == 'STRD' if i.ext else i.mem.store
            lines.append(f'if (!(nds_code::Nine(cpu)->PU_Map[({at}) >> 12] & {2 if store else 1})) goto {self.refuse(a)};')
        return lines

    def refuse(self, a):
        self.refused.add(a)
        return f'H_{a:08x}'

    def step(self, a, i, after):
        """An instruction whose condition holds -> (lines, uses memory, falls through)"""
        leave = [None]
        ctx = _Context(ARCH[self.cpu], self.thumb, lambda target: leave[0](target))
        if i.op in ('PLD',):
            return [f'cy = {self.code_time(a)};'], False, True
        if i.op == 'BL_PREFIX':
            return [f'ARM_R(14) = 0x{a + 4 + i.imm & 0xFFFFFFFF:08x}u;', f'cy = {self.code_time(a)};'], False, True
        if i.op in JUMPS:
            return self.jump(a, i), False, False
        store = i.op in ('STR', 'STM', 'STRD')
        if store or i.op in ('LDR', 'LDM', 'LDRD'):
            lines = self.memory(a, i, ctx)
            if i.op == 'LDM':       # (melonDS adds the time after the jump, by the place it went to)
                # (the ARM9's is a sum of fields, as in melonDS's ARM.h: nds_code.h; the ARM7's is a call: nds_host)
                cdi = 'nds_code::AddCyclesCDI9(cpu); ' if self.v5 else 'nds_host::AddCycles_CDI_7(nds_code::Seven(cpu)); '
                leave[0] = lambda t: self.far(a, t, after=cdi)
            else:
                leave[0] = lambda t: f'{{ cpu->Cycles = {self.data_time(a, False)}; {self.far(a, t)} }}'
            lines += semantics.emit(i, a, ctx)
            if i.op == 'LDR' and i.rd == PC or i.op == 'LDM' and i.reglist >> PC & 1:
                return lines, True, False
            return lines + [f'cy = {self.data_time(a, store)};'], True, True
        if i.op in ('MUL', 'MLA', 'UMULL', 'UMLAL', 'SMULL', 'SMLAL'):
            lines = [f'cy = {self.multiply_time(i, a)};'] + semantics.emit(i, a, ctx)
            if i.sets_flags and not self.v5:
                lines.append('ARM_C = 0;')      # (semantics.OPEN 'mul-carry': as melonDS)
            return lines, False, True
        if i.op == 'SMLAL16':
            return semantics.emit(i, a, ctx) + [f'cy = {self.inner_time(a, 1)};'], False, True
        time = self.inner_time(a, 1) if i.op in isa.DATA_OPS and i.rs is not None else self.code_time(a)
        if i.op in isa.DATA_OPS and i.rd == PC:
            leave[0] = lambda t: f'{{ cpu->Cycles = {time}; {self.far(a, t)} }}'
            return semantics.emit(i, a, ctx), False, False
        return semantics.emit(i, a, ctx) + [f'cy = {time};'], False, True

    def write(self):
        self.run = self.ranges()
        self.refused = set()
        # Thumb's BL is two instructions, and a turn can end between them
        steps = {}
        for a, i in self.code.items():
            if self.thumb and i.op in ('BL', 'BLX') and i.size == 4:
                half = [isa.decode(self.image.read(a + k, 2), True, ARCH[self.cpu]) for k in (0, 2)]
                steps[a], steps[a + 2] = half
                if half[1].op not in ('BL_SUFFIX', 'BLX_PAIR'):
                    raise AssertionError(f'{a:08x}: {half}')
            else:
                steps[a] = i
        self.hard_ones = {a for a, i in steps.items() if _is_hard(i, self.thumb, self.v5) and i.op not in ('BL_SUFFIX', 'BLX_PAIR')}
        self.hard = len(self.hard_ones)
        self.instructions = len(steps)
        order = sorted(steps)
        body = []
        for k, a in enumerate(order):
            i = steps[a]
            note = f'   // {i.op.lower()}' if self.comments else ''
            body.append(f'case 0x{a:08x}u: I_{a:08x}:{note}')
            if a in self.hard_ones:
                body.append(f'    goto {self.refuse(a)};')
                continue
            after = a + i.size
            body.append('    ran++;')
            if i.op in ('BL_SUFFIX', 'BLX_PAIR'):
                state = 1 if i.op == 'BL_SUFFIX' else 0
                target = f'(ARM_R(14) + {i.imm}u)' + (' | 1u' if state else ' & ~1u')
                body.append('    ' + self.far(a, target, f'ARM_R(14) = 0x{after | 1:08x}u; '))
                continue
            lines, memory, falls = self.step(a, i, after)
            test = semantics.condition(i.cond)
            onward = [f'NDS_NEXT_MEM({self.way_out(after)})' if memory else f'NDS_NEXT({self.way_out(after)})']
            if test:
                # (left out: only the time of fetching it)
                body.append(f'    if (!({test})) {{ cy = {self.code_time(a)}; NDS_NEXT({self.way_out(after)}) }}')
                body.append('    else {')
                body += ['    ' + line for line in lines + (onward if falls else [])]
                body.append('    }')
                falls = True
            else:
                body += ['    ' + line for line in lines + (onward if falls else [])]
            if falls and (k + 1 == len(order) or order[k + 1] != after):
                body.append(f'    goto {"I" if after in steps else "X"}_{after:08x};')
                if after not in steps:
                    self.way_out(after)
        out = [f'bool {self.name()}(melonDS::ARM* cpu, uint32_t at)', '{', f'NDS_BEGIN(ARM{self.cpu});', 'switch (at)', '{']
        out += body + ['default: return false;', '}']
        for a, label in sorted(self.leaves.items()):
            out.append(f'{label}: {self.write_way_out(a, True)}')
        for a in sorted(self.refused):
            counted = '' if a in self.hard_ones else 'ran--; '
            out.append(f'H_{a:08x}: {counted}{self.write_way_out(a, False)}')
        out.append('}')
        return '\n'.join(out)


HEAD = '''// Written by RecompArch from a game's own code (tools/nds_recomp.py). Not to be passed on.
#include "nds/nds_code.h"
'''


def _access_macros(cpu):
    c = 'melonDS::ARMv5' if cpu == 9 else 'melonDS::ARMv4'
    out = []
    for bits in (8, 16, 32):     # (nds_host:: in nds_code.h: direct calls, or a game library's table)
        out.append(f'#define ARM_LD{bits}(address, seq) NDS_READ({c}, {cpu}, {bits}, , address)' if bits != 32 else
                   f'#define ARM_LD32(address, seq) (seq ? NDS_READ({c}, {cpu}, 32, S, address) : NDS_READ({c}, {cpu}, 32, , address))')
        out.append(f'#define ARM_ST{bits}(address, value, seq) nds_host::Write{bits}_{cpu}(nds_code::As<{c}>(cpu), (address), (value))' if bits != 32 else
                   f'#define ARM_ST32(address, value, seq) (seq ? nds_host::Write32S_{cpu}(nds_code::As<{c}>(cpu), (address), (value)) '
                   f': nds_host::Write32_{cpu}(nds_code::As<{c}>(cpu), (address), (value)))')
    return '\n'.join(out) + '\n'


def pieces_of(rom):
    """[Piece]: each program with its autoload blocks; each overlay by itself"""
    out = []
    for p in rom.programs():
        if p.dsi:
            continue
        blocks = p.blocks()
        out.append(Piece(p.cpu, [flow.Segment(b.address, bytes(b.data) + bytes(-len(b.data) % 4), code=True, constant=False) for b in blocks if b.data],
                         [(p.entry & ~1, bool(p.entry & 1))], f'arm{p.cpu}'))
    for o in rom.overlays:
        data = o.data
        if data:
            out.append(Piece(o.cpu, [flow.Segment(o.address, data + bytes(-len(data) % 4), code=True, constant=False)], [], f'overlay {o.number}'))
    return out


def find(piece):
    """The functions of a piece. Behind an instruction that flow.py takes for the end of a path because no ordinary program has it
    (coprocessor access, changes of mode) the code goes on: such places are entries too."""
    image, arch = flow.Image(piece.segments), ARCH[piece.cpu]
    entries, seen = list(piece.entries), set()
    while True:
        program = flow.discover(image, entries, arch)
        more = []
        for f in program.functions.values():
            for a in [*f.bad, *(a for a, i in f.code.items() if i.flow == 'exception')]:
                w = image.read(a, 4)
                if (a, f.thumb) in seen or f.thumb or w is None:
                    continue
                seen.add((a, f.thumb))
                if w >> 28 != 15 and (w >> 24 & 15 == 14 or w & 0x0DB0F000 == 0x0120F000):       # MCR, MRC, CDP; MSR
                    more.append((a + 4, False))
        if not more:
            return image, program
        entries += more


def recompile(rom, folder, name='nds_game_code', comments=False, log=None, extra=()):
    """Writes the C++ for everything in a game file, and for `extra` pieces (code known some other way) -> Report.
    The Blood program does this work where it can (tools/blood_nds.py); python_recompile() is what it is tested against."""
    import blood_nds
    os.makedirs(folder, exist_ok=True)
    pieces = [*pieces_of(rom), *extra]
    python = lambda: python_recompile(pieces, folder, name, comments, log)
    done = blood_nds.recompile(pieces, ARCH, name, _prefix(name), comments, PER_FILE, HEAD, _access_macros, python, folder)
    if done is None:
        return python()
    for piece, (functions, instructions) in zip(pieces, done.pieces):
        if log:
            log(f'{piece.name}: {functions} functions, {instructions} instructions')
    for file, text in done.files:
        _put(os.path.join(folder, file), text)
    report = Report(done.functions, done.instructions, done.hard, [file for file, _ in done.files])
    _remove_old(folder, report)
    return report


def _prefix(name):
    """What the functions of a module are called by (several modules in one program: the test's)"""
    return '' if name == 'nds_game_code' else name + '_'


def python_recompile(pieces, folder, name, comments, log):
    """recompile(), all of it in Python"""
    report, table, names = Report(), [], {}
    prefix = _prefix(name)
    body, size, cpu_now = [], 0, None
    declared = []

    def flush():
        nonlocal body, size
        if body:
            file = f'code_{len(report.files):03}.cpp'
            _put(os.path.join(folder, file), HEAD + _access_macros(cpu_now) + '\n' + '\n\n'.join(body) + '\n')
            report.files.append(file)
            body, size = [], 0
    for piece in pieces:
        image, program = find(piece)
        if log:
            log(f'{piece.name}: {len(program.functions)} functions, {sum(len(f.code) for f in program.functions.values())} instructions')
        if piece.cpu != cpu_now:
            flush()
            cpu_now = piece.cpu
        for key in sorted(program.functions):
            f = _Function(program.functions[key], piece.cpu, image, comments)
            ranges, digest = f.ranges(), f.hash()
            same = names.setdefault((piece.cpu, key, digest, str(ranges)), len(table))
            if same != len(table):
                continue            # (the same function in two overlays)
            unique = f'{prefix}{f.name()}_{len(table)}'
            text = f.write().replace(f'bool {f.name()}(', f'bool {unique}(', 1)
            body.append(text)
            declared.append(f'bool {unique}(melonDS::ARM* cpu, uint32_t at);')
            table.append((unique, piece.cpu, f.thumb, ranges, digest))
            size += f.instructions
            report.functions += 1
            report.instructions += f.instructions
            report.hard += f.hard
            if size >= PER_FILE:
                flush()
    flush()
    out = [HEAD, *declared, '', 'static const NdsCodeRange ranges[] = {']
    out += [f'{{0x{a:08x}u, {n}}},' for t in table for a, n in t[3]]
    out += ['{0, 0} };', 'static const NdsCodeFunction functions[] = {']
    at = 0
    for unique, cpu, thumb, ranges, digest in table:
        out.append(f'{{{unique}, {cpu}, {"true" if thumb else "false"}, ranges + {at}, {len(ranges)}, 0x{digest:016x}ull}},')
        at += len(ranges)
    out += ['{} };', f'extern const NdsCodeModule {name};', f'const NdsCodeModule {name} = {{ functions, {len(table)} }};']
    _put(os.path.join(folder, 'table.cpp'), '\n'.join(out) + '\n')
    report.files.append('table.cpp')
    _remove_old(folder, report)
    return report


def _remove_old(folder, report):
    """The files of an earlier run that this one didn't write"""
    for old in os.listdir(folder):
        if re.fullmatch(r'code_\d+\.cpp', old) and old not in report.files:
            os.remove(os.path.join(folder, old))


def _put(path, text):
    """Writes a file unless it already says that, so that a build only compiles what is new"""
    try:
        with open(path, encoding='utf-8') as f:
            if f.read() == text:
                return
    except OSError:
        pass
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)


def main():
    ap = argparse.ArgumentParser(description="Turns a Nintendo DS game's own code into C++.")
    ap.add_argument('rom')
    ap.add_argument('--out', required=True, help='the folder for the C++')
    ap.add_argument('--name', default='nds_game_code', help="the NdsCodeModule's name")
    ap.add_argument('--comments', action='store_true', help='say what each instruction was')
    args = ap.parse_args()
    try:
        r = recompile(nds_rom.NdsRom.open(args.rom), args.out, args.name, args.comments, print)
    except (nds_rom.NdsError, OSError) as e:
        print(f'{args.rom}: {e}', file=sys.stderr)
        return 1
    print(f'{r.functions} functions, {r.instructions} instructions ({r.hard} left to the interpreter), {len(r.files)} files')
    return 0


if __name__ == '__main__':
    sys.exit(main())
