# SPDX-License-Identifier: GPL-3.0-or-later
"""The loop over every word of a GameCube or Wii game's code for its coverage report (tools/coverage.py _scan), done by
the Blood program (tools/blood/coverage.blood, tools/blood_run.py) for the main program and all its modules in one run.

  python tools/blood_coverage.py --help
"""
import struct

import blood_run


def scan(programs):
    """What coverage._scan gives for each of [(sections, funcs, data)], or None: Python's to do."""
    if not programs or blood_run.program() is None:
        return None
    job = blood_run.Job()
    job.u32(0x31564C52, len(programs))
    for sections, funcs, data in programs:
        spans = sorted((addr, addr + len(code)) for _, addr, code in sections)
        # (nothing it could read otherwise than Python does: a word in two sections, odd addresses, half a word)
        if any(b[0] < a[1] for a, b in zip(spans, spans[1:])) or any(a % 4 or a < 0 or e % 4 or e > 0xFFFFFFF0 for a, e in spans):
            return None
        if any(s % 4 or not 0 <= s < 1 << 32 or not 0 <= e <= 0xFFFFFFF0 for s, e, _ in funcs):
            return None
        job.u32(len(sections))
        for _, addr, code in sections:
            job.u32(addr)
            job.blob(code)
        job.list(s for s, _, _ in funcs)
        job.list(e for _, e, _ in funcs)
        job.list(len(jt) for _, _, jt in funcs)
        try:
            job.list(a for _, _, jt in funcs for a in sorted(jt))
            job.list(sorted(data))
        except struct.error:        # (an address no word can have)
            return None
    return blood_run.read_result(blood_run.start('coverage', job.data()), lambda result: _results(result, programs))


def _results(result, programs):
    if result[:4] != b'RLW1' or len(result) % 4:
        raise ValueError('not a result')
    n = struct.unpack(f'<{len(result) // 4}I', result)
    at, out = 1, []

    def take(count):
        nonlocal at
        if at + count > len(n):
            raise ValueError('not the whole result')
        at += count
        return n[at - count:at]
    for sections, funcs, _ in programs:
        secs = []
        for name, addr, code in sections:
            inside, padding, unaccounted = take(3)
            if inside + padding + unaccounted != len(code) // 4:
                raise ValueError('words are missing')
            secs.append({'name': name, 'addr': addr, 'words': len(code) // 4, 'in_functions': inside, 'padding': padding, 'unaccounted': unaccounted})
        not_code, switches, tails, calls, stores = take(5)
        unaccounted, dynamic, pipes = (take(take(1)[0]) for _ in range(3))
        out.append({'sections': secs, 'unaccounted': list(unaccounted), 'not_code': not_code, 'switch_tables': switches, 'tail_calls': tails,
                    'dynamic_jumps': list(zip(dynamic[::2], dynamic[1::2])), 'bctrl_calls': calls, 'pipe_stores': stores,
                    'pipe_functions': list(pipes), 'functions': len(funcs)})
    if at != len(n):
        raise ValueError('not the whole result')
    return out


if __name__ == '__main__':
    print(__doc__)
    print('program:', blood_run.program())
