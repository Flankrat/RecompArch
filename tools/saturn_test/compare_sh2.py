# SPDX-License-Identifier: GPL-3.0-or-later
"""Compiled SH-2 code against the interpreter, on random programs (random_sh2.py), on programs whose code is changed by the
console's other chips (writes_sh2.py), on programs that make compiled code give way at once (give_way_sh2.py) and on program
files.

  python tools/saturn_test/compare_sh2.py MACHINE_TEST [--seeds 1-12] [--writes] [--give-way] [--frames 60] [--cxx clang++] [PROGRAM ...]

MACHINE_TEST is the built recomparch_saturn_machine_test. Each program is compiled with tools/saturn_sh2.py and run twice by
MACHINE_TEST --compare, which wants registers, clocks, caches, memory, instruction counts, picture and sound to be the same
after every frame. Ends with 1 if any program differs or couldn't be compiled, or if one of writes_sh2.py's shows nothing: a
part of it has to run compiled, and a part not, because the changed function is no longer what was compiled.
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.dirname(HERE), HERE]
import give_way_sh2  # noqa: E402
import random_sh2  # noqa: E402
import saturn_sh2  # noqa: E402
import writes_sh2  # noqa: E402


def compare(machine, program, folder, cxx, frames, jobs, limit=1800):
    """(equal, what the machine test said)"""
    library = os.path.join(folder, 'code.dll' if os.name == 'nt' else 'code.so')
    saturn_sh2.main([program, '-o', folder, '--library', library, '--cxx', cxx, '--jobs', str(jobs)])
    r = subprocess.run([machine, '--compare', library, program, str(frames)], capture_output=True, text=True, timeout=limit)
    return r.returncode == 0 and r.stdout.startswith('EQUAL'), (r.stdout + r.stderr).strip()


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('machine')
    ap.add_argument('program', nargs='*')
    ap.add_argument('--seeds', default='1-12', help='first-last')
    ap.add_argument('--writes', action='store_true', help="writes_sh2.py's programs too")
    ap.add_argument('--give-way', action='store_true', help="give_way_sh2.py's programs too, for two minutes each at most")
    ap.add_argument('--frames', type=int, default=60)
    ap.add_argument('--cxx', default=os.environ.get('CXX', 'clang++'))
    ap.add_argument('--jobs', type=int, default=2)
    a = ap.parse_args(argv)
    first, _, last = a.seeds.partition('-')
    todo = [(f'random program {s}', random_sh2.program, s) for s in range(int(first), int(last or first) + 1)]
    todo += [(f'changed code, {w}', writes_sh2.program, w) for w in (writes_sh2.WAYS if a.writes else ())]
    todo += [(f'gives way at once, {w}', give_way_sh2.program, w) for w in (give_way_sh2.WAYS if a.give_way else ())]
    todo += [(p, None, None) for p in a.program]
    bad = 0
    for name, make, which in todo:
        with tempfile.TemporaryDirectory() as folder:
            program = name
            if make:
                program = os.path.join(folder, 'program.bin')
                with open(program, 'wb') as f:
                    f.write(make(which))
            try:
                equal, text = compare(os.path.abspath(a.machine), program, folder, a.cxx, a.frames, a.jobs,
                                      120 if make is give_way_sh2.program else 1800)
            except (SystemExit, subprocess.SubprocessError) as e:
                equal, text = False, str(e)
            if equal and make is writes_sh2.program and not 20 < float(re.search(r'([0-9.]+) % of them compiled', text)[1]) < 99:
                equal, text = False, 'it changed no compiled code\n' + text
            bad += not equal
            print(f'{name}: {text}', flush=True)
    print(f'{len(todo) - bad} of {len(todo)} equal')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
