# SPDX-License-Identifier: GPL-3.0-or-later
"""The ARM lifter's slow parts, done by the Blood program (tools/blood/arm/, tools/blood_run.py).

  discover(...)   what tools/arm/flow.py discover() finds: the same Program. It asks here first, and does the work itself when
                  the answer is None: no program, something it leaves to Python, a damaged result.
  write(...)      the files of tools/arm/emit_functions.py write(), for a Program that discover() here has found.
  blocks(...)     the C functions of tools/arm/emit_blocks.py emit_all() (Game Boy Advance).

An instruction is worked out from its word by tools/arm/isa.py, as always, and only when somebody asks for a function's
`code`: the writer in Blood needs none of them.

  python tools/blood_arm.py --help
"""
import array
import bisect
import os
import struct
import sys
import time

import blood_run

# the features the program knows by name; the others change nothing in what tools/arm does
FEATURES = {'THUMB': 1, 'V5': 2, 'BLX': 4, 'V6': 8, 'HINTS': 16, 'UNALIGNED': 32, 'V7': 64, 'THUMB2': 128, 'DIV': 256,
            'V4': 0, 'CLZ': 0, 'DSP': 0, 'LDRD': 0, 'PLD': 0, 'BKPT': 0, 'SIMD': 0, 'EXCL': 0, 'VFP2': 0, 'VFP3': 0, 'NEON': 0}
GUESSES = ('a call that never comes back', 'a switch without a limit', 'a jump into a row of steps', 'a table of labels')
BAD = ('no instruction', 'an instruction no compiler writes')
REASONS = ('entry', 'call', 'table', 'pointer', 'gap')
TOP = 1 << 32


def _python_is_known():
    """Whether this Python goes through a set of numbers in the order CPython does: sets.blood python_order() says the same.
    What the finder finds can depend on it"""
    s = set()
    for k in range(40):
        s.add((0x100000 + k * 0x9E4) ^ (k << 13))
    return sys.implementation.name == 'cpython' and list(s) == python_order((0x100000 + k * 0x9E4) ^ (k << 13) for k in range(40))


def python_order(numbers):
    """The order in which CPython (Objects/setobject.c) goes through a set these different numbers were added to"""
    def place(table, n):
        mask = len(table) - 1
        perturb = (-2 if n == -1 else n) & 0xFFFFFFFFFFFFFFFF
        i = perturb & mask
        while True:
            for k in range(i, i + 10 if i + 9 <= mask else i + 1):
                if table[k] is None:
                    table[k] = n
                    return
            perturb >>= 5
            i = i * 5 + 1 + perturb & mask
    table = [None] * 8
    for used, n in enumerate(numbers, 1):
        place(table, n)
        if used * 5 >= (len(table) - 1) * 3:
            size, least = 8, used * 2 if used > 50000 else used * 4
            while size <= least:
                size *= 2
            old, table = table, [None] * size
            for m in old:
                if m is not None:
                    place(table, m)
    return [n for n in table if n is not None]


class LazyCode:
    """A function's instructions, not worked out yet: where each is, its size, and an IT's condition + 1 above that"""
    __slots__ = ('addresses', 'tags', 'thumb', 'made', 'given')

    def __init__(self, addresses, tags, thumb, made):
        self.addresses, self.tags, self.thumb, self.made, self.given = addresses, tags, thumb, made, None

    def spans(self):
        return zip(self.addresses, (t & 255 for t in self.tags))

    def insns(self):
        """{address: Insn}, as flow.py's walk() makes it"""
        out = self.made.insns(self)
        self.given = list(out.values())
        return out

    def stands(self, function):
        """Whether the function's instructions are still these"""
        code = function.__dict__.get('code')
        return code is None or self.given is not None and list(code) == self.addresses and list(code.values()) == self.given


class _Decoded:
    """The instructions of one program, each spelling worked out once"""

    def __init__(self, image, arch):
        self.image, self.arch, self.known = image, arch, {}
        self.starts = [s.address for s in image.segments]

    def _word(self, address, size):
        k = bisect.bisect_right(self.starts, address) - 1
        s = self.image.segments[k]
        while not s.address <= address < s.end:         # (an empty one at the same address)
            k -= 1
            s = self.image.segments[k]
        if address + size > s.end:                      # (its second half is in the next piece, or nowhere)
            return s.data[address - s.address:], self.image.read(address + 2, 2)
        return int.from_bytes(s.data[address - s.address:address - s.address + size], 'little')

    def _decode(self, address, tag, thumb):
        from arm import isa
        insn = isa.decode_at(lambda a: self.image.read(a, 2, code=True), lambda a: self.image.read(a, 4, code=True), address, thumb, self.arch)
        if tag >> 8:                                    # (flow.py Finder.within)
            quiet = getattr(insn, 'sets_flags', False) and insn.size == 2 and insn.op not in isa.COMPARES
            insn = isa.with_condition(insn, (tag >> 8) - 1, False if quiet else None)
        return insn

    def insns(self, code):
        out, known, thumb = {}, self.known, code.thumb
        for address, tag in zip(code.addresses, code.tags):
            key = self._word(address, tag & 255), tag, thumb
            insn = known.get(key)
            if insn is None:
                insn = known[key] = self._decode(address, tag, thumb)
            out[address] = insn
        return out


def _key(k):
    return k >> 1, bool(k & 1)


class _Result:
    """Reads arm-find's answer (job.blood result_of)"""

    def __init__(self, data):
        self.v, self.at = array.array('q'), 0
        self.v.frombytes(data)
        if sys.byteorder == 'big':
            self.v.byteswap()

    def one(self):
        self.at += 1
        return self.v[self.at - 1]

    def some(self, n):
        at, self.at = self.at, self.at + n
        if n < 0 or self.at > len(self.v):
            raise ValueError
        return self.v[at:self.at].tolist()

    def list(self):
        return self.some(self.one())

    def dict(self):
        keys = self.list()
        return zip(keys, self.some(len(keys)))

    def lists(self):
        return [(k, self.list()) for k in self.list()]

    def function(self, made):
        from arm import flow
        entry, thumb = _key(self.one())
        f = flow.Function.__new__(flow.Function)
        d = f.__dict__
        d['entry'], d['thumb'] = entry, thumb
        addresses = self.list()
        d['lazy_code'] = LazyCode(addresses, self.some(len(addresses)), thumb, made)
        for name in ('labels', 'links', 'unknown', 'literals', 'data',
                     'made', 'lost', 'pads', 'doors', 'far', 'backs'):
            d[name] = set(self.list())
        for name in ('calls', 'tails', 'falls'):
            d[name] = {a: _key(k) for a, k in self.dict()}
        d['bad'] = {a: BAD[k] for a, k in self.dict()}
        d['guesses'] = {a: GUESSES[k] for a, k in self.dict()}
        d['tables'] = dict(self.lists())
        d['fixed'] = dict(self.lists())
        d['cuts'] = {None if a < 0 else a: [_key(k) for k in to] for a, to in self.lists()}
        return f

    def program(self, image, arch):
        from arm import flow
        if self.one() != 0x31525241:
            raise ValueError
        made = _Decoded(image, arch)
        p = flow.Program(image, arch)
        for _ in range(self.one()):
            f = self.function(made)
            p.functions[f.key] = f
        p.found_by = {_key(k >> 3): REASONS[k & 7] for k in self.list()}
        p.without_code = set(map(_key, self.list()))
        p.refused = set(map(_key, self.list()))
        p.pointed = set(self.list())
        written, progress = frozenset(self.list()), self.list()
        p.missing = {_key(k): list(map(_key, who)) for k, who in self.lists()}
        p.written = {a: set(who) for a, who in self.lists()}
        if self.at != len(self.v):
            raise ValueError
        return p, written, progress


def _features(arch):
    """The features as the program has them, or None"""
    return None if not arch <= FEATURES.keys() else sum(FEATURES[n] for n in arch)


def _put_image(job, image):
    """Writes the program's pieces. False: something about them is unusual"""
    pieces, last = [s for s in image.segments if len(s.data)], 0
    for s in pieces:
        if type(s.address) is not int or s.address < last or s.end > TOP or not isinstance(s.data, (bytes, bytearray)):
            return False
        last = s.end
    job.u32(len(pieces))
    for s in pieces:
        job.u32(s.address, bool(s.code) | bool(s.constant) << 1)
        job.blob(s.data)
    return True


def _find_job(image, entries, arch, pointers, gaps, hints):
    """The job's bytes, or None when it is Python's"""
    from arm import flow
    features = _features(arch)
    if features is None or type(image) is not flow.Image or not isinstance(hints, (list, tuple, set, frozenset, range)) or not isinstance(entries, (list, tuple, set, frozenset)):
        return None
    entries, hints = list(entries), list(hints)
    if not all(type(a) is int and 0 <= a < TOP and type(t) is bool for a, t in entries) or not all(type(v) is int and 0 <= v < TOP for v in hints):
        return None
    job = blood_run.Job()
    job.u32(0x31465241, features, bool(pointers) | bool(gaps) << 1)
    if not _put_image(job, image):
        return None
    job.list(sorted(a for a in image.patched if 0 <= a < TOP))
    job.list(a for a, _ in entries)
    job.list(int(t) for _, t in entries)
    job.list(hints)
    return job.data()


def discover(image, entries, arch, pointers, gaps, hints, progress, python):
    """flow.discover(), or None: then Python does it. python() does it in any case (RECOMP_BLOOD=check)"""
    if blood_run.program() is None or not _python_is_known():
        return None
    started = time.perf_counter()
    job = _find_job(image, entries, arch, pointers, gaps, hints)
    data = None if job is None else blood_run.start('arm-find', job)
    if data is None:
        return None
    try:
        program, written, counts = _Result(data).program(image, arch)
    except (ValueError, IndexError):
        print('blood ARM finder not used (a damaged result); the Python one does the work', file=sys.stderr)
        return None
    note = ''
    if blood_run.checking():
        other = python()
        why = difference(other, program) or image.written != written and 'the words written to'
        if why:
            sys.exit(f'ARM finders differ: {why}')
        note = ', all the same'
    image.written = written
    if progress and not note:
        for count in counts:
            progress(f'pointers: {count} functions')
    print(f'blood ARM finder: {len(program.functions)} functions, {time.perf_counter() - started:.2f} s{note}', file=sys.stderr)
    return program


def _write_job(program, options):
    """The job's bytes, or None when it is Python's"""
    features, image, o = _features(program.arch), program.image, options
    if features is None or o.comments or not isinstance(o.name, str) or not isinstance(o.header, str) or not all(
            type(v) is int for v in (o.number, o.start, o.per_file)) or not (-TOP // 2 <= o.number < TOP // 2 and 0 <= o.start < TOP and 0 <= o.per_file < TOP):
        return None
    job = blood_run.Job()
    end = max((s.end for s in image.segments), default=0)
    job.u32(0x31575241, features, bool(o.movable) | bool(o.fold_constants) << 1 | bool(o.exact_flags) << 2 | bool(o.leaves) << 3,
            o.number & 0xFFFFFFFF, o.start, o.per_file, end & 0xFFFFFFFF, end >> 32)
    job.text(o.header)
    job.text(o.name)
    if not _put_image(job, image):
        return None
    job.list(sorted(a for a in image.patched if 0 <= a < TOP))
    job.list(sorted(a for a in image.written if 0 <= a < TOP))
    job.u32(len(program.functions))
    bit = lambda k: k[0] | k[1]
    for key in sorted(program.functions):
        f = program.functions[key]
        code = f.__dict__.get('lazy_code')
        if code is None or f.key != key or not code.stands(f):
            return None                                 # (found or changed by Python)
        job.u32(f.entry, int(f.thumb))
        job.list(code.addresses)
        job.list(code.tags)
        for some in (f.labels, f.links, f.lost, f.doors, f.far, f.backs, f.fixed):
            job.list(some)
        for some in (f.calls, f.tails, f.falls):
            job.list(some)
            job.u32(*map(bit, some.values()))
        job.list(f.tables)
        for to in f.tables.values():
            job.list(to)
        job.list(0xFFFFFFFF if a is None else a for a in f.cuts)
        for to in f.cuts.values():
            job.list(map(bit, to))
    return job.data()


def _files(data):
    """arm-write's answer: [(name, text)]"""
    if data[:4] != b'ARO1':
        raise ValueError
    out, at = [], 8
    for _ in range(int.from_bytes(data[4:8], 'little')):
        pair = []
        for _ in range(2):
            n = int.from_bytes(data[at:at + 4], 'little')
            if at + 4 + n > len(data):
                raise ValueError
            pair.append(data[at + 4:at + 4 + n].decode('utf-8'))
            at += 4 + n + 3 & ~3
        out.append(tuple(pair))
    if at != len(data):
        raise ValueError
    return out


def write(program, options, python, folder):
    """The files of emit_functions.write(): [(name, text)], or None: then Python writes them. python() does it in any case, into
    the folder (RECOMP_BLOOD=check)"""
    if blood_run.program() is None or not any('lazy_code' in f.__dict__ for f in program.functions.values()):
        return None
    started = time.perf_counter()
    try:
        job = _write_job(program, options)
    except (struct.error, TypeError):                   # (a number that is none, or out of bounds)
        job = None
    data = None if job is None else blood_run.start('arm-write', job)
    if data is None:
        return None
    try:
        texts = _files(data)
    except (ValueError, IndexError):
        print('blood ARM writer not used (a damaged result); the Python one does the work', file=sys.stderr)
        return None
    note = ''
    if blood_run.checking():
        files = python()
        if ['code.h', *files] != [name for name, _ in texts]:
            sys.exit(f'ARM writers differ: files {files}')
        for name, text in texts:
            with open(os.path.join(folder, name), encoding='utf-8') as fp:
                other = fp.read()
            if other != text:
                a, b = other.split('\n'), text.split('\n')
                k = next((k for k, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
                sys.exit(f'ARM writers differ: {name}, line {k + 1}\n--- python\n' + '\n'.join(a[max(0, k - 3):k + 2]) + '\n--- blood\n' + '\n'.join(b[max(0, k - 3):k + 2]))
        note = ', all the same'
    print(f'blood ARM writer: {len(texts)} files, {time.perf_counter() - started:.2f} s{note}', file=sys.stderr)
    return texts


def blocks(code, groups, name, python):
    """emit_blocks.emit_all(), or None: then Python does it. python() does it in any case (RECOMP_BLOOD=check)"""
    if blood_run.program() is None or not groups or not code.arch <= {'V4', 'THUMB'} or sum(len(g) for _, g in groups) != len(code):
        return None
    started = time.perf_counter()
    job = blood_run.Job()
    job.u32(0x31425241, _features(code.arch), len(groups))
    try:
        for thumb, addresses in groups:
            job.text(name(addresses[0], thumb))
            job.u32(int(thumb))
            job.list(addresses)
            insns = code.insns[thumb]
            job.list(insns[a].word for a in addresses)
    except (struct.error, KeyError):
        return None
    data = blood_run.start('arm-blocks', job.data())
    if data is None:
        return None
    texts, at = [], 4
    while at < len(data):
        n = int.from_bytes(data[at:at + 4], 'little')
        texts.append(data[at + 4:at + 4 + n].decode('utf-8', 'replace'))
        at += 4 + n
    if data[:4] != b'ARC1' or at != len(data) or len(texts) != len(groups):
        print('blood ARM block writer not used (a damaged result); the Python one does the work', file=sys.stderr)
        return None
    note = ''
    if blood_run.checking():
        for (thumb, addresses), a, b in zip(groups, python(), texts):
            if a != b:
                line = next((x, y) for x, y in zip(a.split('\n'), b.split('\n')) if x != y) if a.split('\n') != b.split('\n') else ''
                sys.exit(f'ARM block writers differ: {name(addresses[0], thumb)}\n--- python, blood\n{line}')
        note = ', all the same'
    print(f'blood ARM block writer: {len(texts)} functions, {time.perf_counter() - started:.2f} s{note}', file=sys.stderr)
    return texts


def difference(python, blood):
    """What two Programs differ in, or ''. The order of every dict counts, too"""
    a, b = list(python.functions), list(blood.functions)
    if a != b:
        return f'functions: only Python {sorted(set(a) - set(b))[:5]}, only Blood {sorted(set(b) - set(a))[:5]}, or their order'
    for key, f in python.functions.items():
        g = blood.functions[key]
        for name in f.__dataclass_fields__:
            x, y = getattr(f, name), getattr(g, name)
            if x != y or isinstance(x, dict) and list(x) != list(y):
                return f'function {key[0]:x}{"t" if key[1] else ""}: {name}: Python {x}, Blood {y}'
    for name in ('found_by', 'without_code', 'refused', 'missing', 'written', 'pointed'):
        x, y = getattr(python, name), getattr(blood, name)
        if x != y or isinstance(x, dict) and list(x) != list(y):
            return f'{name}: Python {x if len(x) < 50 else len(x)}, Blood {y if len(y) < 50 else len(y)}'
    return ''


if __name__ == '__main__':
    print(__doc__)
    print('program:', blood_run.program())
