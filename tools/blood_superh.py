# SPDX-License-Identifier: GPL-3.0-or-later
"""The SuperH lifters' slow part (Dreamcast: SH-4, Saturn: SH-2), done by the Blood program (tools/blood/superh,
tools/blood_run.py): finding the functions, and writing them as C. tools/dreamcast/program.py and
tools/saturn_sh2.py ask here first; flow.py, cgen.py and saturn_sh2.Piece stay, as the reference and for what the
program hands back: an image near the end of the address space, or one in very many parts.

  python tools/blood_superh.py --help
"""
import array
import sys

import blood_run
from superh import flow, isa

FIND, DREAMCAST, SATURN = 0x31464853, 0x31574453, 0x31575353                    # the jobs
FOUND, WRITTEN_DREAMCAST, WRITTEN_SATURN = 0x31524853, 0x31524453, 0x31525353   # and their results
NO_SECOND = 0xFFFFFFFF
TOP = 0xFFFF0000        # (behind it an address could run over; no console has memory there)
MOST_PARTS = 64         # each is looked through for every word


def _numbers(data):
    a = array.array('I', data)
    if sys.byteorder == 'big':
        a.byteswap()
    return a


class FoundFunction(flow.Function):
    """A function whose instructions are decoded when somebody asks for its blocks."""

    def __init__(self, image, start, first, end, cuts, calls, tail_jumps, unknown, switches):
        self.arch, self.image, self.cuts, self._blocks = image.arch, image, cuts, None
        self.start, self.first, self.end = start, first, end
        self.calls, self.tail_jumps, self.unknown, self.switches = set(calls), set(tail_jumps), set(unknown), switches

    @property
    def blocks(self):
        if self._blocks is None:
            self._blocks = {}
            for start, end, count in zip(self.cuts[::3], self.cuts[1::3], self.cuts[2::3]):
                words = [self.image.read(pc, 2) for pc in range(start, start + 2 * count, 2)]
                insns = [(start + 2 * k, isa.decode(w, self.arch)) for k, w in enumerate(words)]
                self._blocks[start] = flow.Block(start, end, insns, words)
        return self._blocks

    def covered(self):
        """The addresses of its instructions (flow.coverage)."""
        rows, read = isa.table(self.arch), self.image.read
        for start, count in zip(self.cuts[::3], self.cuts[2::3]):
            last = start + 2 * count - 2        # (only a block's last can be none)
            yield from range(start, last + (2 if rows[read(last, 2)] else 0), 2)


class Found(dict):
    """The Saturn's functions; what writing them gave is kept (saturn_sh2.py asks for it twice)."""
    written = None


def _program(job, image, parts):
    """The image's bytes for a job; False when the program doesn't take it."""
    if len(parts) > MOST_PARTS or any(not 0 <= base <= TOP - len(data) for base, data in parts):
        return False
    job.u32(int(image.arch == isa.SH4), len(parts))
    for base, data in parts:
        job.u32(base)
        job.blob(data)
    return True


def find(image, parts, entries):
    """What program._all or saturn_sh2.find finds from the entries ({start: function}), or None when Python has to."""
    job = blood_run.Job()
    job.u32(FIND)
    if blood_run.program() is None or not all(0 <= a < 1 << 32 for a in entries) or not _program(job, image, parts):
        return None
    job.list(sorted(entries))
    return blood_run.read_result(blood_run.start('sh-find', job.data()), lambda data: _functions(data, image))


def _functions(data, image):
    a = _numbers(data).tolist()
    if a[0] != FOUND:
        raise ValueError('not a result')
    count, at, found = a[1], 2, Found()
    for _ in range(count):
        if at + 8 > len(a):
            raise ValueError('cut off')
        start, first, end, blocks, *sizes, switches = a[at:at + 8]
        at += 8
        lists = []
        for size in (3 * blocks, *sizes):
            lists.append(a[at:at + size])
            at += size
        tables = {}
        for _ in range(switches):
            tables[a[at]] = a[at + 2:at + 2 + a[at + 1]]
            at += 2 + a[at + 1]
        found[start] = FoundFunction(image, start, first, end, *lists, tables)
    end = at + 1 + a[at]
    at += 1
    while at < end:     # (which functions are known at a moment depends on the order Python goes through a set in)
        first, second, size = a[at:at + 3]
        at += 3
        mine = set()
        for t in a[at:at + first]:
            mine.add(t)
        at += first
        if second != NO_SECOND:
            more = set()
            for t in a[at:at + second]:
                more.add(t)
            at += second
            mine = mine | more
        if list(mine) != a[at:at + size]:
            raise ValueError('this Python goes through a set in another order')
        at += size
    if at != len(a) or len(found) != count:
        raise ValueError('not the whole result')
    return found


def _pieces(job, functions):
    """The functions, by address, for a job that writes them."""
    job.u32(len(functions))
    numbers = array.array('I')
    for _, f in sorted(functions.items()):
        if isinstance(f, FoundFunction) and f._blocks is None:
            cuts = f.cuts
        else:
            cuts = [x for b in sorted(f.blocks) for x in (b, f.blocks[b].end, len(f.blocks[b].insns))]
        switches = [pc for pc, targets in f.switches.items() if targets]
        numbers.extend((f.start, f.first, f.end, len(cuts) // 3))
        numbers.extend(cuts)
        numbers.append(len(switches))
        numbers.extend(switches)
    if sys.byteorder == 'big':
        numbers.byteswap()
    job.parts.append(numbers.tobytes())


def dreamcast(image, functions, part_bytes):
    """[(how many functions, their text and table)] for each file program.emit makes, or None when Python has to."""
    job = blood_run.Job()
    job.u32(DREAMCAST)
    if (blood_run.program() is None or not 0 < part_bytes < 1 << 32 or not _program(job, image, [(image.base, image.data)])
            or any(f.start != a for a, f in functions.items())):
        return None
    job.u32(part_bytes)
    _pieces(job, functions)
    return blood_run.read_result(blood_run.start('sh-dreamcast', job.data()), lambda data: _files(data, len(functions)))


def _files(data, functions):
    kind, count = _numbers(data[:8])
    if kind != WRITTEN_DREAMCAST:
        raise ValueError('not a result')
    out, at = [], 8
    for _ in range(count):
        pieces, size = _numbers(data[at:at + 8])
        out.append((pieces, data[at + 8:at + 8 + size].decode('ascii')))
        at += 8 + size
    if at != len(data) or sum(n for n, _ in out) != functions:
        raise ValueError('not the whole result')
    return out


class Written:
    """What saturn_sh2.generate asks of a Piece, made already."""

    def __init__(self, name, start, words, count, text, table):
        self.name, self.order, self._text, self._table = name, range(count), text, table
        self._row = f'{{0x{start:08X}u, {words}, {name}_code, {name}_kind, {name}}},'

    def emit(self):
        return self._text

    def table(self):
        return self._table

    def row(self):
        return self._row


def saturn(image, functions):
    """[Written] for saturn_sh2.pieces' list, or None when Python has to."""
    if isinstance(functions, Found) and functions.written is not None:
        return functions.written
    job = blood_run.Job()
    job.u32(SATURN)
    if blood_run.program() is None or not _program(job, image, image.parts):
        return None
    todo = {a: f for a, f in functions.items() if (f.cuts if isinstance(f, FoundFunction) else f.blocks) and image.read(a + 2, 2) is not None}
    if any(f.start != a for a, f in todo.items()):
        return None
    _pieces(job, todo)
    out = blood_run.read_result(blood_run.start('sh-saturn', job.data()), lambda data: _texts(data, sorted(todo)))
    if isinstance(functions, Found):
        functions.written = out
    return out


def _texts(data, starts):
    if tuple(_numbers(data[:8])) != (WRITTEN_SATURN, len(starts)):
        raise ValueError('not a result')
    out, at = [], 8
    for a in starts:
        count, start, words, text, table = _numbers(data[at:at + 20])
        at += 20
        if count:
            out.append(Written(f'sat_{a:08X}', start, words, count, data[at:at + text].decode('ascii'),
                               data[at + text:at + text + table].decode('ascii')))
        at += text + table
    if at != len(data):
        raise ValueError('not the whole result')
    return out


def _parts_of(f):
    return {**{k: getattr(f, k) for k in ('start', 'arch', 'first', 'end', 'calls', 'switches', 'tail_jumps', 'unknown')}, 'blocks': f.blocks}


def same_functions(python, blood):
    """Stops the build where the two finders differ (RECOMP_BLOOD=check)."""
    for a in python:
        if a not in blood:
            sys.exit(f'lifters differ: only Python finds the function {a:08X}')
        want, got = _parts_of(python[a]), _parts_of(blood[a])
        for name in want:
            if want[name] != got[name]:
                sys.exit(f'lifters differ: function {a:08X}, {name}\n--- python\n{want[name]}\n--- blood\n{got[name]}')
    if list(python) != list(blood):
        sys.exit(f'lifters differ: {len(python)} and {len(blood)} functions, or their order')


def same_texts(python, blood, what):
    """The same for texts: two lists."""
    for k, (a, b) in enumerate(zip(python, blood)):
        if a != b:
            x, y = a.split('\n'), b.split('\n')
            n = next((n for n, (p, q) in enumerate(zip(x, y)) if p != q), min(len(x), len(y)))
            sys.exit(f'lifters differ: {what} {k}, line {n + 1}\n--- python\n' + '\n'.join(x[max(0, n - 6):n + 2]) + '\n--- blood\n' + '\n'.join(y[max(0, n - 6):n + 2]))
    if len(python) != len(blood):
        sys.exit(f'lifters differ: {len(python)} and {len(blood)} of {what}')


if __name__ == '__main__':
    print(__doc__)
    print('program:', blood_run.program())
