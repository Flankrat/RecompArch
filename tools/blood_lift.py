# SPDX-License-Identifier: GPL-3.0-or-later
"""The GameCube/Wii (and Wii U) lifter's slow part, done by the Blood program (tools/blood/, tools/blood_run.py).

tools/recomp.py asks bodies() here first: the program translates every function it knows how to, on all
processor cores, into the same text as FuncGen. What is unusual (a function with an inserted Gecko code or a
game option's writes, a word FuncGen would refuse) is translated by FuncGen as always.

  python tools/blood_lift.py --help
"""
import bisect
import itertools
import struct
import sys
import time

import blood_run

OVERRIDE_KINDS = {'OSSaveContext': 1, 'OSLoadContext': 2, 'GameSetjmp': 3, 'GameSetjmp2': 4}


class LazyEntries:
    """A function's entries, cut out of its text only when something asks for them (merging releases,
    continuations). len() is known at once."""
    __slots__ = ('text', 'table', '_list', '_labels')

    def __init__(self, text, table):
        self.text, self.table, self._list, self._labels = text, table, None, None

    def __len__(self):
        return len(self.table) // 2

    def _entries(self):
        if self._list is None:
            out, at = [], 0
            for label, size in zip(self.table[::2], self.table[1::2]):
                at += label
                out.append(self.text[at:at + size])
                at += size + (size > 0)
            self._list = out
        return self._list

    def __iter__(self):
        return iter(self._entries())

    def __getitem__(self, index):
        return self._entries()[index]

    def __eq__(self, other):
        return self._entries() == list(other)

    def same_as(self, other):
        """Whether another function has the same entries and labels, without cutting them out (no: perhaps)."""
        return isinstance(other, LazyEntries) and self.table == other.table and self.text == other.text

    def ready_text(self, labels):
        """The function's lines with its label lines, when `labels` are the ones they were made with."""
        return self.text if labels == self.labels() else None

    def labels(self):
        """The entries that have a label (Body.labels)."""
        if self._labels is None:
            self._labels = frozenset(itertools.compress(range(len(self)), self.table[::2]))
        return self._labels


class _Job(blood_run.Job):
    """A PowerPC job: also sections, whose bytes are written once, and texts by address."""

    def __init__(self):
        super().__init__()
        self.blobs, self.blob_index = [], {}

    def named(self, table):
        self.u32(len(table))
        for address in sorted(table):
            self.u32(address)
            self.text(table[address])

    def section(self, data):
        """The number of a section's bytes; the same bytes are written once."""
        key = id(data)
        if key not in self.blob_index:
            self.blob_index[key] = len(self.blobs)
            self.blobs.append(data)
        return self.blob_index[key]

    def whole(self):
        head = blood_run.Job()
        head.u32(0x314A4C52, len(self.blobs))
        for data in self.blobs:
            head.blob(data)
        return head.data() + self.data()


def _write_unit(job, unit, parent, funcs, main_funcs, names, settings):
    """One Release or module: what FuncGen reads of it, for the functions given."""
    fprf, div_zero, accurate_nans, mmu, low_dcbz, mmio_lower, stack_forward = settings
    reloc = getattr(unit, 'reloc_k', None)
    far_jumps = getattr(unit, 'far_jumps', None)   # (only a Wii U program has them: cafe_recomp.CafeProgram)
    flags = (fprf | div_zero << 1 | accurate_nans << 2 | mmu << 3 | low_dcbz << 4 | mmio_lower << 5
             | stack_forward << 6 | (reloc is not None) << 7 | (far_jumps is not None) << 8)
    job.u32(flags, reloc or 0, getattr(unit, 'canon_lo', 0), getattr(unit, 'canon_hi', 0), parent, main_funcs)
    job.u32(len(unit.dol.sections))
    for s in unit.dol.sections:
        job.u32(s.addr, job.section(s.data))
    job.list(f['start'] for f in funcs)
    job.list(f['end'] for f in funcs)
    for f in funcs:
        tables = f.get('jt') or {}
        job.u32(len(tables))
        for address, targets in tables.items():
            job.u32(int(address))
            job.list(targets)
    job.named(names)
    job.named(unit.patches)
    job.named({a: v[0] for a, v in unit.probes.items()})
    job.named({a: v[1] for a, v in unit.probes.items()})
    overrides = getattr(unit, 'overrides', None) or {}
    job.list(sorted(overrides))
    job.list(OVERRIDE_KINDS.get(overrides[a], 0) for a in sorted(overrides))
    dyn = getattr(unit, 'dyn', None) or {}
    job.list(sorted(dyn))
    job.list(int(dyn[a] == 'rel24') for a in sorted(dyn))
    job.list(sorted(far_jumps or ()))
    job.list(far_jumps[a] for a in sorted(far_jumps or ()))
    for name in ('patch_sites', 'stack_jumps', 'hot_entries'):
        job.list(sorted(getattr(unit, name, None) or ()))


def hardware_accesses(dol, funcs):
    """tools/native_layers.py scan(): [(function start, address, whether it writes)] of every access through
    a known hardware address, in order; None when the program can't be used."""
    if blood_run.program() is None:
        return None
    job = _Job()
    code = [s for s in dol.text if not (s.embedded or s.container)]
    if any(a.addr < b.addr + b.size and b.addr < a.addr + a.size for i, a in enumerate(code) for b in code[:i]):
        return None     # (where two overlap, Python reads the last)
    job.u32(0x31534C52, len(code))
    for s in code:
        job.u32(s.addr)
        job.blob(s.data)
    job.list(f['start'] for f in funcs)
    job.list(f['end'] for f in funcs)
    return blood_run.read_result(blood_run.start('hwscan', job.data()), lambda data: _accesses(data, funcs))


def _accesses(data, funcs):
    if data[:4] != b'RLH1':
        raise ValueError('not a result')
    return [(funcs[i]['start'], address, bool(store)) for i, address, store in struct.iter_unpack('<3I', data[4:])]


def _python_addresses(unit):
    """Where a Gecko code is inserted or an option writes: FuncGen translates those functions."""
    return sorted(set(getattr(unit, 'inserts', None) or ()) | set(getattr(unit, 'switched', None) or ()))


def lift(units, body_type, display_name, settings_of):
    """{(unit number, function start): Body} of what the program translated, or None when it can't be used.
    units: [(unit, parent number, functions, how many of them are main.dol's, {start: name})]."""
    if blood_run.program() is None:
        return None
    job, asked = _Job(), []
    job.u32(len(units))
    for number, (unit, parent, funcs, main_funcs, names) in enumerate(units):
        _write_unit(job, unit, parent, funcs, main_funcs, names, settings_of(unit))
        asked += [(number, unit, f) for f in funcs]
    return blood_run.read_result(blood_run.start('lift', job.whole()), lambda data: _bodies(data, asked, body_type, display_name))


def _bodies(data, asked, body_type, display_name):
    out, at, special = {}, 8, {}
    if struct.unpack_from('<2I', data) != (0x314F4C52, len(asked)):
        raise ValueError('not a result')
    for number, unit, f in asked:
        left_to_python, = struct.unpack_from('<I', data, at)
        at += 4
        if left_to_python:
            continue
        count, = struct.unpack_from('<I', data, at)
        table = struct.unpack_from(f'<{2 * count}I', data, at + 4)
        at += 4 + 8 * count
        size, = struct.unpack_from('<I', data, at)
        text = data[at + 4:at + 4 + size].decode('utf-8')
        at += 4 + size
        if number not in special:
            special[number] = _python_addresses(unit)
        k = bisect.bisect_left(special[number], f['start'])
        if not text.isascii() or k < len(special[number]) and special[number][k] < f['end']:
            continue   # (the lengths count bytes; a patch text with other letters is Python's)
        entries = LazyEntries(text, table)
        out[number, f['start']] = body_type(display_name(f), entries.labels(), entries)
    if at != len(data):
        raise ValueError('not the whole result')
    return out


def bodies(release, make, body_type, display_name, settings_of):
    """Release.bodies(): {function key: Body}. make(unit, function) is the Python lifter."""
    started = time.perf_counter()
    units = [(release, 0, release.funcs, len(release.main_funcs), {a: n for a, n in release.names.items() if isinstance(a, int)})]
    module_names = {}
    for key, name in release.names.items():
        if isinstance(key, tuple):
            module_names.setdefault(key[0], {})[key[1]] = name
    units += [(m, 0, m.funcs, 0, module_names.get(m.idx, {})) for m in release.mods]
    done = lift(units, body_type, display_name, settings_of)
    if done is None:
        return None
    check = blood_run.checking()
    out, by_python = {}, 0
    for number, (unit, _, funcs, _, _) in enumerate(units):
        for f in funcs:
            body = done.get((number, f['start']))
            if body is None:
                by_python += 1
                body = make(unit, f)
            elif check:
                same(make(unit, f), body, f)
            out[f['start'] if number == 0 else (unit.idx, f['start'])] = body
    print(f'blood lifter: {len(out) - by_python} functions, {by_python} by the Python one, '
          f'{time.perf_counter() - started:.2f} s{", all the same" if check else ""}', file=sys.stderr)
    return out


def espresso_bodies(program, funcs, make, body_type, display_name, settings):
    """tools/cafe_recomp.py generate(): make(function) for each function, in order; the program does those it can."""
    done = lift([(program, 0, funcs, 0, program.names)], body_type, display_name, lambda unit: settings) or {}
    for f in funcs:
        body = done.get((0, f['start']))
        if body is None:
            yield make(f)
        else:
            if blood_run.checking():
                same(make(f), body, f)
            yield body


def same(python, blood, f):
    """Stops the build where the two lifters differ (RECOMP_BLOOD=check)."""
    if python.labels == blood.labels and list(python.entries) == list(blood.entries):
        return
    for i, (a, b) in enumerate(zip(python.entries, blood.entries)):
        if a != b:
            sys.exit(f'lifters differ: function {f["start"]:08X}, entry {i} ({f["start"] + 4 * (i - 1):08X})\n'
                     f'--- python\n{a}\n--- blood\n{b}')
    sys.exit(f'lifters differ: function {f["start"]:08X}: labels {sorted(python.labels ^ blood.labels)[:9]}, '
             f'{len(python.entries)} and {len(blood.entries)} entries')


if __name__ == '__main__':
    print(__doc__)
    print('program:', blood_run.program())
