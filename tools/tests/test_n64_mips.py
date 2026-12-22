# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for the Nintendo 64's processor: the instruction table (tools/mips/vr4300.py), what each instruction does
(cores/n64/vr4300_ops.h, vr4300_fpu.h), the interpreter, and recompiled code against both.

  python -m unittest discover -s tools/tests      (from the repo root)

Three independent opinions meet here: tests/n64/vectors.txt holds what the emulator ares does with single
instructions; the interpreter decodes by hand-written C; compiled code comes from the Python tables. The programs
are the tests' own (tests/n64/n64_programs.py). The parts that build C are skipped without a compiler.
"""
import os
import random
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.dirname(HERE)
N64 = os.path.join(HERE, 'n64')
CORE = os.path.join(os.path.dirname(TOOLS), 'cores', 'n64')
sys.path[:0] = [HERE, N64, os.path.join(TOOLS, 'n64'), TOOLS]
import n64_asm as asm  # noqa: E402
import n64_flow as mips              # noqa: E402
import n64_programs as programs  # noqa: E402
import n64_recompile as recompile  # noqa: E402
import n64_rom as rom_file                 # noqa: E402
from mips import isa, vr4300            # noqa: E402
from cxx_compiler import find_cxx      # noqa: E402

CXX = find_cxx()
FIELDS = ['pc', 'exc', 'fcr31', 'll', 'epc', 'badva', 'hi', 'lo'] + [f'r{i}' for i in range(32)] + [f'f{i}' for i in range(32)] + ['mem']
MASK = (1 << 64) - 1


def build(folder, sources, code):
    exe = os.path.join(folder, 'runner_code.exe' if code else 'runner.exe')
    args = [*CXX, '-x', 'c', '-std=gnu11', '-O1', '-w', '-I', CORE, '-o', exe] + (['-DHAVE_CODE'] if code else [])
    if os.name == 'nt':
        args.append('-D_CRT_SECURE_NO_WARNINGS')
    subprocess.run(args + [os.path.join(N64, 'runner.c')] + sources, check=True)
    return exe


class Table(unittest.TestCase):
    def test_no_word_is_two_instructions(self):
        self.assertEqual(isa.check_table(vr4300.VR4300), [])

    def test_rows_are_well_formed(self):
        for r in vr4300.ROWS:
            self.assertTrue(r.needs and r.needs <= vr4300.FEATURES, r.name)
        names = [r.name for r in vr4300.VR4300.rows]
        self.assertEqual(len(names), len(set(names)))
        self.assertEqual(len(names), 58 + len(vr4300.ROWS))
        self.assertNotIn('rfe', names)          # the R3000A's

    def test_known_words(self):
        # encodings worked out by hand from the MIPS III manual's field layout
        for word, want in ((0x0085102D, 'daddu $v0, $a0, $a1'), (0x00021138, 'dsll $v0, $v0, 4'), (0xDFBF0010, 'ld $ra, 16($sp)'),
                           (0x54400003, 'bnel $v0, $zero, 0x80001010'), (0x46062200, 'add.s $f8, $f4, $f6'),
                           (0x4624003C, 'c.lt.d $f0, $f4'), (0x4600218D, 'trunc.w.s $f6, $f4'), (0x42000018, 'eret'),
                           (0xBD100000, 'cache 0x10, 0($t0)'), (0x40806000, 'mtc0 $zero, $12'), (0x03E00008, 'jr $ra'),
                           (0x0C080000, 'jal 0x80200000'), (0, 'nop'), (0x45010002, 'bc1t 0x8000100C')):
            self.assertEqual(mips.text(mips.decode(word, 0x80001000)), want)
        for word in (0x70000000, 0xCC000000, 0x46000020, 0x0000000A, 0x00000028):   # MIPS IV / 32 and holes
            self.assertIsNone(mips.decode(word), hex(word))

    def test_every_instruction_has_a_meaning(self):
        ctx = mips._Ctx()
        ctx.leave = 'return;'
        rng = random.Random(1)
        for r in vr4300.VR4300.rows:
            name, i = r.name, mips.decode(r.match | rng.getrandbits(32) & ~r.mask, 0x80001000)
            self.assertEqual(i.op, name)
            if i.flow in (None, 'sync', 'trap'):
                text = vr4300.emit(i, ctx)
                self.assertNotIn('{', text.replace('{ n64_fault', '').replace('return; }', ''), name)
            elif i.flow == 'branch':
                self.assertTrue(vr4300.condition(i))

    def test_nothing_writes_register_zero(self):
        ctx = mips._Ctx()
        ctx.leave = 'return;'
        for r in vr4300.VR4300.rows:
            name, i = r.name, mips.decode(r.match, 0x80001000)      # every register field 0
            if i.flow in (None, 'sync', 'trap') and i.op != 'cache':
                self.assertNotIn('s->r[0]', vr4300.emit(i, ctx), name)


def read_vectors():
    out = []
    with open(os.path.join(N64, 'vectors.txt'), encoding='ascii') as f:
        for line in f:
            if line.startswith('#'):
                continue
            head, regs, fregs, mem, changed = (p.strip() for p in line.split('|'))
            word, status, fcr31, hi, lo = (int(x, 16) for x in head.split())

            def pairs(t, key=int):
                return {key(k): int(v, 16) for k, v in (p.split('=') for p in t.split())}
            out.append((word, status, fcr31, hi, lo, pairs(regs), pairs(fregs), [int(x, 16) for x in mem.split()], pairs(changed, str)))
    return out


@unittest.skipUnless(CXX, 'no C compiler')
class AgainstAres(unittest.TestCase):
    """Every instruction on random operands, special numbers and unaligned addresses included."""

    @classmethod
    def setUpClass(cls):
        cls.vectors = read_vectors()
        lines = []
        for word, status, fcr31, hi, lo, regs, fregs, mem, _ in cls.vectors:
            numbers = [regs.get(i, 0) for i in range(32)] + [fregs.get(i, 0) for i in range(32)]
            lines.append(f'{status:x} {fcr31:x} 80001000 {hi:x} {lo:x} ' + ' '.join(f'{n:x}' for n in numbers)
                         + f' 5 1000 {word:x} ' + ' '.join(f'{0x4000 + 4 * i:x} {w:x}' for i, w in enumerate(mem)))
        cls.input = '\n'.join(lines) + '\n'
        cls.tmp = tempfile.TemporaryDirectory()

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def check(self, exe, how):
        out = subprocess.run([exe, 'cases', how], input=self.input, capture_output=True, text=True, check=True).stdout.splitlines()
        self.assertEqual(len(out), len(self.vectors))
        for vector, line in zip(self.vectors, out):
            word, _, fcr31, hi, lo, regs, fregs, _, changed = vector
            got = dict(zip(FIELDS, (int(x, 16) for x in line.split())))
            before = dict.fromkeys(FIELDS, 0)
            before.update(pc=None, fcr31=fcr31, hi=hi, lo=lo, mem=None)
            before.update({f'r{k}': v for k, v in regs.items()})
            before.update({f'f{k}': v for k, v in fregs.items()})
            for name in FIELDS:
                want = changed.get(name, before[name])
                if want is None:
                    continue          # memory unchanged: seen below through the stores, which do name it
                self.assertEqual(f'{got[name]:x}', f'{want:x}', f'{mips.decode(word, 0x80001000) or hex(word)}: {name}; {vector}')

    def test_interpreter(self):
        self.check(build(self.tmp.name, [], False), 'interp')

    def test_compiled(self):
        out = ['#include "vr4300_ops.h"', '#include "vr4300_fpu.h"', '#include "code_table.h"']
        for n, v in enumerate(self.vectors):
            code = mips.Code(v[0].to_bytes(4, 'big') + bytes(4), 0x80001000)
            if mips.decode(v[0]) is None:
                out.append(f'static void c{n}(N64Cpu* s) {{ s->need_interp = 1; }}')     # reserved: never compiled
            else:
                f = mips.Function(0x80001000, 'test')
                f.insns = {0x80001000} if code.insn(0x80001000).flow in (None, 'trap') else {0x80001000, 0x80001004}
                out.append(mips.emit_function(code, f, f'c{n}'))
            out.append(f'static const N64Entry e{n}[] = {{ {{ 0x80001000u, 0, c{n} }} }};')
        out.append('static const N64Piece pieces[] = {')
        out += [f'{{ 0x80001000u, 8, 0, e{n}, 0, 1 }},' for n in range(len(self.vectors))]
        out.append(f'}};\nconst N64GameCode n64_game_code = {{ sizeof(N64Cpu), {len(self.vectors)}, 0, pieces }};')
        src = os.path.join(self.tmp.name, 'cases.c')
        with open(src, 'w', encoding='ascii') as f:
            f.write('\n'.join(out))
        self.check(build(self.tmp.name, [src], True), 'compiled')


def random_program(seed):
    """A program of random instructions that surely ends: branches only go forward, one counted loop around it."""
    rng = random.Random(seed)
    regs = [f'${i}' for i in list(range(2, 26))]
    out = ['start:', 'la $29, 0x80100000', 'addiu $30, zero, 5']
    for r in range(2, 26):
        out += [f'lui ${r}, 0x{rng.getrandbits(16):x}', f'ori ${r}, ${r}, 0x{rng.getrandbits(16):x}']
    for r in range(0, 32):
        out += [f'mtc1 ${rng.randint(2, 25)}, $f{r}', f'cvt.d.w $f{r}, $f{r}'] if r % 2 else [f'mtc1 ${rng.randint(2, 25)}, $f{r}', f'cvt.s.w $f{r}, $f{r}']
    out.append('loop:')
    pool = [r for r in vr4300.VR4300.rows if r.flow is None and r.form not in ('none', 'cache', 'jr', 's,imm')
            and r.cop != 0 and r.name not in ('ctc1', 'tge', 'tgeu', 'tlt', 'tltu', 'teq', 'tne')]

    def plain():
        row = rng.choice(pool)
        name, form = row.name, row.form
        a, b, c = (rng.choice(regs) for _ in range(3))
        x, y, z = (f'$f{rng.randint(0, 31)}' for _ in range(3))
        # (accesses are aligned, but for a few)
        step = 1 if row.mem is None or name[1:] in ('wl', 'wr', 'dl', 'dr') else row.mem[0]
        off = rng.randrange(0, 256, step) - (0 if rng.random() < .97 else 1)
        at = f'{off}($29)'
        return name + ' ' + {'d,s,t': f'{a}, {b}, {c}', 'd,t,sa': f'{a}, {b}, {rng.randint(0, 31)}', 'd,t,s': f'{a}, {b}, {c}',
                             't,s,imm': f'{a}, {b}, {rng.randint(-32768, 32767)}', 't,s,uimm': f'{a}, {b}, {rng.randint(0, 65535)}',
                             't,uimm': f'{a}, {rng.randint(0, 65535)}', 'load': f'{a}, {at}', 'loadpart': f'{a}, {at}',
                             'store': f'{a}, {at}', 'store,flag': f'{a}, {at}', 'fload': f'{x}, {at}', 'fstore': f'{x}, {at}',
                             's,t': f'{a}, {b}', 'd': a, 's': a, 'mtc1': f'{a}, {y}',
                             'mfc1': f'{a}, $f{31 if name == "cfc1" else rng.randint(0, 31)}',
                             'fd,fs,ft': f'{x}, {y}, {z}', 'fd,fs': f'{x}, {y}', 'fs,ft': f'{x}, {y}'}[form]
    for block in range(30):
        out.append(f'b{block}:')
        out += [plain() for _ in range(rng.randint(1, 8))]
        to = f'b{rng.randint(block + 1, min(block + 4, 30))}'
        kind = rng.random()
        a, b = rng.choice(regs), rng.choice(regs)
        if kind < .35:
            out.append(rng.choice(('beq', 'bne', 'beql', 'bnel')) + f' {a}, {b}, {to}')
        elif kind < .7:
            out.append(rng.choice(('blez', 'bgtz', 'blezl', 'bgtzl', 'bltz', 'bgez', 'bltzl', 'bgezl', 'bltzal', 'bgezal', 'bltzall', 'bgezall')) + f' {a}, {to}')
        elif kind < .9:
            out.append(rng.choice(('bc1f', 'bc1t', 'bc1fl', 'bc1tl')) + f' {to}')
        else:
            out.append(f'j {to}')
        out.append(plain())
    out += ['b30:', 'addiu $30, $30, -1', 'bne $30, zero, loop', 'nop', 'la $27, 0xBFFFFFF0', 'sw zero, 0($27)', 'end:', 'b end', 'nop']
    # exceptions: go on after the instruction, or after the branch when it was in its delay slot
    handler = '''mfc0 $26, 13
        mfc0 $27, 14
        bgez $26, 0x{0:X}
        addiu $27, $27, 4
        addiu $27, $27, 4
        mtc0 $27, 14
        eret'''
    code, _ = asm.assemble('\n'.join(out), programs.ENTRY)
    vector, _ = asm.assemble(handler.format(0x80000180 + 5 * 4), 0x80000180)
    # the handler has to be in memory at 80000180: the program copies it there first
    copy = '\n'.join(f'li $26, 0x{int.from_bytes(vector[i:i + 4], "big"):x}\nlui $27, 0x8000\nsw $26, 0x{0x180 + i:x}($27)' for i in range(0, len(vector), 4))
    code, _ = asm.assemble(copy + '\n' + '\n'.join(out), programs.ENTRY)
    return asm.cartridge([(0x1000, code)], programs.ENTRY)


@unittest.skipUnless(CXX, 'no C compiler')
class Programs(unittest.TestCase):
    """Whole programs: compiled code and the interpreter must leave the same registers and memory, whatever the
    length of the time slices."""

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.interp = build(cls.tmp.name, [], False)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_it(self, exe, how, game, slice_, limit=2000000):
        out = subprocess.run([exe, how, game, f'{programs.ENTRY:X}', str(slice_), str(limit)], capture_output=True, text=True, check=True).stdout.splitlines()
        counts = out[1].split()
        return dict(zip(FIELDS, (int(x, 16) for x in out[0].split()))), dict(zip(counts[::2], map(int, counts[1::2])))

    def both(self, data, name, slices=(1, 13, 100000)):
        folder = os.path.join(self.tmp.name, name)
        os.makedirs(folder)
        game = os.path.join(folder, 'game.z64')
        with open(game, 'wb') as f:
            f.write(data)
        pieces, files, unplaced = recompile.recompile(rom_file.Rom(data), os.path.join(folder, 'gen'))
        exe = build(folder, [os.path.join(folder, 'gen', n) for n in files], True)
        want, counts = self.run_it(self.interp, 'interp', game, 100000)
        self.assertEqual(counts['ended'], 1, name)
        for s in slices:
            got, c = self.run_it(exe, 'compiled', game, s)
            self.assertEqual(c['ended'], 1)
            self.assertEqual({k: v for k, v in got.items() if want[k] != v}, {}, f'{name}, slices of {s}')
            self.assertEqual(c['cycles'], counts['cycles'], f'{name}, slices of {s}')
        return want, c, pieces, unplaced

    def test_main_program(self):
        data, labels = programs.main_program()
        state, counts, pieces, unplaced = self.both(data, 'main', (1, 2, 7, 100, 100000))
        # worked out by hand from the program's text
        self.assertEqual(state['r22'], 4)                       # exceptions taken
        self.assertEqual(state['r21'], 0x20080830)              # system call, missing page twice, overflow
        self.assertEqual(state['r16'], 0x379)                   # the program before and after it changed itself, twice
        self.assertEqual(state['r20'], 0)                       # the line the branch jumped over
        self.assertEqual([hex(p.start) for p in pieces], ['0x80001000', '0x80200000', '0x80200000'])
        self.assertEqual(unplaced, [])
        self.assertGreater(counts['compiled'], counts['interpreted'] * 9)

    def test_random_programs(self):
        for seed in range(4):
            with self.subTest(seed=seed):
                _, counts, _, _ = self.both(random_program(seed), f'random{seed}')
                self.assertGreater(counts['compiled'], 0)


if __name__ == '__main__':
    unittest.main()
