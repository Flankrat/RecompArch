# SPDX-License-Identifier: GPL-3.0-or-later
"""The MIPS lifter's slow part (PlayStation, PlayStation 2, PSP), done by the Blood program (tools/blood/mips,
tools/blood_run.py): flow.Program.find and emit.write ask here first, so every console gets it.

What the program doesn't do is Python's, as always: another processor or a plug of one's own (the N64's finder is a
class of its own), pieces that overlap or don't begin at a word, and whatever the Python lifter refuses.

  python tools/blood_mips.py --help
"""
import array
import sys

import blood_run
from mips import flow

# the processors in the order of tools/blood/mips/gen_tables.py, and where each is (a console's kit has only its own)
VARIANTS = (('mips.isa', 'R3000A'), ('mips.isa', 'R3000A_IOP'), ('mips.r5900', 'R5900'), ('mips.allegrex', 'ALLEGREX'))
KINDS = ('next', 'branch', 'jump', 'call', 'jump_reg', 'call_reg', 'trap', 'eret')
KIND = {k: n for n, k in enumerate(KINDS)}
RELOC = {'hi': 1, 'lo': 2, '16': 4, '26': 8, '32': 16}
WITH_TARGET = ('branch', 'jump', 'call')
FIND, WRITE, RESULT = 0x314A464D, 0x314A574D, 0x31524D52
TOP = 0xFFFFF000    # no program reaches up to here (no address may run over)


class FoundBlock(flow.Block):
    """A block whose instructions are decoded when somebody asks for them."""
    __slots__ = ('prog', 'count', '_insns')

    def __init__(self, prog, start, count, kind, target, next_, sync, table):
        self.prog, self.start, self.count, self.kind = prog, start, count, kind
        self.target, self.next, self.sync, self.table, self._insns = target, next_, sync, table, None

    @property
    def insns(self):
        if self._insns is None:
            insn = self.prog.insn
            self._insns = [insn(a) for a in range(self.start, self.start + 4 * self.count, 4)]
        return self._insns

    @insns.setter
    def insns(self, value):
        self._insns = value

    @property
    def end(self):
        return self.start + 4 * (self.count if self._insns is None else len(self._insns))


def _numbers(values):
    a = array.array('I', values)
    if sys.byteorder == 'big':
        a.byteswap()
    return a


class _Job(blood_run.Job):
    def numbers(self, values):
        a = _numbers(values)
        self.u32(len(a))
        self.parts.append(a.tobytes())

    def program(self, prog):
        self.u32(_number(prog.variant), int(prog.moves), prog.max_block, len(prog.pieces))
        for p in prog.pieces:
            self.u32(p.base)
            self.blob(memoryview(p.data)[:p.end - p.base])
        self.numbers(sorted(prog.imports))
        places = sorted(prog.relocs)
        self.numbers(places)
        self.numbers(RELOC[prog.relocs[a][0]] for a in places)
        self.numbers(prog.relocs[a][1] & 0xFFFFFFFF for a in places)


def _usable(prog):
    """Whether the program knows this one: only flow.Program itself, and nothing that would run into Python's own errors."""
    if type(prog) is not flow.Program or _number(prog.variant) is None or not 0 < prog.max_block < 1 << 32:
        return False
    past = 0
    for p in prog.pieces:
        if p.base & 3 or p.base < past or p.end > TOP:
            return False
        past = p.end
    return all(0 <= a <= 0xFFFFFFFF for a in prog.imports) and all(0 <= a <= 0xFFFFFFFF for a in prog.relocs)


def _number(variant):
    """Which of VARIANTS a processor is, or None: a changed copy isn't one of them."""
    return next((n for n, (module, name) in enumerate(VARIANTS) if getattr(sys.modules.get(module), name, None) is variant), None)


def _result(what, job):
    """The numbers and bytes behind a result's head, or None."""
    data = blood_run.start(what, job.data())
    if data is None:
        return None
    if len(data) < 8 or len(data) & 3 and what == 'mips-find' or int.from_bytes(data[:4], 'little') != RESULT:
        print('blood lifter not used (not a result file); the Python one does the work', file=sys.stderr)
        return None
    return data[8:] if data[4:8] == bytes(4) else None      # (1: left to Python)


def find(prog, scan):
    """The functions flow.Program.find would make, or None when Python has to."""
    if blood_run.program() is None or not _usable(prog) or prog._inside:
        return None
    job = _Job()
    job.u32(FIND)
    job.program(prog)
    job.u32(int(bool(scan)))
    job.numbers(prog.entries)
    data = _result('mips-find', job)
    if data is None:
        return None
    a = array.array('I', data)
    if sys.byteorder == 'big':
        a.byteswap()
    a = a.tolist()
    n_functions, n_blocks, _ = a[:3]
    at = 3
    columns = []
    for size in (n_functions, n_functions, *[n_blocks] * 6):
        columns.append(a[at:at + size])
        at += size
    starts, counts, begin, insns, kinds, targets, nexts, lens = columns
    functions, k = [], 0
    for start, count in zip(starts, counts):
        f = flow.Function(start)
        for n in range(k, k + count):
            kind = KINDS[kinds[n] & 255]
            table = tuple(a[at:at + lens[n]])
            at += lens[n]
            f.blocks[begin[n]] = FoundBlock(prog, begin[n], insns[n], kind, targets[n] if kind in WITH_TARGET else None,
                                            nexts[n], kinds[n] >= 256, table)
        k += count
        functions.append(f)
    return functions


def _own_blocks(functions):
    """The blocks as columns, or None when they aren't as the finder leaves them."""
    starts, counts, rows, tables = [], [], [], []
    for f in functions:
        starts.append(f.start)
        counts.append(len(f.blocks))
        for a in sorted(f.blocks):
            b = f.blocks[a]
            if b.start != a or b.kind not in KIND or not f.blocks:
                return None
            rows.append((a, (b.end - a) // 4, KIND[b.kind] | bool(b.sync) << 8, b.target or 0, b.next, len(b.table)))
            tables += b.table
    if any(x >= y for x, y in zip(starts, starts[1:])) or 0 in counts:
        return None
    return starts, counts, list(zip(*rows)) or [()] * 6, tables


def write(prog, name, head, per_file, check, string):
    """The texts of emit.write's files in its order, or None when Python has to. string: emit's way to write a C string."""
    if blood_run.program() is None or not _usable(prog) or not (isinstance(per_file, int) and 0 < per_file < 1 << 32):
        return None
    if not all(0 <= number <= 0xFFFFFFFF for _, number in prog.imports.values()):
        return None
    own = _own_blocks(prog.functions)
    if own is None:
        return None
    starts, counts, rows, tables = own
    job = _Job()
    job.u32(WRITE)
    job.program(prog)
    job.text(name)
    job.u32(int(check == 'taken'), per_file)
    job.text(head)
    order = sorted(prog.imports)
    for a in order:
        job.text(string(prog.imports[a][0]))
    for column in ([prog.imports[a][1] for a in order], starts, counts, *rows, tables):
        job.numbers(column)
    data = _result('mips-write', job)
    if data is None:
        return None
    count, at, texts = int.from_bytes(data[:4], 'little'), 4, []
    for _ in range(count):
        size = int.from_bytes(data[at:at + 4], 'little')
        texts.append(data[at + 4:at + 4 + size].decode('utf-8'))
        at += 4 + size
    return texts


def facts(functions):
    """Everything of some functions, to compare."""
    return [(f.start, [(a, b.start, b.kind, b.target, tuple(b.table), b.next, b.sync, b.end, [(i.pc, i.word, i.op) for i in b.insns])
                       for a, b in f.blocks.items()]) for f in functions]


def same_functions(python, blood):
    """Stops where the two finders differ (RECOMP_BLOOD=check)."""
    a, b = facts(python), facts(blood)
    if a == b:
        return
    for x, y in zip(a, b):
        if x != y:
            blocks = next(((p, q) for p, q in zip(x[1], y[1]) if p != q), (x[1][-1], y[1][-1]))
            sys.exit(f'finders differ: function {x[0]:08x} / {y[0]:08x}\n--- python\n{blocks[0]}\n--- blood\n{blocks[1]}')
    sys.exit(f'finders differ: {len(a)} and {len(b)} functions')


def same_files(python, blood):
    """Stops where the two writers differ (RECOMP_BLOOD=check)."""
    if python == blood and list(python) == list(blood):
        return
    for name in python:
        if python[name] != blood.get(name):
            old, new = python[name].split('\n'), blood.get(name, '').split('\n')
            n = next((n for n, (x, y) in enumerate(zip(old, new)) if x != y), min(len(old), len(new)))
            sys.exit(f'writers differ: {name}, line {n + 1}\n--- python\n' + '\n'.join(old[max(n - 6, 0):n + 2])
                     + '\n--- blood\n' + '\n'.join(new[max(n - 6, 0):n + 2]))
    sys.exit(f'writers differ: files {list(python)} and {list(blood)}')


if __name__ == '__main__':
    print(__doc__)
    print('program:', blood_run.program())
