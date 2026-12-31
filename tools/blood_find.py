# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/analyze.py's work done by the Blood program (tools/blood/find.blood, tools/blood_run.py): where each
function of a GameCube, Wii or Wii U program begins and ends, and the cases of its switches.

tools/analyze.py functions_of() asks find() here first; the Python CodeFinder stays, as the reference and for
what the program hands back.

  python tools/blood_find.py --help
"""
import struct

import blood_run

SMALLEST = 0x20000   # bytes of code: below it Python is done before a program has started


def find(program, seeds, function_type, report, unfinished):
    """The functions of `program` as analyze.find_functions finds them, or None when Python has to.
    report(kind, *numbers) gets the progress ('orphans', 'code', 'pointers', 'later'), unfinished(addresses) the
    jumps whose table was not looked for to the end."""
    sections = [s for s in program.sections if s.size]
    texts, datas = [id(s) for s in program.text if s.size], [id(s) for s in program.data if s.size]
    kinds = [1 if id(s) in set(texts) else 0 if id(s) in set(datas) else 2 for s in sections]
    # (the program goes through code and data in the order of the sections)
    if ([id(s) for s, k in zip(sections, kinds) if k == 1] != texts or [id(s) for s, k in zip(sections, kinds) if k == 0] != datas
            or not all(isinstance(a, int) for a in (program.entry, *seeds))):
        return None
    job = blood_run.Job()
    job.u32(0x31464C52, program.entry & 0xFFFFFFFF)
    job.list(sorted({a for a in seeds if 0 <= a < 1 << 32}))
    job.u32(len(sections))
    for s, kind in zip(sections, kinds):
        if not 0 <= s.addr < 1 << 32 or len(s.data) != s.size:
            return None
        job.u32(s.addr, kind)
        job.blob(s.data)
    return blood_run.read_result(blood_run.start('find', job.data()), lambda data: _read(data, function_type, report, unfinished))


def _read(data, function_type, report, unfinished):
    if data[:4] != b'RLG1' or len(data) % 4:
        raise ValueError('not a result')
    n = struct.unpack(f'<{len(data) // 4}I', data)
    orphans, code, pointers, rounds = n[1:5]
    if orphans:
        report('orphans', orphans)
    report('code', code)
    report('pointers', pointers)
    at = 5
    for _ in range(rounds):
        report('later', *n[at:at + 2])
        at += 2
    unfinished(list(n[at + 1:at + 1 + n[at]]))
    at += 1 + n[at]
    functions = []
    count, at = n[at], at + 1
    for _ in range(count):
        start, end, switches = n[at:at + 3]
        at += 3
        tables = {}
        for _ in range(switches):
            size = n[at + 1]
            tables[n[at]] = list(n[at + 2:at + 2 + size])
            at += 2 + size
        functions.append(function_type(start, end, tables))
    if at != len(n):
        raise ValueError('not the whole result')
    return functions


if __name__ == '__main__':
    print(__doc__)
    print('program:', blood_run.program())
