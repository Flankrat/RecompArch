#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""test_same_gba.py - does the Blood program make exactly the files of a Game Boy Advance cartridge that tools/gameboy/gba_recomp.py makes?

  python tools/blood/test_same_gba.py <RecompArch folder> <recomparch-lift program> [--rounds 400] [--seed 1] [--only cartridges] [--rom FILE.gba]
  python tools/blood/test_same_gba.py --help

cartridges: --rounds made-up ones (code of arm_programs.py and of tools/gba_test in pieces that call, load and jump to each other
over far distances, tables that name them, numbers that nearly do, noise and zeros), with every option, and find_code's page size and number
of rounds made small, so that a small cartridge has many parts; and every --rom. All files, the instructions, the groups, the counts.
edges: cartridges of a few bytes, arguments that are Python's, the objects that work out their contents when asked, files not written again.
damaged: job files cut off and with words changed: refused or answered in time, a cut one never answered; results cut off or
changed: never an error in the bridge, and the Python side does the work.
Stops at the first difference and prints it.
"""
import argparse
import os
import random
import struct
import sys
import tempfile
import time
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('repo')
ap.add_argument('exe')
ap.add_argument('--rounds', type=int, default=400)
ap.add_argument('--seed', type=int, default=1)
ap.add_argument('--only', action='append', default=[])
ap.add_argument('--rom', action='append', default=[], help='a cartridge of your own')
o = ap.parse_args()
sys.path[:0] = [os.path.join(os.path.abspath(o.repo), 'tools'), HERE]
os.environ['RECOMP_BLOOD_EXE'] = os.path.abspath(o.exe)
os.environ['RECOMP_BLOOD'] = '0'
import arm_programs  # noqa: E402
import blood_gba    # noqa: E402
import blood_run    # noqa: E402
from arm import emit_blocks, isa   # noqa: E402
from gameboy import gba_recomp    # noqa: E402
from gba_test.make_tests import Maker  # noqa: E402

ROM = gba_recomp.ROM
SEEN = {}


def stop(why):
    print('DIFFERENT:', why, flush=True)
    sys.exit(1)


def seen(what, n=1):
    SEEN[what] = SEEN.get(what, 0) + n


# ---------------------------------------------------------------- cartridges

def bl(at, to, thumb):
    """A call from one offset to another, in one state"""
    d = to - at - (4 if thumb else 8)
    return struct.pack('<2H', 0xF000 | d >> 12 & 0x7FF, 0xF800 | d >> 1 & 0x7FF) if thumb else struct.pack('<I', 0xEB000000 | d >> 2 & 0xFFFFFF)


def piece(rng, at, thumb, targets):
    """One function or a few, most of them with the instruction at their start that find_code looks for"""
    out = bytearray(rng.choice((b'\x00\xb5', b'\x10\xb5', b'\xf0\xb5', b'\xff\xb5', b'\x10\xb4')) if thumb else
                    struct.pack('<I', rng.choice((0xE92D4010, 0xE92D4000, 0xE92D5FFF, 0xE92D8010, 0xE92D0010)))) if rng.random() < .8 else bytearray()
    for _ in range(rng.choice((0, 1, 1, 2, 3))):
        to, state = rng.choice(targets)
        here = at + len(out)
        way = rng.random()
        if way < .5 and state == thumb:
            out += bl(here, to, thumb)
        elif thumb:                                     # ldr r0, =to; b over it
            out += struct.pack('<H', 0x46C0) * (here >> 1 & 1) + struct.pack('<2HI', 0x4800, 0xE001, ROM + to + state)
        else:                                           # ldr r0, [pc]; b over it; to
            out += struct.pack('<3I', 0xE59F0000, 0xEA000000, ROM + to + state)
    kind = rng.random()
    if kind < .55:
        out += arm_programs.code_of(rng, isa.V4T, ROM + at + len(out), rng.choice((16, 40, 100, 300)) & ~3, thumb)
    elif kind < .75:
        out += arm_programs.every_kind(rng, isa.V4T, rng.choice((20, 200)), thumb)
    if rng.random() < .3:                               # a call of the system or a coprocessor's word, and more behind it
        out += struct.pack('<2H', rng.choice((0xDF05, 0xDF00)), 0x2001) if thumb else struct.pack('<2I', rng.choice((0xEF050000, 0xEE000010)), 0xE3A00001)
    out += struct.pack('<2H', 0xBD00, 0x4770) if thumb else struct.pack('<2I', 0xE8BD8010, 0xE12FFF1E)
    return arm_programs.spoil(rng, out, rng.choice((0, 0, 0, 1, 3)))


def cartridge(rng, around):
    """-> (bytes, missed)"""
    if rng.random() < .05:
        return Maker(rng.getrandbits(30), rng.choice((5, 40))).program(), []
    size = rng.choice((rng.randrange(4, 9 * around), 8 * around, 8 * around + 1, rng.randrange(8, 14) * around, rng.randrange(14, 60) * around)) + rng.choice((0, 0, 0, 1, 2, 3))
    # (many zeros are one long function, and flow.py takes long over them)
    rom = bytearray(size if size < 9000 else rng.choice((b'\xff\xff', b'\xff\xff', b'\x70\x47', b'\x00\xbe')) * (size // 2 + 1))[:size]
    rom[:4] = bytes(4)
    for _ in range(rng.choice((0, 0, 1, 2))):           # a picture
        at, n = rng.randrange(size), rng.choice((40, 200, 900))
        rom[at:at + n] = rng.randbytes(len(rom[at:at + n]))
    targets = [(0, False)]
    for _ in range(rng.choice((1, 3, 8, 20))):
        thumb = rng.random() < .7
        targets.append((rng.choice((rng.randrange(size), rng.randrange(size) // around * around)) & ~(1 if thumb else 3), thumb))
    for at, thumb in targets[::-1]:
        code = piece(rng, at, thumb, targets)
        rom[at:at + len(code)] = code[:size - at]
    for _ in range(rng.choice((0, 0, 2, 6))):           # the neighbour nobody names
        thumb = rng.random() < .7
        at = min(rng.choice(targets)[0] + rng.randrange(400), size - 1) & ~(1 if thumb else 3)
        code = piece(rng, at, thumb, targets)
        rom[at:at + len(code)] = code[:size - at]
    if rng.random() < .4:                               # one leads to the next, far away, and nothing else names it
        # (from the start, or from a place nobody names either, so that only what lies between functions leads there)
        thumb, at, way, saves = rng.random() < .7, rng.choice((0, 0, 0, rng.randrange(size) & ~3)), rng.random(), rng.choice((0, .3, 1, 1))
        first = at
        while True:
            to = at + rng.randrange(3, 6) * around & ~3
            if to > size - 16:
                break
            state = (at != 0 or first != 0) and thumb
            save = rng.random() < saves and (b'\0\xb5' if state else struct.pack('<I', 0xE92D4000)) or b''
            if state and way < .5:
                code = save + bl(at + len(save), to, True) + b'\x70\x47'
            elif state:
                code = save + struct.pack('<H', 0x46C0) * (len(save) >> 1) + struct.pack('<2HI', 0x4800, 0x4700, ROM + to + 1)
            elif thumb:                                 # ldr r0, [pc]; bx r0
                code = struct.pack('<4I', 0xE59F0000, 0xE12FFF10, ROM + to + 1, 0)
            else:
                code = save + (bl(at + len(save), to, False) if way < .7 else struct.pack('<I', 0xEA000000 | to - at - len(save) - 8 >> 2 & 0xFFFFFF)) + struct.pack('<I', 0xE12FFF1E)
            rom[at:at + len(code)] = code
            at = to
    edge = [size - k for k in range(1, 9)]
    for _ in range(rng.choice((0, 1, 4, 10))):          # words that name code, or nearly
        at = rng.randrange(size) & ~3
        to, thumb = rng.choice(targets)
        value = rng.choice((ROM + to + thumb, ROM + to + thumb, ROM + to + thumb, ROM + to + thumb, ROM + to + rng.randrange(4), ROM + rng.randrange(size), ROM + rng.choice(edge), ROM - 3))
        if value >= ROM and rng.random() < .3 and value - ROM + 4 < size:       # (in the very last bytes, too)
            begin = value - ROM & ~1
            code = b'\x10\xb5' if value & 1 else struct.pack('<I', 0xE92D4010)
            rom[begin:begin + len(code)] = code
        if at + 4 <= size:
            rom[at:at + 4] = struct.pack('<I', value)
    if rng.random() < .8 and size > 64 and not rom[0]:  # the start: calls into some of it
        n = rng.randrange(1, 4)
        for k in range(n):
            to = rng.choice([t for t, thumb in targets if not thumb])
            rom[4 * k:4 * k + 4] = bl(4 * k, to, False)
        rom[4 * n:4 * n + 4] = struct.pack('<I', 0xE12FFF1E)
    missed = [(rng.choice((rng.choice(targets)[0], rng.randrange(size), rng.choice(edge), rng.randrange(3 * size))) + rng.choice((0, 0, 2, 1)), rng.random() < .7)
              for _ in range(rng.choice((0, 0, 1, 5, 30)))]
    halves = [at for at in range(2, size - 1, 2) if rom[at + 1] >> 3 == 31 and rom[at - 1] >> 3 == 30]
    for at in rng.sample(halves, min(len(halves), rng.choice((0, 2, 6)))):      # one half of a call and the other, in any order
        missed += rng.choice(([(at, True)], [(at, True), (at - 2, True)], [(at - 2, True), (at, True)]))
    if rng.random() < .3:                               # calls nobody knows yet, reached from their second half
        for _ in range(8):
            at, to = rng.randrange(1, size // 2) * 2, rng.randrange(size // 2) * 2
            if at + 6 < size:
                rom[at:at + 4] = bl(at, to, True)
                missed += rng.choice(([(at + 2, True)], [(at, True), (at + 2, True)]))
    return rom[:size] if rng.random() < .5 else bytes(rom[:size]), [(max(0, a), t) for a, t in missed]


def some_options(rng):
    most = rng.choice((1, 2, 7, 100, 1500, 1500))
    return {'max_function': most, 'per_file': rng.choice((-1, 0, 1, 50, 300, 6000) if most > 7 and rng.random() < .3 else (300, 1000, 6000)), 'every': rng.random() < .3}


def files_in(folder):
    out = {}
    for name in sorted(os.listdir(folder)):
        with open(os.path.join(folder, name), 'rb') as f:
            out[name] = f.read().replace(b'\r\n', b'\n')
    return out


def both(rom, missed, options, label, name='game'):
    """The files, instructions and groups of both, the same or the test ends"""
    with tempfile.TemporaryDirectory() as a, tempfile.TemporaryDirectory() as b:
        rounds, real = [], gba_recomp.flow.discover

        def counted(image, entries, arch, **k):
            rounds.append(len(image.segments))
            return real(image, entries, arch, **k)
        try:
            with mock.patch.object(gba_recomp.flow, 'discover', counted):
                python = gba_recomp.python_recompile(rom, name, a, missed, **options)
        except (AttributeError, TypeError, KeyError, IndexError) as e:      # (flow.py's own on some programs, test_same_arm.py)
            python = e
        os.environ['RECOMP_BLOOD'] = '1'
        done = blood_gba.recompile(rom, name, b, gba_recomp.HEAD, missed, options['max_function'], options['per_file'], options['every'],
                                   gba_recomp.AROUND, gba_recomp.MOST_ROUNDS, gba_recomp._nothing_yet(rom), None)
        os.environ['RECOMP_BLOOD'] = '0'
        if done is None or isinstance(python, Exception):
            if done is None and isinstance(python, Exception):
                seen('an error on both sides')
                return
            stop(f'{label}: Python {python!r:.300}, Blood {done!r:.300}')
        files, code, groups = python
        if [os.path.basename(f) for f in files] != [os.path.basename(f) for f in done[0]]:
            stop(f'{label}: files {files} and {done[0]}')
        if code.counts() != done[1].counts() or len(code) != len(done[1]) or code.insns != done[1].insns or done[1].counts() != code.counts():
            only = [sorted(hex(x) for x in a.insns[t].keys() - b.insns[t].keys())[:9] for a, b in ((code, done[1]), (done[1], code)) for t in (False, True)]
            stop(f'{label}: instructions {code.counts()} and {done[1].counts()}, only Python (ARM, Thumb), only Blood {only}, {options}')
        if len(groups) != len(done[2]) or groups != done[2] or list(done[2]) != groups:
            stop(f'{label}: groups, {options}')
        x, y = files_in(a), files_in(b)
        for file in sorted(x.keys() | y.keys()):
            p, q = x.get(file, b'').split(b'\n'), y.get(file, b'').split(b'\n')
            if p != q:
                k = next((k for k, (l, m) in enumerate(zip(p, q)) if l != m), min(len(p), len(q)))
                stop(f'{label}: {file}, line {k + 1}, {options}\nPython {p[k:k + 1]}\nBlood  {q[k:k + 1]}')
        seen('ARM instructions', code.counts()[0])
        seen('Thumb instructions', code.counts()[1])
        seen('functions', len(groups))
        seen('files', len(x))
        seen('missed places', len(missed))
        seen(f'searched {min(len(rounds), 6)}{" or more" if len(rounds) > 5 else ""} times')
        seen('parts', max(rounds))


def test_cartridges(rng):
    sys.stderr = open(os.devnull, 'w')      # (the bridge tells of every run)
    for _ in range(o.rounds):
        seed = rng.getrandbits(48)
        own = random.Random(seed)
        around = own.choice((0x400, 0x400, 0x800, 0xC00))
        with mock.patch.multiple(gba_recomp, AROUND=around, MOST_ROUNDS=own.choice((0, 0, 1, 3, 12, 12, 12))):
            rom, missed = cartridge(own, around)
            both(rom, missed, some_options(own), f'cartridge {seed}', own.choice(('game', 'x', 'Game_2')))
    for path in o.rom:
        with open(path, 'rb') as f:
            both(f.read(), [], {'max_function': 1500, 'per_file': 6000, 'every': False}, path)
    sys.stderr = sys.__stderr__
    print(f'cartridges: {o.rounds} made-up ones and {len(o.rom)} others the same')
    print('  ' + ', '.join(f'{k}: {v}' for k, v in sorted(SEEN.items())))


PLAIN = {'max_function': 1500, 'per_file': 6000, 'every': False}


def far_apart():
    """Cartridges of which only certain rounds of find_code find all: (what it is, bytes)"""
    size, around = 0x8000, 0x400
    empty = struct.pack('<I', 0xE12FFF1E) + b'\xff' * (size - 4)
    put = lambda rom, at, code: rom[:at] + code + rom[at + len(code):]
    for back in range(2, 10, 2):                        # a function in the last bytes, named by a word
        for tail in (0, 1, 2, 3):
            rom = empty[:size - 4 + tail]
            at = len(rom) - back & ~1
            yield f'the last {back} bytes and {tail}', put(put(rom, at, b'\x10\xb5\x70\x47'[:len(rom) - at]), 0x4000, struct.pack('<I', ROM + at + 1))
            at &= ~3
            yield f'the last {back} bytes and {tail}, ARM', put(put(rom, at, struct.pack('<2I', 0xE92D4010, 0xE12FFF1E)[:len(rom) - at]), 0x4000, struct.pack('<I', ROM + at))
    thumb = struct.pack('<4I', 0xE59F0000, 0xE12FFF10, ROM + 0x101, 0)              # (ldr r0, [pc]; bx r0: there is Thumb code, too)
    empty = put(put(empty, 0, thumb), 0x100, b'\x70\x47')
    empty = put(empty, 0x300, b'\0\xb5' + bl(0x302, 0x340, True) + b'\0\xbd')      # (nobody names it; it leads to the second chain)
    for first, named in ((0x1000, True), (0x340, False)):   # each calls the next one; the first is named, or only a neighbour of known code
        for plain in (99, 0, 1, 2, 3, 4):                   # (this one doesn't begin as most functions do)
            rom, at, n = empty, first, 0
            if named:
                rom = put(rom, 0x4800, struct.pack('<I', ROM + at + 1))
            while at < size - 0x40:
                to, save = at + 4 * around, b'\x01\x20' if n == plain else b'\0\xb5'
                rom = put(rom, at, save + (bl(at + 2, to, True) if to < size else b'') + b'\0\xbd')
                at, n = to, n + 1
            yield f'a chain, {"named" if named else "a neighbour"}, {plain}', rom


def test_edges(rng):
    sys.stderr = open(os.devnull, 'w')
    traps = struct.pack('<I', 0xE12FFF1E) * 16 + struct.pack('<6I', 0xE3A00001, 0xEE000010, 0xE3A00001, 0xEF050000, 0xE3A00001, 0xE12FFF1E) + struct.pack(
        '<6H', 0x2001, 0xDE05, 0x2001, 0xDF05, 0x2001, 0x4770)       # (what is behind a coprocessor's word is in the same group)
    both(traps, [(0x40, False), (0x58, True)], PLAIN, 'traps')
    for label, rom in far_apart():
        for rounds in (0, 1, 2, 12):
            with mock.patch.multiple(gba_recomp, AROUND=0x400, MOST_ROUNDS=rounds):
                both(rom, [], PLAIN, f'{label}, {rounds} rounds')
    for size in (*range(1, 10), 0xC0):
        for data in (bytes(size), rng.randbytes(size), (struct.pack('<I', 0xE12FFF1E) * 48)[:size]):
            both(data, [(0, True), (size - 1, False), (4, False), (0x7FFFFFFF, True), (0x7FFFFFFC, False)], PLAIN, f'{size} bytes {data[:16].hex()}')
    rom, _ = Maker(7, 30).program(), None
    os.environ['RECOMP_BLOOD'] = '1'
    empty = gba_recomp._nothing_yet(rom)
    call = lambda folder, rom=rom, missed=(), limit=1500, per_file=6000: blood_gba.recompile(
        rom, 'x', folder, gba_recomp.HEAD, missed, limit, per_file, False, gba_recomp.AROUND, gba_recomp.MOST_ROUNDS, empty, None)
    with tempfile.TemporaryDirectory() as d:
        for odd in ({'rom': b''}, {'rom': memoryview(rom)}, {'rom': bytes(blood_gba.MOST + 1)}, {'missed': iter(())}, {'missed': [(-4, False)]}, {'missed': [(1 << 31, True)]},
                    {'missed': [(4, 1)]}, {'limit': 0}, {'limit': -1}, {'limit': 1.5}, {'per_file': None}):
            if call(d, **odd) is not None or os.listdir(d):
                stop(f'answered: {str(odd):.80}')
        files, code, groups = call(d)
        made = {f: os.stat(os.path.join(d, f)).st_mtime_ns for f in os.listdir(d)}
        call(d)
        if made != {f: os.stat(os.path.join(d, f)).st_mtime_ns for f in os.listdir(d)}:
            stop('files that were the same are written again')
        if 'insns' in vars(code) or groups.made is not None:
            stop('the instructions were worked out though nobody asked')
        os.environ['RECOMP_BLOOD'] = '0'
        want = gba_recomp.find_code(rom)
        if len(code) != len(want) or code.groups(9) != want.groups(9) or groups[-1] != want.groups(1500)[-1] or groups[2:5] != want.groups(1500)[2:5]:
            stop('Code and groups of Blood differ in use')
        code.follow([(ROM + 0x60, False)])
        want.follow([(ROM + 0x60, False)])
        if len(code) != len(want) or code.insns != want.insns or code.target(ROM, False) != want.target(ROM, False):
            stop('Code of Blood differs once it is followed further')
        again = gba_recomp.recompile(rom, 'y', d, code=code)        # (find_code's answer may be handed in)
        if again[1] is not code:
            stop('the code handed in was not used')
        os.environ['RECOMP_BLOOD'] = 'check'
        gba_recomp.recompile(rom, 'z', d, [(0x60, False)])
        with mock.patch.object(gba_recomp, 'HEAD', gba_recomp.HEAD), mock.patch.object(gba_recomp, 'python_recompile', lambda *a: (_ for _ in ()).throw(KeyError)):
            try:
                gba_recomp.recompile(rom, 'z', d)
                stop('RECOMP_BLOOD=check did not ask Python')
            except KeyError:
                pass
        real = blood_gba._read
        wrong = lambda data: (lambda c, files, g: (c, [(n, bytes(t).replace(b'ARM_NEXT', b'ARM_NEXD', 1)) for n, t in files], g))(*real(data))
        with mock.patch.object(blood_gba, '_read', wrong):
            try:
                gba_recomp.recompile(rom, 'z', d)
            except SystemExit:
                pass
            else:
                stop('RECOMP_BLOOD=check did not notice a difference')
    os.environ['RECOMP_BLOOD'] = '0'
    sys.stderr = sys.__stderr__
    print('edges: the same')


def test_damaged(rng):
    sys.stderr = open(os.devnull, 'w')
    os.environ['RECOMP_BLOOD'] = '1'
    start, limit = blood_run.start, blood_run.TIME_LIMIT
    blood_run.TIME_LIMIT = 60
    jobs = []
    for seed in range(4):
        own = random.Random(f'{seed} {rng.random()}')
        rom, missed = cartridge(own, 0x400)
        jobs.append(blood_gba._job(rom, 'game', gba_recomp.HEAD, missed, 100, 300, False, 0x400, 12))
    for changed in ({'max_function': 0}, {'around': 0x3FF}, {'around': 1}, {'around': 0x1000001}, {'rounds': 101}):
        parts = {'max_function': 100, 'per_file': 300, 'every': False, 'around': 0x400, 'rounds': 12, **changed}
        most = parts['max_function']
        job = bytearray(blood_gba._job(rom, 'game', gba_recomp.HEAD, missed, **{**parts, 'max_function': most or 1}))
        job[16:20] = most.to_bytes(4, 'little')
        if start('arm-gba', bytes(job)) is not None:
            stop(f'answered: {changed}')
    answered = 0
    for k in range(o.rounds):
        data = rng.choice(jobs)
        started = time.time()
        if k & 1:
            cut = data[:rng.choice((rng.randrange(len(data)), 4 * rng.randrange(len(data) // 4), rng.randrange(min(200, len(data))), len(data) - 1, len(data) - 4))]
            if start('arm-gba', rng.choice((cut, cut, data + bytes(4)))) is not None:
                stop(f'a job made longer, or cut to {len(cut)} of {len(data)} bytes was answered')
        else:
            data = bytearray(data)
            for _ in range(rng.choice((1, 1, 5, 50))):
                at = rng.choice((4 * rng.randrange(len(data) // 4), 4 * rng.randrange(1, 9), 4 * rng.randrange(1, 60)))
                data[at:at + 4] = rng.choice((0, 1, 2, 0x7FFFFFFF, 0xFFFFFFFF, 0x80000000, rng.getrandbits(32), rng.getrandbits(16), 0x100000)).to_bytes(4, 'little')
            answered += start('arm-gba', bytes(data)) is not None
        if time.time() - started > 50:
            stop('a damaged job took too long')
    rom = Maker(3, 10).program()
    with tempfile.TemporaryDirectory() as d:
        right = gba_recomp.recompile(rom, 'x', d)
        want = files_in(d)
    for k in range(o.rounds // 4 + 1):
        cut, change, changed = rng.random(), rng.random() < .4, []

        def damaged(what, data):
            out = start(what, data)
            if what != 'arm-gba':
                return out
            if change:                                          # (one of the numbers it is read by)
                at = rng.choice((0, 4, 8, 12, 16, len(out) - 4 * sum(len(g) + 1 for _, g in right[2]) - 4))
                changed[:] = [at, rng.choice([v for v in (b'\0\0\0\0', b'\xff\xff\xff\xff', b'\xff\xff\xff\x7f', b'\x05\x01\0\0') if v != out[at:at + 4]])]
                return out[:at] + changed[1] + out[at + 4:]
            return out[:rng.choice((1, 4)) * int(len(out) * cut / 4)]
        blood_run.start = damaged
        with tempfile.TemporaryDirectory() as d:
            got = gba_recomp.recompile(rom, 'x', d)
            if files_in(d) != want or got[1].counts() != right[1].counts() or list(got[2]) != list(right[2]) or isinstance(got[1], blood_gba.Code):
                stop(f"a damaged result was believed ({change and changed or cut})")
        blood_run.start = start
    blood_run.TIME_LIMIT = limit
    os.environ['RECOMP_BLOOD'] = '0'
    sys.stderr = sys.__stderr__
    print(f'damaged: {o.rounds} cut or changed jobs refused or answered ({answered}), {o.rounds // 4 + 1} damaged results left to Python')


TESTS = {'cartridges': test_cartridges, 'edges': test_edges, 'damaged': test_damaged}
if __name__ == '__main__':
    for name, test in TESTS.items():
        if not o.only or name in o.only:
            started = time.time()
            try:
                test(random.Random(f'{name} {o.seed}'))
            finally:
                sys.stderr = sys.__stderr__     # (an error in here must be seen)
            print(f'  {name}: {time.time() - started:.0f} s')
