# SPDX-License-Identifier: GPL-3.0-or-later
"""The Nintendo DS lifter's work (tools/nds_recomp.py), done by the Blood program in one run (tools/blood/arm/nds.blood,
tools/blood_run.py): it finds the functions of all pieces of a game and writes the C++ files.

  recompile(...)   what tools/nds_recomp.py recompile() writes. It asks here first, and does the work itself when the answer
                   is None: no program, something it leaves to Python, a damaged result.

  python tools/blood_nds.py --help
"""
import collections
import os
import struct
import sys
import time

import blood_arm
import blood_run

# files: [(name, text)]; pieces: [(functions, instructions)]
Result = collections.namedtuple('Result', 'functions instructions hard pieces files')


def _job(pieces, arches, name, prefix, comments, per_file, head, macros):
    """The job's bytes, or None when it is Python's"""
    from arm import flow
    job = blood_run.Job()
    job.u32(0x314E5241, int(bool(comments)), per_file)
    for text in (name, prefix, head, macros(9), macros(7)):
        job.text(text)
    job.u32(len(pieces))
    for p in pieces:
        if p.cpu not in arches or not all(type(a) is int and type(t) is bool for a, t in p.entries):
            return None
        job.u32(p.cpu, blood_arm._features(arches[p.cpu]))
        job.list(a for a, _ in p.entries)
        job.list(int(t) for _, t in p.entries)
        if not blood_arm._put_image(job, flow.Image(p.segments)):
            return None
    return job.data()


def _read(data):
    """arm-nds's answer (nds.blood nds_job)"""
    mark, functions, instructions, hard, count = struct.unpack_from('<5I', data, 0)
    if mark != 0x314D5241 or count * 8 > len(data):
        raise ValueError('not its mark')
    counts = struct.unpack_from(f'<{2 * count}I', data, 20)
    at = 20 + 8 * count
    number, = struct.unpack_from('<I', data, at)
    at, files = at + 4, []
    for _ in range(number):
        pair = []
        for _ in range(2):
            n, = struct.unpack_from('<I', data, at)
            if at + 4 + n > len(data):
                raise ValueError('a text that is cut off')
            pair.append(data[at + 4:at + 4 + n].decode('utf-8'))
            at += 4 + n + 3 & ~3
        files.append(tuple(pair))
    if at != len(data) or not files or files[-1][0] != 'table.cpp':
        raise ValueError('its files')
    return Result(functions, instructions, hard, list(zip(counts[::2], counts[1::2])), files)


def _compare(result, report, folder):
    """RECOMP_BLOOD=check: ends the build when Python's report or one of its files is another"""
    ours = result.functions, result.instructions, result.hard, [n for n, _ in result.files]
    python = report.functions, report.instructions, report.hard, report.files
    if ours != python:
        sys.exit(f'DS lifters differ: Python {python}, Blood {ours}')
    for name, text in result.files:
        with open(os.path.join(folder, name), encoding='utf-8', newline='') as fp:
            other = fp.read()
        if other != text:
            a, b = other.split('\n'), text.split('\n')
            k = next((k for k, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
            sys.exit(f'DS lifters differ: {name}, line {k + 1}\n--- python\n' + '\n'.join(a[max(0, k - 3):k + 2]) + '\n--- blood\n' + '\n'.join(b[max(0, k - 3):k + 2]))


def recompile(pieces, arches, name, prefix, comments, per_file, head, macros, python, folder):
    """The files of nds_recomp.python_recompile() -> Result, or None: then Python does the work. python() does it in any case, into
    the folder, and gives its Report (RECOMP_BLOOD=check). arches: {processor: its features}; macros(processor): a file's own"""
    if blood_run.program() is None or not blood_arm._python_is_known():
        return None
    started = time.perf_counter()
    try:
        job = _job(pieces, arches, name, prefix, comments, per_file, head, macros)
    except (struct.error, TypeError):                   # (a number that is none, or out of bounds)
        job = None
    result = None if job is None else blood_run.read_result(blood_run.start('arm-nds', job), _read)
    if result is None or len(result.pieces) != len(pieces):
        return None
    note = ''
    if blood_run.checking():
        _compare(result, python(), folder)
        note = ', all the same'
    print(f'blood DS lifter: {result.functions} functions, {time.perf_counter() - started:.2f} s{note}', file=sys.stderr)
    return result


if __name__ == '__main__':
    print(__doc__)
    print('program:', blood_run.program())
