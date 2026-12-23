# SPDX-License-Identifier: GPL-3.0-or-later
"""Compiled SH-2 code against the interpreter, on random programs (random_sh2.py) and on program files.

  python tools/saturn_test/compare_sh2.py MACHINE_TEST [--seeds 1-12] [--frames 60] [--cxx clang++] [PROGRAM ...]

MACHINE_TEST is the built recomparch_saturn_machine_test. Each program is compiled with tools/saturn_sh2.py and run twice by
MACHINE_TEST --compare, which wants registers, clocks, caches, memory, instruction counts, picture and sound to be the same
after every frame. Ends with 1 if any program differs or couldn't be compiled.
"""
import argparse
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.dirname(HERE), HERE]
import random_sh2  # noqa: E402
import saturn_sh2  # noqa: E402


def compare(machine, program, folder, cxx, frames, jobs):
    """(equal, what the machine test said)"""
    library = os.path.join(folder, 'code.dll' if os.name == 'nt' else 'code.so')
    saturn_sh2.main([program, '-o', folder, '--library', library, '--cxx', cxx, '--jobs', str(jobs)])
    r = subprocess.run([machine, '--compare', library, program, str(frames)], capture_output=True, text=True, timeout=1800)
    return r.returncode == 0 and r.stdout.startswith('EQUAL'), (r.stdout + r.stderr).strip()


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('machine')
    ap.add_argument('program', nargs='*')
    ap.add_argument('--seeds', default='1-12', help='first-last')
    ap.add_argument('--frames', type=int, default=60)
    ap.add_argument('--cxx', default=os.environ.get('CXX', 'clang++'))
    ap.add_argument('--jobs', type=int, default=2)
    a = ap.parse_args(argv)
    first, _, last = a.seeds.partition('-')
    todo = [(f'random program {s}', s) for s in range(int(first), int(last or first) + 1)] + [(p, None) for p in a.program]
    bad = 0
    for name, seed in todo:
        with tempfile.TemporaryDirectory() as folder:
            program = name
            if seed is not None:
                program = os.path.join(folder, 'random.bin')
                with open(program, 'wb') as f:
                    f.write(random_sh2.program(seed))
            try:
                equal, text = compare(os.path.abspath(a.machine), program, folder, a.cxx, a.frames, a.jobs)
            except (SystemExit, subprocess.SubprocessError) as e:
                equal, text = False, str(e)
            bad += not equal
            print(f'{name}: {text}', flush=True)
    print(f'{len(todo) - bad} of {len(todo)} equal')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
