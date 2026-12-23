#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Plays RecompArch's own GameCube test program from start to end and checks what it answers.

  python tools/console_test/run_test.py --exe <the built RecompArch> [--llvm <folder>] [--seconds 60]
                                        [--kit <folder>] [--hub <folder>] [--build-only]

  1. make_test_disc.py: compiles program.c for the GameCube and lays it out as an installed game,
     in a hub folder of its own (the program's folder, games/RecompArchTest/)
     --hub: in this folder instead, for a program whose own folder must stay as it is (macOS's app)
  2. tools/build_game_code.py --new-game: what the hub runs for a game without a recipe: recipe,
     analysis, C++, and the library, with the kit's clang and lld only
     --kit: with the clang, linker and Python of a player's kit (tools/fetch_toolchain.py --dest)
     and nothing else: an empty environment, where no other compiler, SDK or Xcode is found
  3. the program plays it (--skip-launcher --hidden, no sound) until the test program says it is
     done; its log is <program's folder>/console_test/run.log
  4. the answers must be the ones the same C code gives when compiled for this computer
     (host_answers.c), and the picture must show the triangle on its blue background

Exit code 0 when everything fits. No game, no console file and no key is used anywhere.
"""
import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.dirname(HERE)
sys.path.insert(0, HERE)
sys.path.insert(0, TOOLS)
import build_game_dll   # noqa: E402
import make_test_disc as disc   # noqa: E402


def read_bmp(path):
    """(width, height, pixel(x, y) -> (red, green, blue)) of an uncompressed 24- or 32-bit .bmp."""
    with open(path, 'rb') as f:
        data = f.read()
    start, = struct.unpack_from('<I', data, 10)
    w, h, _, bits = struct.unpack_from('<iiHH', data, 18)
    step = bits // 8
    row = (w * step + 3) & ~3

    def pixel(x, y):
        at = start + (y if h < 0 else abs(h) - 1 - y) * row + x * step
        return data[at + 2], data[at + 1], data[at]
    return w, abs(h), pixel


def check_picture(path):
    """What is wrong with the picture, or None: the triangle's three corners and middle in their
    colours, dark blue beside it. (Loose limits: the picture went through the console's own video
    format and is scaled to the window.)"""
    w, h, pixel = read_bmp(path)

    def at(x, y):   # -1..1, y up
        return pixel(min(w - 1, int((x + 1) / 2 * w)), min(h - 1, int((1 - y) / 2 * h)))
    wrong = []
    for name, (x, y), good in (
            ('top, red', (0, 0.5), lambda r, g, b: r > 120 and r > 2 * b),
            ('right corner, green', (0.6, -0.68), lambda r, g, b: g > 120 and g > r and g > 2 * b),
            ('left corner, yellow', (-0.6, -0.68), lambda r, g, b: r > 120 and g > 90 and b < 90),
            ('beside it, dark blue', (-0.8, 0.8), lambda r, g, b: b > 50 and r < 50 and g < 50)):
        colour = at(x, y)
        if not good(*colour):
            wrong.append(f'{name}: {colour}')
    return '; '.join(wrong) or None


def host_answers(work):
    """{name: answer} of the same kernels on this computer."""
    from tests.cxx_compiler import find_cxx
    cxx = find_cxx() or sys.exit('console_test: no C compiler for this computer')
    exe = os.path.join(work, 'host_answers' + ('.exe' if os.name == 'nt' else ''))
    subprocess.run([*cxx, '-x', 'c', '-O2', '-ffp-contract=off', os.path.join(HERE, 'host_answers.c'), '-o', exe],
                   check=True)
    return dict(ln.split() for ln in subprocess.check_output([exe], text=True).splitlines())


def build_library(hub, install, llvm, kit=None):
    folder = os.path.join(hub, 'games', disc.NAME)
    lib = os.path.join(folder, 'game_code', disc.SHORT + build_game_dll.lib_ext(build_game_dll.host_target()))
    os.makedirs(os.path.dirname(lib), exist_ok=True)
    env, python = dict(os.environ), sys.executable
    if kit:
        kit = os.path.abspath(kit)
        nowhere = os.path.join(kit, 'nowhere')   # (macOS's own clang, a stand-in that starts Xcode's, fails with these)
        env = {k: v for k, v in os.environ.items() if k in ('HOME', 'TMPDIR', 'SYSTEMROOT', 'TEMP', 'TMP')}
        env.update(PATH=nowhere, DEVELOPER_DIR=nowhere, SDKROOT=nowhere,
                   PYTHONDONTWRITEBYTECODE='1')   # (as the app does: a signed kit stays as it is)
        llvm = os.path.join(kit, 'tools', 'llvm', 'bin')
        python = os.path.join(kit, 'python', *(['python.exe'] if os.name == 'nt' else ['bin', 'python3']))
    if llvm:
        env['RECOMP_LLVM'] = llvm
    env['RECOMP_HUB_GAMES'] = os.path.join(hub, 'games')
    subprocess.run([python, os.path.join(TOOLS, 'build_game_code.py'), '--game', disc.SHORT, '--new-game', install,
                    '--work', os.path.join(folder, 'build'), '--out', lib], check=True, env=env)
    return lib


def play(exe, install, work, seconds):
    """Runs the program until the test program is done; returns (its log's text, the pictures)."""
    log = os.path.join(work, 'run.log')
    nand = os.path.join(work, 'nand')
    os.makedirs(nand, exist_ok=True)
    for f in os.listdir(work):
        if f.startswith('shot_') or f == 'run.log':
            os.remove(os.path.join(work, f))
    cmd = [exe, '--skip-launcher', '--hidden', '--nobox', '--mute', '--scale', '1', '--nand', nand, '--data', install,
           '--log', log, '--shots', '20']
    print('running', ' '.join(cmd), flush=True)
    text, end = '', time.time() + seconds
    with open(os.path.join(work, 'output.txt'), 'wb') as out:
        p = subprocess.Popen(cmd, cwd=work, stdout=out, stderr=subprocess.STDOUT)
        try:
            while time.time() < end and p.poll() is None and '[UART] TEST END' not in text:
                time.sleep(0.5)
                if os.path.exists(log):
                    with open(log, encoding='utf-8', errors='replace') as f:
                        text = f.read()
        finally:
            if p.poll() is None:
                p.kill()
            else:
                print(f'the program ended by itself, exit code {p.returncode}')
            p.wait()
    shots = sorted(os.path.join(work, f) for f in os.listdir(work) if re.fullmatch(r'shot_\d+\.bmp', f))
    return text, shots


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--exe', required=True, help='the built program (out/RecompArch)')
    ap.add_argument('--llvm', help='folder with clang and lld (default: as tools/build_game_dll.py finds them)')
    ap.add_argument('--kit', help="a player's kit (tools/fetch_toolchain.py --dest): the library is built with it alone")
    ap.add_argument('--hub', help="the folder with games/ (default: the program's)")
    ap.add_argument('--seconds', type=float, default=60, help='how long the program may take')
    ap.add_argument('--build-only', action='store_true', help='steps 1 and 2 only')
    a = ap.parse_args()
    exe = os.path.abspath(a.exe)
    hub = os.path.abspath(a.hub) if a.hub else os.path.dirname(exe)
    work = os.path.join(hub, 'console_test')
    os.makedirs(work, exist_ok=True)
    folder = os.path.join(hub, 'games', disc.NAME)
    if os.path.isdir(folder):
        shutil.rmtree(folder)   # (this test's own folder, made again)
    install = disc.make(hub, a.llvm)
    lib = build_library(hub, install, a.llvm, a.kit)
    print(f'{lib}: {os.path.getsize(lib)} bytes', flush=True)
    if a.build_only:
        return 0
    want = host_answers(work)
    text, shots = play(exe, install, work, a.seconds)
    got = dict(re.findall(r'\[UART\] ([a-z]+) ([0-9a-f]{8})\s*$', text, re.M))
    problems = []
    for name, answer in want.items():
        ok = got.get(name) == answer
        print(f'  {name:9} {got.get(name, "(none)"):9} {"ok" if ok else "WRONG, this computer says " + answer}')
        if not ok:
            problems.append(name)
    if '[UART] TEST END' not in text:
        problems.append('the test program did not get to its end')
    # what it ran on, and whether anything had to be interpreted instead of running compiled
    for line in text.splitlines():
        if re.search(r'Vulkan device|Direct3D|OpenGL|SDL version|system:|interpret', line):
            print('  log: ' + line[:200])
    if shots:
        why = check_picture(shots[-1])
        print(f'  picture   {os.path.basename(shots[-1])}: {why or "ok"}')
        if why:
            problems.append('the picture')
    else:
        problems.append('no picture was saved')
    if problems:
        print('console_test: FAILED: ' + ', '.join(problems))
        print(text[-6000:])
        return 1
    print('console_test: all answers and the picture fit')
    return 0


if __name__ == '__main__':
    sys.exit(main())
