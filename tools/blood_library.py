# SPDX-License-Identifier: GPL-3.0-or-later
"""What recognising a console's own library in a GameCube or Wii game asks of every function, done by the Blood program
(tools/blood/library.blood, tools/blood_run.py): who refers to it (tools/native_layers.py), its fingerprint
(tools/sdk_find.py) and the exact shapes it has (tools/sdk_libs.py). Each asks here first and does the work itself
when the answer is None.

  python tools/blood_library.py --help
"""
import struct

import blood_run


def _job(dol, funcs, of_code):
    """The program's sections and functions; None when one is of a kind only Python knows. of_code(section): its
    words count as code."""
    job = blood_run.Job()
    job.u32(0x31424C52, len(dol.sections))
    datas = {id(s) for s in dol.data}
    for s in dol.sections:
        if len(s.data) != s.size or not 0 <= s.addr < 1 << 32:
            return None
        job.u32(s.addr, 1 if of_code(s) else 0 if id(s) in datas else 2)
        job.blob(s.data)
    if [id(s) for s in dol.data] != [id(s) for s in dol.sections if id(s) in datas] or any(of_code(s) and id(s) in datas for s in dol.sections):
        return None
    if any(not 0 <= f['start'] <= f['end'] < 1 << 32 for f in funcs):
        return None
    job.list(f['start'] for f in funcs)
    job.list(f['end'] for f in funcs)
    return job


def references(dol, funcs):
    """native_layers.py's (loads, refs, members) of a program: {start: [(register, address made there)]}, {start: who
    refers to it}, [the functions of each run of pointers in the data]. None: Python's to do."""
    if blood_run.program() is None or len({f['start'] for f in funcs}) != len(funcs):
        return None
    texts = {id(s) for s in dol.text if not (s.embedded or s.container)}
    job = _job(dol, funcs, lambda s: id(s) in texts)
    if job is None:
        return None
    return blood_run.read_result(blood_run.start('uses', job.data()), lambda data: _references(data, funcs))


def _references(data, funcs):
    if data[:4] != b'RLU1' or len(data) % 4:
        raise ValueError('not a result')
    n = struct.unpack(f'<{len(data) // 4}I', data)
    at, loads, refs, members = 1, {}, {}, []
    for f in funcs:
        end = at + 1 + 2 * n[at]
        loads[f['start']] = list(zip(n[at + 1:end:2], n[at + 2:end:2]))
        at = end
    end = at + 1 + 2 * n[at]
    for target, by in zip(n[at + 1:end:2], n[at + 2:end:2]):
        refs.setdefault(target, set()).add(by)
    runs, at = n[end], end + 1
    for _ in range(runs):
        run = n[at + 1:at + 1 + n[at]]
        members.append(set(run))
        for x in run:
            refs.setdefault(x, set()).add(('table', len(members) - 1) if len(run) > 1 else None)
        at += 1 + n[at]
    if at != len(n):
        raise ValueError('not the whole result')
    return loads, refs, members


def prints(dol, funcs, builds=()):
    """([the fingerprint (sdk_find.code_hash) of each function, None: Python's to do], [(number of the function, of the
    build)] of the functions that have one of `builds`, [(fewest words, code_shape.CodeShape)]), in the order Python
    meets them. None: all of it is Python's."""
    if blood_run.program() is None:
        return None
    texts = {id(s) for s in dol.text}
    job = _job(dol, funcs, lambda s: id(s) in texts)
    if job is None:
        return None
    from code_shape import MASKS
    job.u32(len(builds))
    for least, shape in builds:
        job.u32(least, shape.words, len(shape.runs))
        for first, last, kind in shape.runs:
            job.u32(first, last, MASKS[kind], int(kind == 'u'))
        job.u32(len(shape.calls))
        for call in shape.calls:
            job.u32(*call)
        job.blob(bytes.fromhex(shape.digest))
    return blood_run.read_result(blood_run.start('prints', job.data()), lambda data: _prints(data, len(funcs), len(builds)))


def _prints(data, functions, builds):
    if data[:4] != b'RLP1':
        raise ValueError('not a result')
    keys = [data[at + 4:at + 12].hex() if data[at] else None for at in range(4, 4 + 12 * functions, 12)]
    count, = struct.unpack_from('<I', data, 4 + 12 * functions)
    pairs = list(struct.iter_unpack('<2I', data[8 + 12 * functions:]))
    if len(pairs) != count or any(f >= functions or b >= builds for f, b in pairs):
        raise ValueError('not the whole result')
    return keys, pairs


if __name__ == '__main__':
    print(__doc__)
    print('program:', blood_run.program())
