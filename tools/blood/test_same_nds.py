#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""test_same_nds.py - does the Blood program write exactly the Nintendo DS files tools/nds_recomp.py writes?

  python tools/blood/test_same_nds.py <RecompArch folder> <recomparch-lift program> [--rounds 400] [--seed 1] [--only programs]
         [--object FILE.elf[:7]]
  python tools/blood/test_same_nds.py --help

programs: --rounds made-up games of a few pieces each (both processors, overlays at one address, some of them the same code):
instructions of every kind with every condition and addressing mode, jumps of every kind to near and far places, the idioms
and spoiled compiled programs of arm_programs.py, the programs of tools/nds_test/random_program.py; with random options.
borders: what chance meets too seldom: jumps over a border of 16 MB, and two overlays whose functions have the same bytes at
different places.
objects: every --object (a linked ELF file; :7 behind its name: for the ARM7).
whole: the whole of nds_recomp.recompile() on game files with overlays, with RECOMP_BLOOD=check and with files of an earlier run.
damaged: job files cut off and with words changed: refused or answered in time, a cut one never answered; results cut off:
Python does the work. Tiny and empty programs.
Stops at the first difference and prints it.
"""
import argparse
import collections
import contextlib
import io
import os
import random
import re
import struct
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('repo')
ap.add_argument('exe')
ap.add_argument('--rounds', type=int, default=400)
ap.add_argument('--seed', type=int, default=1)
ap.add_argument('--only', action='append', default=[])
ap.add_argument('--object', action='append', default=[], help='a linked ARM ELF file; with :7 behind its name for the ARM7')
o = ap.parse_args()
TOOLS = os.path.join(os.path.abspath(o.repo), 'tools')
sys.path[:0] = [TOOLS, os.path.join(TOOLS, 'nds_test'), HERE]
os.environ['RECOMP_BLOOD_EXE'] = os.path.abspath(o.exe)
os.environ['RECOMP_BLOOD'] = '0'
import arm_programs     # noqa: E402
import blood_nds        # noqa: E402
import blood_run        # noqa: E402
import nds_recomp       # noqa: E402
import nds_rom          # noqa: E402
import random_program   # noqa: E402
from arm import flow, isa  # noqa: E402
from make_programs import crc16, rom  # noqa: E402

SEEN = collections.Counter()
# what the C++ of enough random programs must have had in it: a test that never meets a thing says nothing about it
MUST = ('Near9<true>', 'Near9<false>', 'Near7<true>', 'Near7<false>', 'FillPipeline_9', 'FillPipeline_7', 'NextInstr[0]', 'AddCyclesCDI9', 'AddCycles_CDI_7',
        'ThumbMultiply7', 'Multiply7', 'Data7<true>', 'Data7<false>', 'Data9', 'PU_Map', 'ran--', 'ARM_C = 0;', 'NDS_NEXT_MEM', '| 1u;', '& ~1u;',
        't & (t & 1u ? ~1u : ~3u)) | (t & 1u)', '{ cpu->Cycles', 'arm_clz', 'arm_qadd', 'arm_smulxy', 'arm_smulwy', 'arm_smlalxy', 'const uint32_t hi', 'ARM_R(14) = ')


def stop(why):
    sys.stderr = sys.__stderr__
    print('DIFFERENT:', why, flush=True)
    sys.exit(1)


@contextlib.contextmanager
def blood(how='1'):
    """Quietly: blood_*.py tell of every run"""
    os.environ['RECOMP_BLOOD'] = how
    try:
        with contextlib.redirect_stderr(io.StringIO()) as said:
            yield said
    finally:
        os.environ['RECOMP_BLOOD'] = '0'


def python_files(pieces, name, comments):
    """-> (report, {file: text}, [log lines]) or the error Python stops with"""
    files, said = {}, []
    put, remove = nds_recomp._put, nds_recomp._remove_old
    nds_recomp._put, nds_recomp._remove_old = lambda path, text: files.__setitem__(path, text), lambda folder, report: None
    try:
        report = nds_recomp.python_recompile(pieces, '', name, comments, said.append)
    except (AttributeError, TypeError, KeyError, IndexError, AssertionError) as e:
        return e
    finally:
        nds_recomp._put, nds_recomp._remove_old = put, remove
    return report, files, said


def blood_files(pieces, name, comments):
    with blood() as said:
        return blood_nds.recompile(pieces, nds_recomp.ARCH, name, nds_recomp._prefix(name), comments, nds_recomp.PER_FILE, nds_recomp.HEAD,
                                   nds_recomp._access_macros, None, ''), said.getvalue()


def overlap(piece):
    """Whether two of its segments lie over each other, or one goes on behind the end of all memory"""
    segments = sorted((s for s in piece.segments if s.data), key=lambda s: s.address)
    return any(a.end > b.address for a, b in zip(segments, segments[1:])) or any(s.end > 1 << 32 for s in segments)


def compare(pieces, name, comments, label):
    """Both lifters' files of these pieces, the same or the test ends -> how many instructions"""
    python = python_files(pieces, name, comments)
    result, said = blood_files(pieces, name, comments)
    if isinstance(python, Exception) or result is None:
        if result is None and isinstance(python, Exception):
            SEEN['an error on both sides'] += 1
            return 0
        if result is None and not said and any(a >= 1 << 32 for p in pieces for a, _ in p.entries) | any(overlap(p) for p in pieces):
            SEEN['pieces no job can say'] += 1          # (blood_nds.py leaves them to Python)
            return 0
        stop(f'{label}: Python {python!r:.300}, Blood {result!r:.300} {said}')
    report, files, lines = python
    a = report.functions, report.instructions, report.hard, report.files, lines
    b = result.functions, result.instructions, result.hard, [n for n, _ in result.files], \
        [f'{p.name}: {f} functions, {i} instructions' for p, (f, i) in zip(pieces, result.pieces)]
    for name, text in result.files:
        want = files.get(name, '')
        if text != want:
            x, y = want.split('\n'), text.split('\n')
            k = next((k for k, (p, q) in enumerate(zip(x, y)) if p != q), min(len(x), len(y)))
            stop(f'{label}: {name}, line {k + 1}\n--- Python\n' + '\n'.join(x[max(0, k - 3):k + 2]) + '\n--- Blood\n' + '\n'.join(y[max(0, k - 3):k + 2]))
        for what in MUST:
            SEEN[what] += text.count(what)
        SEEN['functions left to the interpreter in part'] += text.count('\n    goto H_')
    if a != b:
        stop(f'{label}: Python {a}, Blood {b}')
    SEEN['the same function twice'] += sum(f for f, _ in result.pieces) - result.functions
    return result.instructions


# ---------------------------------------------------------------- made-up code

# (value, the bits left to chance): every ARM instruction of both processors, and what belongs to the system
KINDS = [(0x00000000, 0x01FFFFEF), (0x00000010, 0x01FFFF6F), (0x02000000, 0x01FFFFFF), (0x01A00000, 0x001FFFEF),
         (0x00000090, 0x003FFF0F), (0x00800090, 0x007FFF0F), (0x000000B0, 0x01FFFF0F), (0x001000D0, 0x01EFFF2F), (0x04000000, 0x03FFFFFF),
         (0x06000000, 0x01FFFFEF), (0x08000000, 0x01FFFFFF), (0x0A000000, 0x0100000F), (0x012FFF10, 0x0000002F), (0x01000090, 0x0040F00F | 15 << 16),
         (0x010F0000, 0x0040F000), (0x0120F000, 0x004F000F), (0x0320F000, 0x004F0FFF), (0x0F000000, 0x00FFFFFF), (0x0E000010, 0x00FFFFEF),
         (0x0E000000, 0x00FFFFEF), (0x016F0F10, 0x0000F00F), (0x01000050, 0x0060000F | 255 << 12), (0x01000080, 0x006FFF6F), (0x000000D0, 0x01EFFF2F),
         (0x01200070, 0x000FFF0F), (0x0C400000, 0x001FFFFF)]
NEVER = [(0xF550F000, 0x008F0FFF), (0xF750F000, 0x008F0FEF), (0xFA000000, 0x0100000F), (0xFE000000, 0x00FFFFFF)]


def field(rng, w, low, reg):
    return w & ~(15 << low) | reg << low


def arm_word(rng, here, size):
    w = rng.choice(KINDS)
    w = w[0] | rng.getrandbits(32) & w[1] | (rng.randrange(15) if rng.random() < .3 else 14) << 28
    if rng.random() < .04:
        value, free = rng.choice(NEVER)
        w = value | rng.getrandbits(32) & free
    if w >> 25 & 7 == 5:                                # a jump: inside the piece mostly
        to = rng.randrange(-8, size + 8, 4) if rng.random() < .93 else rng.randrange(-1 << 25, 1 << 25, 4)
        return w & 0xFF000000 | (to - here - 8 >> 2) & 0xFFFFFF
    for low in (0, 8, 12, 16):                          # often no register of its own there, as the regular forms want it
        k = rng.random()
        if k < .06:
            w = field(rng, w, low, rng.choice((13, 14, 15)))
        elif w >> low & 15 == 15 and k < .7:
            w = field(rng, w, low, rng.randrange(13))
    return w


def thumb_half(rng, here, size):
    k = rng.random()
    to = rng.randrange(-4, size + 4, 2) if rng.random() < .93 else rng.randrange(-1 << 22, 1 << 22, 2)
    d = to - here - 4
    if k < .10 and -256 <= d < 256:
        return [0xD000 | rng.randrange(14) << 8 | d >> 1 & 255]
    if k < .13 and -2048 <= d < 2048:
        return [0xE000 | d >> 1 & 0x7FF]
    if k < .20:
        second = rng.choice((0xF800, 0xF800, 0xE800))
        return [0xF000 | d >> 12 & 0x7FF, second | d >> 1 & (0x7FE if second == 0xE800 else 0x7FF)]
    if k < .22:                                         # half of a call alone
        return [rng.choice((0xF000, 0xF800, 0xE800)) | rng.getrandbits(11)]
    if k < .25:
        return [rng.choice((0x4700, 0x4780, 0x4687, 0xBD00, 0xDF00)) | rng.randrange(16) << 3 & 0x78]
    if k < .33:
        return [0x4000 | rng.getrandbits(10)]
    return [rng.getrandbits(16)]


def goes_on(insn, rng):
    """Whether the made-up code takes it: a jump that is always taken ends the path, so there are few of them"""
    if insn is None:
        return rng.random() < .003
    if not insn.regular:
        return insn.op in ('COP', 'COP2') and rng.random() < .3 or rng.random() < .01
    return insn.flow is None or isa.conditional(insn) or insn.flow in ('call', 'callx', 'computed-call') or rng.random() < .25


def middles(code, base):
    """Where the second halves of Thumb's calls are"""
    halves = struct.unpack(f'<{len(code) // 2}H', code[:len(code) & ~1])
    return [base + 2 * k + 2 for k, (a, b) in enumerate(zip(halves, halves[1:])) if a >> 11 == 30 and b >> 11 in (29, 31)]


def every_kind(rng, cpu, size, thumb):
    out, arch = bytearray(), nds_recomp.ARCH[cpu]
    while len(out) < size:
        if thumb:
            halves = thumb_half(rng, len(out), size)
            inside = middles(out[-200:], max(0, len(out) - 200)) if rng.random() < .06 else ()
            if inside:                                  # a jump to the second half of a call
                halves = [rng.choice((0xD000, 0xD100, 0xE700)) | (rng.choice(inside) - len(out) - 4 >> 1) & 255]
            insn = isa.decode_at(lambda a: halves[a >> 1] if a >> 1 < len(halves) else None, None, 0, True, arch)
            piece = struct.pack(f'<{len(halves)}H', *halves)
        else:
            w = arm_word(rng, len(out), size)
            insn, piece = isa.decode(w, False, arch), struct.pack('<I', w)
        if goes_on(insn, rng):
            out += piece
    out += struct.pack('<2H', 0x4770, 0x46C0) if thumb else struct.pack('<I', 0xE12FFF1E)
    return bytes(out) if rng.random() < .9 else bytes(out[:size])


def some_piece(rng, compiled, number):
    cpu, thumb = rng.choice((9, 9, 7)), rng.random() < .5
    k = rng.random()
    if k < .55:
        # (0x01FFFF80, 0x02FFFF80: a jump over a border of 16 MB is a far one; the last: over the end of all memory)
        base = rng.choice((0x02000000, 0x02000000, 0x02000000, 0x01FF8000, 0x01FFFF80, 0x02FFFF80, 0x037F8000, 0, 0xFFFFFF00)) + rng.choice((0, 0, 0, 2, 4)) * (1 if thumb else 2)
        data = every_kind(rng, cpu, rng.choice((8, 40, 200, 600)) if base != 0xFFFFFF00 else 0x80, thumb)
        segments, entries = [flow.Segment(base, data, code=True, constant=False)], [(base, thumb)]
        for _ in range(rng.choice((0, 0, 2, 5))):       # (more places in it, the middle of a BL among them)
            entries.append((base + (rng.randrange(len(data)) & ~(1 if thumb else 3)), thumb))
        if thumb and rng.random() < .4:                 # (a function may even begin there)
            entries += [(m, True) for m in rng.sample(middles(data, base), k=min(2, len(middles(data, base))))]
        if rng.random() < .3 and base < 0xF0000000:     # code right behind it, in another segment
            other = rng.random() < .3
            more = every_kind(rng, cpu, rng.choice((4, 80)), thumb ^ other)
            segments.append(flow.Segment(base + len(data) + rng.choice((0, 0, 0, 4)), more, code=True, constant=False))
    elif k < .7:
        base = 0x02000000 if cpu == 9 else 0x02380000
        segments, entries = [flow.Segment(base, random_program.program(rng.getrandbits(20), cpu, rng.choice((5, 40))), code=True, constant=False)], [(base, False)]
    else:
        _, made, entries, _ = arm_programs.program(rng, compiled)
        segments = [flow.Segment(a, d, code=True, constant=rng.random() < .1) for a, d, _, _ in made[0]]
    return nds_recomp.Piece(cpu, segments, entries, f'piece {number}')


def test_programs(rng):
    compiled, done = arm_programs.bases(), 0
    per_file = nds_recomp.PER_FILE
    for _ in range(o.rounds):
        seed = rng.getrandbits(48)
        own = random.Random(seed)
        pieces = []
        for number in range(own.choice((1, 1, 2, 3, 6))):
            if pieces and own.random() < .25:           # an overlay with the same code, or a little of it changed
                like = own.choice(pieces)
                segments = [flow.Segment(s.address, arm_programs.spoil(own, s.data, own.choice((0, 0, 1))), code=True, constant=s.constant) for s in like.segments]
                pieces.append(nds_recomp.Piece(own.choice((like.cpu, like.cpu, 16 - like.cpu)), segments, list(like.entries), f'overlay {number}'))
            else:
                pieces.append(some_piece(own, compiled, number))
        nds_recomp.PER_FILE = own.choice((1, 60, 500, 6000))
        done += compare(pieces, own.choice(('nds_game_code', 'nds_test_code_x')), own.random() < .3, f'program {seed}')
    nds_recomp.PER_FILE = per_file
    print(f'programs: {o.rounds} made-up games, {done} instructions the same')
    print('  ' + ', '.join(f'{k}: {v}' for k, v in sorted(SEEN.items())))
    if o.rounds >= 30:
        never = [what for what in MUST if not SEEN[what]]
        if never:
            stop(f'the programs never had {never}')


def test_borders(rng):
    done = 0
    for cpu in (9, 7):
        for thumb in (False, True):
            size, ahead = (2, 4) if thumb else (4, 8)
            base = 0x03000000 - 16 * size
            for at in range(8, 18):                     # one jump there, on and back, always and with a condition
                for to in range(32):
                    for always in (False, True):
                        d = (to - at) * size - ahead
                        jump = (0xE000 | d >> 1 & 0x7FF if always else 0xD000 | d >> 1 & 255) if thumb else (14 if always else 0) << 28 | 0x0A000000 | d >> 2 & 0xFFFFFF
                        code = [0x46C0 if thumb else 0xE1A00000] * 32 + [0x4770 if thumb else 0xE12FFF1E]
                        code[at] = jump
                        data = b''.join(c.to_bytes(size, 'little') for c in code)
                        piece = nds_recomp.Piece(cpu, [flow.Segment(base, data, code=True, constant=False)], [(base, thumb), (base + to * size, thumb)], 'border')
                        done += compare([piece], 'nds_game_code', False, f'border: ARM{cpu}, Thumb {thumb}, from {at} to {to}')
    # NOP, BEQ over 8 bytes, BX LR: behind the jump in one overlay, where it goes in the other
    start, end = struct.pack('<2I', 0xE1A00000, 0x0A000001), struct.pack('<I', 0xE12FFF1E)
    made = [[(0x02000000, start + end)], [(0x02000000, start), (0x02000010, end)]]
    pieces = [nds_recomp.Piece(9, [flow.Segment(a, d, code=True, constant=False) for a, d in segments], [(0x02000000, False)], 'overlay') for segments in made]
    twins = []
    for p in pieces:
        image, program = nds_recomp.find(p)
        twins += [nds_recomp._Function(f, 9, image, False) for (entry, _), f in program.functions.items() if entry == 0x02000000]
    if len({f.hash() for f in twins}) != 1 or len({str(f.ranges()) for f in twins}) != 2:
        stop('borders: the two overlays are no longer an example of the same bytes at different places')
    done += compare(pieces, 'nds_game_code', False, 'two overlays, the same bytes at different places')
    print(f'borders: {done} instructions the same')


def read_elf(path):
    """-> a Piece, as a DS program is: all of it in one kind of memory"""
    path, _, cpu = path.partition(':')
    with open(path, 'rb') as fp:
        d = fp.read()
    table, = struct.unpack_from('<I', d, 0x20)
    n, = struct.unpack_from('<H', d, 0x30)
    sections = [struct.unpack_from('<10I', d, table + 40 * i) for i in range(n)]
    segments = [flow.Segment(s[3], d[s[4]:s[4] + s[5]], code=True, constant=False) for s in sections if s[1] == 1 and s[2] & 2 and s[5]]
    entry, = struct.unpack_from('<I', d, 24)
    return nds_recomp.Piece(int(cpu or 9), segments, [(entry & ~1, bool(entry & 1))], os.path.basename(path))


def test_objects(rng):
    done = sum(compare([read_elf(path)], 'nds_game_code', False, path) for path in o.object)
    print(f'objects: {done} instructions of {len(o.object)} compiled programs the same')


# ---------------------------------------------------------------- everything around it

def game(rng):
    """A game file with overlays, two of them the same"""
    data = bytearray(rom('mixed', random_program.program(rng.getrandbits(20), 9, 20), random_program.program(rng.getrandbits(20), 7, 20)))
    code = [every_kind(rng, 9, 200, False), every_kind(rng, 9, 120, True)]
    overlays, files = [code[0], code[0], code[1], b''], []
    for text in overlays:
        files.append((len(data), len(data) + len(text)))
        data += text + bytes(-len(text) % 4)
    fat, table = b''.join(struct.pack('<2I', *f) for f in files), b''
    for n, text in enumerate(overlays):
        table += struct.pack('<8I', n, 0x02200000, len(text), 0, 0, 0, n, 0)
    struct.pack_into('<2I', data, 0x48, len(data), len(fat))
    data += fat
    struct.pack_into('<2I', data, 0x50, len(data), len(table))
    data += table
    struct.pack_into('<H', data, 0x15E, crc16(data[:0x15E]))
    return nds_rom.NdsRom(bytes(data))


def tree(folder):
    out = {}
    for n in os.listdir(folder):
        with open(os.path.join(folder, n), 'rb') as fp:
            out[n] = fp.read()
    return out


def test_whole(rng):
    for k in range(max(2, o.rounds // 100)):
        made = game(rng)
        with tempfile.TemporaryDirectory() as folder:
            results = []
            for how in ('0', '1', 'check'):
                out = os.path.join(folder, how)
                os.makedirs(out)
                for old in ('code_777.cpp', 'code_000.cpp', 'mine.txt'):
                    with open(os.path.join(out, old), 'w', encoding='utf-8') as fp:
                        fp.write('of an earlier run')
                lines = []
                with blood(how) as said:
                    report = nds_recomp.recompile(made, out, log=lines.append)
                if (how != '0') != ('blood DS lifter' in said.getvalue()) or how == 'check' and 'all the same' not in said.getvalue():
                    stop(f'whole: RECOMP_BLOOD={how} said {said.getvalue()}')
                results.append((report, tree(out), lines[-5:]))      # (two programs, three overlays; a check says them twice)
            if results[0] != results[1] or results[0] != results[2] or 'code_777.cpp' in results[0][1] or 'mine.txt' not in results[0][1]:
                stop('whole: recompile() gives another result')
            # a check must notice
            start = blood_run.start
            blood_run.start = lambda what, data: (start(what, data) or b'').replace(b'ran++', b'ran+-', 1) if what == 'arm-nds' else start(what, data)
            try:
                with blood('check'):
                    nds_recomp.recompile(made, os.path.join(folder, 'check'))
                stop('whole: RECOMP_BLOOD=check took a wrong file')
            except SystemExit as e:
                if 'differ' not in str(e):
                    raise
            finally:
                blood_run.start = start
    print('whole: recompile() writes the same with, without and beside the program')


def test_damaged(rng):
    for segments in ([], [(0x2000000, b'')], [(0x2000001, b'\x1e')], [(0x2000002, b'\x1e\xff\x2f')], [(0x2000000, b'\x1e\xff\x2f\xe1')], [(0x2000000, b'\x70\x47')],
                     [(0xFFFFFFFC, b'\x00\x00\xa0\xe1')], [(0xFFFFFFFE, b'\xc0\x46')], [(0xFFFFFFFC, b'\x10\x0f\x11\xee')], [(0x2000001, b'\x00\x00\xa0\xe1' * 4)]):
        for cpu in (9, 7):
            for entries in ([], [(0x2000000, False)], [(0x2000001, False)], [(0x2000002, True)], [(0xFFFFFFFC, False)], [(0xFFFFFFFE, True)]):
                compare([nds_recomp.Piece(cpu, [flow.Segment(a, d, code=True, constant=False) for a, d in segments], entries, 'tiny')], 'nds_game_code', True,
                        f'tiny {segments} {entries}')
    compare([], 'nds_game_code', False, 'no pieces')
    jobs, start = [], blood_run.start
    blood_run.start = lambda what, data: (jobs.append((what, data)), start(what, data))[1]
    compiled = arm_programs.bases()
    right = None
    while right is None:                                # (chance also makes pieces that no job can say, or none has an answer for)
        jobs.clear()
        pieces = [some_piece(rng, compiled, n) for n in range(4)]
        right, _ = blood_files(pieces, 'nds_game_code', False)
    blood_run.start = start
    answered, limit, blood_run.TIME_LIMIT = 0, blood_run.TIME_LIMIT, 60
    what, whole = jobs[0]
    with blood():
        for k in range(o.rounds):
            started = time.time()
            if k & 1:
                cut = whole[:rng.choice((rng.randrange(len(whole)), 4 * rng.randrange(len(whole) // 4), len(whole) - 4))]
                if blood_run.start(what, rng.choice((cut, cut, whole + bytes(4)))) is not None:
                    stop(f'a job made longer, or cut to {len(cut)} of {len(whole)} bytes was answered')
            else:
                data = bytearray(whole)
                for _ in range(rng.choice((1, 1, 5, 50))):
                    at = rng.choice((4 * rng.randrange(1, len(data) // 4 - 1), 4 * rng.randrange(1, 40)))
                    data[at:at + 4] = rng.choice((0, 1, 2, 7, 9, 0x7FFFFFFF, 0xFFFFFFFF, 0x80000000, rng.getrandbits(32), rng.getrandbits(16), 0x2000000)).to_bytes(4, 'little')
                answered += blood_run.start(what, bytes(data)) is not None
            if time.time() - started > 50:
                stop('a damaged job took too long')
    blood_run.TIME_LIMIT = limit
    out = {}
    blood_run.start = lambda what, data: out['whole']
    with blood():
        out['whole'] = start(what, whole)
    for _ in range(o.rounds):
        data = out['whole']
        saved = data
        out['whole'] = data[:rng.randrange(len(data))]
        result, _ = blood_files(pieces, 'nds_game_code', False)
        out['whole'] = saved
        if result is not None:
            stop('a result that was cut off was believed')
    blood_run.start = start
    print(f'damaged: {o.rounds} cut jobs and results refused or left to Python, changed jobs refused or answered ({answered})')


TESTS = {'programs': test_programs, 'borders': test_borders, 'objects': test_objects, 'whole': test_whole, 'damaged': test_damaged}
if __name__ == '__main__':
    for name, test in TESTS.items():
        if not o.only or name in o.only:
            started = time.time()
            test(random.Random(f'{name} {o.seed}'))
            print(f'  {name}: {time.time() - started:.0f} s', flush=True)
