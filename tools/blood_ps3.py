# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/ps3/ppu_translate.py's slow part done by the Blood program (tools/blood/ps3, tools/blood_run.py): the
functions of a PlayStation 3 program and their C++ text. ppu_translate.py stays, as the reference and for what the
program hands back: code at odd places, overlapping parts, addresses beyond 32 bits.

  python tools/blood_ps3.py --help
"""
import array
import sys

import blood_run

JOB, RESULT = 0x314A5350, 0x31525350
TOP = 0xFFFFF000


def _numbers(data):
    a = array.array('I', data)
    if sys.byteorder == 'big':
        a.byteswap()
    return a.tolist()


class Found:
    """What a build asks of a Finder that has found everything; anything else runs the Python one after all."""

    def __init__(self, summary, again):
        self.summary, self._again = summary, again

    def __getattr__(self, name):
        if name.startswith('__') or '_again' not in self.__dict__:
            raise AttributeError(name)
        again = self.__dict__['_again']
        if not isinstance(again, dict):
            again = self.__dict__['_again'] = vars(again())
        return again[name]


def translate(finder, per_file, gaps, longest, again):
    """(Found, the functions' addresses in order, [the text of each file's functions]), or None when Python has to.
    finder: a ppu_translate.Finder that hasn't begun; again(): one that has found everything."""
    p = finder.p
    if blood_run.program() is None:
        return None
    small = lambda *values: all(isinstance(v, int) and 0 <= v < 1 << 32 for v in values)
    code = sorted((a, b) for a, b in p.code if a < b)
    if (any(a & 3 or b & 3 or not 0 <= a < b <= TOP for a, b in code) or any(b > c for (_, b), (c, _) in zip(code, code[1:])) or code != [r for r in p.code if r[0] < r[1]]
            or not all(small(s.address, s.size) and s.address + s.size <= 1 << 32 for s in p.segments)
            or not all(small(*pair) for pair in finder.tocs.items()) or not small(finder.usual_toc, finder.most, longest, per_file) or not per_file):
        return None
    job = blood_run.Job()
    job.u32(JOB, len(p.segments))
    for s in p.segments:
        job.u32(s.address, s.size)
        job.blob(s.data)
    job.u32(len(code), *(x for r in code for x in r))
    job.list(x for pair in finder.tocs.items() for x in pair)
    job.u32(finder.usual_toc, finder.most, longest, int(bool(gaps)), per_file)
    done = blood_run.read_result(blood_run.start('ps3', job.data()), lambda data: _read(data, per_file))
    if done is None:
        return None
    numbers, order, texts = done
    summary = {'functions': len(order), 'from_gaps': numbers[0], 'instructions': numbers[1], 'code_words': sum((b - a) // 4 for a, b in p.code),
               'not_instructions': numbers[2], 'jump_tables': numbers[3], 'jumps_not_understood': numbers[4]}
    return Found(summary, again), order, texts


def _read(data, per_file):
    if len(data) < 28:
        raise ValueError('cut off')
    kind, *numbers, count = _numbers(data[:28])
    if kind != RESULT:
        raise ValueError('not a result')
    at = 28 + 4 * count
    order = _numbers(data[28:at])
    size, = _numbers(data[at:at + 4])
    _check_orders(_numbers(data[at + 4:at + 4 + 4 * size]))
    at += 4 + 4 * size
    files, = _numbers(data[at:at + 4])
    at += 4
    texts = []
    for _ in range(files):
        size, = _numbers(data[at:at + 4])
        texts.append(data[at + 4:at + 4 + size].decode('ascii'))
        at += 4 + size
    if at != len(data) or len(order) != count or files != (count + per_file - 1) // per_file:
        raise ValueError('not the whole result')
    return numbers, order, texts


def _check_orders(a):
    """Which function takes shared code can depend on the order Python goes through a set in: it must be this Python's."""
    at, starts = 0, set()
    while at < len(a):
        kind, added, size = a[at:at + 3]
        at += 3
        mine = starts if kind == 0 else set()
        for t in a[at:at + added]:
            mine.add(t)
        at += added
        if list(mine) != a[at:at + size]:
            raise ValueError('this Python goes through a set in another order')
        at += size


if __name__ == '__main__':
    print(__doc__)
    print('program:', blood_run.program())
