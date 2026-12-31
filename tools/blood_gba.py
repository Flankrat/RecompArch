# SPDX-License-Identifier: GPL-3.0-or-later
"""The whole Game Boy Advance recompiler in one run of the Blood program (tools/blood/arm/cartridge.blood, tools/blood_run.py).

  recompile(...)   the files of tools/gameboy/gba_recomp.py recompile(), and its Code and groups as objects that work out what
                   is in them only when somebody asks. None: no program, something it leaves to Python, a damaged result.

  python tools/blood_gba.py --help
"""
import array
import collections.abc
import os
import struct
import sys
import time
import zlib

import blood_arm
import blood_run
from arm import emit_blocks

MOST = 0x02000000       # bytes of a cartridge


class Groups(collections.abc.Sequence):
    """Code.groups()'s list: [(thumb, [address, ...])]"""

    def __init__(self, lengths, addresses):
        self.lengths, self.addresses, self.made = lengths, addresses, None

    def _list(self):
        if self.made is None:
            self.made, at = [], 0
            for n in self.lengths:
                self.made.append((bool(n & 1), self.addresses[at:at + (n >> 1)].tolist()))
                at += n >> 1
        return self.made

    def __len__(self):
        return len(self.lengths)

    def __getitem__(self, k):
        return self._list()[k]

    def __eq__(self, other):
        return self._list() == (other._list() if isinstance(other, Groups) else other)


class Code(emit_blocks.Code):
    """emit_blocks.Code of which so far only the numbers are known"""

    def __init__(self, empty, counts, groups):
        self.__dict__.update({k: v for k, v in vars(empty).items() if k != 'insns'}, number=counts, places=groups)

    def __getattr__(self, name):
        if name != 'insns':
            raise AttributeError(name)
        self.insns = {False: {}, True: {}}
        for thumb, addresses in self.places:
            for a in addresses:
                self._add(a, thumb)
        return self.insns

    def counts(self):
        return super().counts() if 'insns' in self.__dict__ else self.number

    def __len__(self):
        return sum(self.counts())


def _job(rom, name, head, missed, max_function, per_file, every, around, rounds):
    """The job's bytes, or None when it is Python's"""
    if not (isinstance(rom, (bytes, bytearray)) and 0 < len(rom) <= MOST and isinstance(name, str) and isinstance(missed, (list, tuple))):
        return None
    if not all(type(n) is int for n in (max_function, per_file)) or max_function < 1:
        return None
    if not all(type(a) is int and 0 <= a < 1 << 31 and type(t) is bool for a, t in missed):
        return None
    top = 0xFFFFFFFF
    job = blood_run.Job()
    job.u32(0x31475241, int(bool(every)), around, rounds, min(max_function, top), min(max(per_file, 0), top), zlib.crc32(rom))
    job.text(head)
    job.text(name)
    job.blob(rom)
    job.list(0x08000000 + a for a, _ in missed)
    job.list(int(t) for _, t in missed)
    return job.data()


def _read(data):
    """arm-gba's answer -> ((ARM instructions, Thumb instructions), [(file name, bytes)], Groups)"""
    view, at = memoryview(data), 16
    if len(data) < 20 or len(data) % 4 or data[:4] != b'ARH1':
        raise ValueError
    arm, thumb, count = struct.unpack_from('<3I', data, 4)
    files = []
    for _ in range(count):
        pair = []
        for _ in range(2):
            n, = struct.unpack_from('<I', data, at)
            if at + 4 + n > len(data):
                raise ValueError
            pair.append(view[at + 4:at + 4 + n])
            at += 4 + n + 3 & ~3
        files.append((str(pair[0], 'utf-8'), pair[1]))
    if len(files) < 2:                                  # (the header and the table at least)
        raise ValueError
    n, = struct.unpack_from('<I', data, at)
    numbers = array.array('I', data[at + 4:])
    if sys.byteorder == 'big':
        numbers.byteswap()
    lengths, addresses = numbers[:n], numbers[n:]
    if len(lengths) != n or sum(v >> 1 for v in lengths) != len(addresses) or arm + thumb != len(addresses):
        raise ValueError
    return (arm, thumb), files, Groups(lengths, addresses)


def _put(path, data):
    """gba_recomp.write_if_changed() of bytes"""
    try:
        if os.path.getsize(path) == len(data):
            with open(path, 'rb') as f:
                if f.read() == data:
                    return
    except OSError:
        pass
    with open(path, 'wb') as f:
        f.write(data)


def recompile(rom, name, out_dir, head, missed, max_function, per_file, every, around, rounds, empty, python):
    """gba_recomp.recompile(), or None: then Python does it. empty: a Code of this cartridge with nothing in it. python() does all of
    it in any case (RECOMP_BLOOD=check)"""
    if blood_run.program() is None or not blood_arm._python_is_known():
        return None
    started = time.perf_counter()
    try:
        job = _job(rom, name, head, missed, max_function, per_file, every, around, rounds)
    except (struct.error, TypeError, ValueError):       # (a number that is none, or out of bounds)
        job = None
    made = None if job is None else blood_run.read_result(blood_run.start('arm-gba', job), _read)
    if made is None:
        return None
    counts, texts, groups = made
    code = Code(empty, counts, groups)
    paths, note = [os.path.join(out_dir, n) for n, _ in texts], ''
    if blood_run.checking():
        _compare(python(), (paths[1:], code, groups), texts, paths)
        note = ', all the same'
    else:
        os.makedirs(out_dir, exist_ok=True)
        for path, (_, text) in zip(paths, texts):
            _put(path, text)
    print(f'blood GBA recompiler: {len(groups)} functions, {time.perf_counter() - started:.2f} s{note}', file=sys.stderr)
    return paths[1:], code, groups


def _compare(python, blood, texts, paths):
    """Stops at the first difference"""
    if python[0] != blood[0]:
        sys.exit(f'GBA recompilers differ: files {python[0]} and {blood[0]}')
    if blood[1].counts() != python[1].counts() or python[1].insns != blood[1].insns:
        sys.exit(f'GBA recompilers differ: instructions, {python[1].counts()} and {blood[1].counts()}')
    if list(python[2]) != list(blood[2]):
        sys.exit('GBA recompilers differ: groups')
    for path, (name, text) in zip(paths, texts):
        with open(path, 'rb') as f:
            a = f.read().replace(b'\r\n', b'\n').split(b'\n')
        b = bytes(text).split(b'\n')
        if a != b:
            k = next((k for k, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
            sys.exit(f'GBA recompilers differ: {name}, line {k + 1}\n--- python\n{a[k:k + 1]}\n--- blood\n{b[k:k + 1]}')


if __name__ == '__main__':
    print(__doc__)
    print('program:', blood_run.program())
