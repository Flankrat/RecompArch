#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The C writer for the VR4300 (requirement 9): the same code translated to C, interpreted in C, and run by the plain
model in Python, which was compared with ares. All registers and the whole memory have to be the same. Needs clang or
gcc on a 64-bit little-endian computer; skipped without.

  python test_n64_emit.py [--help] [unittest's options]
  N64_TESTS = the test package's folder (default: n64-tests beside this file; without it what needs it is skipped)
  N64_CC = the compiler (default: clang, or else gcc)
  N64_STEPS = how far each cartridge is compared with the model (default 40000; 0: to its end, some minutes)
"""
import ctypes
import json
import os
import random
import shutil
import subprocess
import sys
import tempfile
import unittest
from ctypes import CFUNCTYPE, POINTER, Structure, c_int, c_int64, c_uint32, c_uint64, c_void_p

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.dirname(HERE), HERE]
from mips import flow, isa, n64_emit, vr4300, vr4300_model as model    # noqa: E402
from mips.n64_code import Cartridge                    # noqa: E402
from mips.n64_finder import N64Program                 # noqa: E402
import test_vr4300                                     # noqa: E402
from words import *                                    # noqa: E402,F403

DATA = TESTS
RUNTIME = os.path.join(HERE, '..', '..', 'runtime', 'n64')
CC = os.environ.get('N64_CC') or shutil.which('clang') or shutil.which('gcc')
NM = next((x for x in ('llvm-nm', *(f'llvm-nm-{n}' for n in range(30, 13, -1))) if shutil.which(x)), None)
STEPS = int(os.environ.get('N64_STEPS', '40000')) or 1 << 60


class Cpu(Structure):
    pass


READ = CFUNCTYPE(c_int, POINTER(Cpu), c_uint32, c_int, POINTER(c_uint64))
WRITE = CFUNCTYPE(c_int, POINTER(Cpu), c_uint32, c_int, c_uint64)
TOLD = CFUNCTYPE(None, POINTER(Cpu), c_uint32)
Cpu._fields_ = [('r', c_uint64 * 32), ('f', c_uint64 * 32), ('hi', c_uint64), ('lo', c_uint64), ('pc', c_uint64),
                ('branch', c_uint64), ('cop0', c_uint64 * 32), ('tlb', c_uint64 * 4 * 32), ('budget', c_int64), ('held', c_int64), ('ran', c_int64), ('asked', c_int64),
                ('x_bad', c_uint64), ('x_code', c_uint32), ('x_cop', c_uint32), ('x_vector', c_uint32), ('x_has_bad', c_uint32),
                ('fcr31', c_uint32), ('ll', c_uint32), ('in_branch', c_uint32), ('raised', c_uint32), ('last', c_uint32), ('stop', c_uint32), ('ahead', c_uint32),
                ('code_changed', c_uint32), ('interpreted', c_uint64), ('ram', c_void_p), ('ram_size', c_uint64), ('io_read', READ), ('io_write', WRITE),
                ('cop0_read', TOLD), ('cop0_write', TOLD), ('user', c_void_p)]
DRIVER = '''#include "vr4300_run.h"
extern const N64Piece* const n64_pieces[]; extern const int n64_piece_count;
int64_t test_run(N64Cpu* c, int64_t n) { return n64_run(c, n64_pieces, n64_piece_count, n); }
int64_t test_steps(N64Cpu* c, int64_t n) { int64_t k = 0; for (; k < n && !c->user; k++) { n64_interrupt(c); n64_step(c); } return k; }
/* translated code once, whole blocks only, or one interpreted instruction */
int64_t test_blocks(N64Cpu* c, int64_t n) {
    N64Code code;
    if (c->code_changed) { for (int k = 0; k < n64_piece_count; k++) memset(n64_pieces[k]->state, 0, n64_pieces[k]->function_count); c->code_changed = 0; }
    n64_interrupt(c);
    code = c->in_branch || n64_mode(c) ? 0 : n64_find(c, n64_pieces, n64_piece_count);
    if (!code) { n64_step(c); c->interpreted++; return 1; }
    c->budget = n; code(c);
    return c->budget < 0 ? n + c->budget + 1 : n - c->budget; }
void test_halt(N64Cpu* c) { n64_stop(c); }
int64_t test_now(N64Cpu* c) { return n64_now(c); }
int64_t test_run_interpreted(N64Cpu* c, int64_t n) { return n64_run(c, 0, 0, n); }
int64_t test_size(void) { return sizeof(N64Cpu); }
int test_found(N64Cpu* c) { c->code_changed = 0; for (int k = 0; k < n64_piece_count; k++) memset(n64_pieces[k]->state, 0, n64_pieces[k]->function_count);
    return n64_find(c, n64_pieces, n64_piece_count) != 0; }
'''
_folder = None
_interpreters = {}              # options -> the compiled interpreter and driver, the same for all programs


def compiler(folder, *arguments):
    done = subprocess.run([CC, *arguments], cwd=folder, capture_output=True, text=True)
    if done.returncode:
        raise AssertionError(done.stderr[-3000:])


def build(programs, *options):
    """The programs, [(name, prog)], and the interpreter as a loaded library."""
    global _folder
    _folder = _folder or tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
    out = tempfile.mkdtemp(dir=_folder.name)
    code = [text for name, prog in programs for text in n64_emit.write(prog, name).values()]
    pic = [] if os.name == 'nt' else ['-fPIC']
    if options not in _interpreters:
        made = tempfile.mkdtemp(dir=_folder.name)
        with open(os.path.join(made, 'interp.c'), 'w', encoding='utf-8') as f:
            f.write(n64_emit.interpreter() + DRIVER)
        compiler(made, '-O1', '-w', '-c', *pic, '-I', RUNTIME, *options, '-o', 'interp.o', 'interp.c')
        _interpreters[options] = os.path.join(made, 'interp.o')
    files = {'code.c': '\n'.join(code) or n64_emit.HEAD}
    files['pieces.c'] = n64_emit.HEAD + ''.join(f'extern const N64Piece n64_piece_{n};\n' for n, _ in programs) \
        + 'const N64Piece* const n64_pieces[] = { ' + ''.join(f'&n64_piece_{n}, ' for n, _ in programs) \
        + f'0 }};\nconst int n64_piece_count = {len(programs)};\n'
    for name, text in files.items():
        with open(os.path.join(out, name), 'w', encoding='utf-8') as f:
            f.write(text)
    if os.name == 'nt':                     # (a DLL shows only the names it is told to)
        names = ['test_run', 'test_steps', 'test_blocks', 'test_size', 'test_found', 'test_halt', 'test_now', 'test_run_interpreted', 'n64_step']
        names += [f'n64_{name}_{f.start:08X}' for name, prog in programs for f in prog.functions]
        with open(os.path.join(out, 'all.def'), 'w') as f:
            f.write('EXPORTS\n' + '\n'.join(names) + '\n')
        pic = ['-Wl,/DEF:all.def']
    compiler(out, '-O1', '-w', '-shared', *pic, '-I', RUNTIME, *options, '-o', 'all.so', *files, _interpreters[options])
    lib = ctypes.CDLL(os.path.join(out, 'all.so'))
    for f in (lib.test_run, lib.test_steps, lib.test_blocks, lib.test_run_interpreted):
        f.argtypes, f.restype = [POINTER(Cpu), c_int64], c_int64
    lib.test_found.argtypes = lib.test_halt.argtypes = [POINTER(Cpu)]
    lib.test_halt.restype = None
    lib.test_now.argtypes, lib.test_now.restype = [POINTER(Cpu)], c_int64
    assert lib.test_size() == ctypes.sizeof(Cpu)
    return lib


class Device(model.Memory):
    """The memory, and bytes at another physical address that can only be read."""

    def __init__(self, memory, at, rom):
        self.base, self.data, self.at, self.rom = memory.base, memory.data, at, rom

    def read(self, addr, size):
        n = (addr & 0xFFFFFFFF if addr >> 32 == 1 else addr & 0x1FFFFFFF) - self.at
        return int.from_bytes(self.rom[n:n + size], 'big') if 0 <= n <= len(self.rom) - size else super().read(addr, size)


class Native:
    """A processor in C with the same contents as a model, its Device included. A store to BFFFFFF0 ends the run (n64_stop,
    called `stops` times). halt(processor): called whenever the device is read."""

    def __init__(self, m, image=b'', lib=None, stops=1, halt=lambda c: None):
        self.cpu = c = Cpu()
        self.ram = (ctypes.c_uint8 * len(m.memory.data)).from_buffer_copy(m.memory.data)
        c.ram, c.ram_size = ctypes.addressof(self.ram), len(self.ram)
        c.code_changed = 1
        for a, b in ((c.r, m.r), (c.f, m.f), (c.cop0, m.cop0)):
            a[:] = b
        for a, b in zip(c.tlb, m.tlb):
            a[:] = b
        c.hi, c.lo, c.pc, c.fcr31, c.ll = m.hi, m.lo, m.pc, m.fcr31, m.ll

        rom, first = getattr(m.memory, 'rom', b''), getattr(m.memory, 'at', 0)

        def read(cpu, at, size, v):
            if 0 <= at - first <= len(rom) - size:
                v[0] = int.from_bytes(rom[at - first:][:size], 'big')
                halt(cpu)
                return 1
            if not 0x10000000 <= at <= 0x10000000 + len(image) - size:
                return 0
            v[0] = int.from_bytes(image[at - 0x10000000:][:size], 'big')
            return 1

        def write(cpu, at, size, v):
            if at != 0x1FFFFFF0 or not image:
                return 0
            cpu[0].user = (cpu[0].user or 0) + 1        # ("the program ends")
            for _ in range(stops):
                lib.test_halt(cpu)
            return 1
        self.io = c.io_read, c.io_write = READ(read), WRITE(write)

    def difference(self, m, memory=True):
        c = self.cpu
        out = [f'{name}{n}: {a:x}, model {b:x}' for name, x, y in (('r', c.r, m.r), ('f', c.f, m.f), ('cop0 ', c.cop0, m.cop0))
               for n, (a, b) in enumerate(zip(x, y)) if a != b]
        out += [f'tlb {n}' for n, (a, b) in enumerate(zip(c.tlb, m.tlb)) if list(a) != list(b)]
        out += [f'{k}: {getattr(c, k):x}, model {getattr(m, k):x}' for k in ('hi', 'lo', 'pc', 'fcr31', 'll') if getattr(c, k) != getattr(m, k)]
        if c.in_branch != (m.branch is not None) or m.branch is not None and c.branch != m.branch:
            out.append('delay slot')
        if memory and bytes(self.ram) != m.memory.data:
            out.append('memory')
        return out


def by_hand(words, base, name=None):
    """One function of all these words, whatever a finder would think of them."""
    p = N64Program(vr4300.VR4300, [flow.Piece(base, data(words))], [base])
    p.tables = {}
    f, todo = flow.Function(base), [base]
    while todo:
        a = todo.pop()
        if a in f.blocks or not p.is_code_address(a):
            continue
        b = p._block(a)
        if not b.insns:
            continue                # (a word that is no instruction, a branch in a delay slot: the interpreter's)
        f.blocks[a] = b
        todo += [b.end] + ([b.target] if b.target is not None else [])
    order = sorted(f.blocks)
    for a, following in zip(order, order[1:]):
        if following < f.blocks[a].end:
            f.blocks[a] = p._block(a, {following})
    p.functions = [f]
    return p


def registers(r, addresses):
    """Interesting numbers in all registers but 0."""
    out = [0]
    for n in range(1, 32):
        kind = r.randrange(6)
        v = (r.getrandbits(64), r.randrange(64), model.wide(r.getrandbits(32)), model.M64 - r.randrange(9),
             r.choice([1 << 31, 1 << 63, (1 << 31) - 1, (1 << 63) - 1, 0xFFFFFFFF]), 0)[kind]
        out.append(model.wide(r.choice(addresses) + r.randrange(0, 512) * r.choice([1, 4, 8, 8])) if n >= 16 else v)
    return out


def floats(r):
    single = [0, 0x80000000, 0x3F800000, 0xBF800000, 0x7F800000, 0xFF800000, 0x7F7FFFFF, 0x00800000, 1, 0x7FC00000, 0x7F800001,
              0x4F000000, 0xCF000000, 0x3F000000, 0x40200000, 0x4B7FFFFF]
    double = [0, 1 << 63, 0x3FF0000000000000, 0x7FF0000000000000, 0xFFF0000000000000, 0x7FEFFFFFFFFFFFFF, 0x0010000000000000, 1,
              0x7FF8000000000000, 0x7FF0000000000001, 0x41DFFFFFFFC00000, 0xC1E0000000000000, 0x4340000000000000, 0x3FE0000000000000]
    def one():
        k = r.randrange(8)
        if k < 2:
            return r.choice(single)
        if k < 4:
            return r.choice(double)
        if k == 4:
            return r.getrandbits(64)
        if k == 5:
            return r.getrandbits(1) << 31 | r.randrange(100, 156) << 23 | r.getrandbits(23)
        if k == 6:
            return r.getrandbits(1) << 63 | r.randrange(1000, 1050) << 52 | r.getrandbits(52)
        return r.randrange(-1000, 1000) & model.M64
    return [one() for _ in range(32)]


@unittest.skipUnless(CC and sys.byteorder == 'little' and sys.maxsize > 1 << 32, 'needs a C compiler')
class SideBySide(unittest.TestCase):
    """What the tests below have in common: the same program in the model, translated and interpreted."""
    HANDLER = [0x401A7000, 0x277B0001, 0x275A0004, 0x409A7000, ERET]     # counts in k1, goes on after the instruction

    def machine(self, parts, status=0x34000000, start=0x80002000):
        """A model with {address: words}, and the handler at both vectors."""
        ram = bytearray(0x20000)
        for at, words in {0x80000000: self.HANDLER, 0x80000180: self.HANDLER, **parts}.items():
            ram[at & 0x1FFFFFFF:(at & 0x1FFFFFFF) + 4 * len(words)] = data(words)
        m = model.Model(model.Memory(0x80000000, ram), status)
        m.pc = model.wide(start)
        return m

    def together(self, lib, m, steps, chunks, before=lambda *all_: None):
        """Runs model, translated and interpreted code for `steps` instructions, in pieces of one of `chunks`; before(three
        processors' cop0) comes before each piece. n64_run has to do exactly what it is asked for."""
        r = random.Random(steps)
        x, y = Native(m), Native(m)
        while m.steps < steps:
            before(m.cop0, x.cpu.cop0, y.cpu.cop0)
            k, at = r.choice(chunks), m.pc
            self.assertEqual(lib.test_run(x.cpu, k), k)
            lib.test_steps(y.cpu, k)
            for _ in range(k):
                m.interrupt()
                m.step()
            for z, way in ((x, 'translated'), (y, 'interpreted')):
                self.assertEqual(z.difference(m), [], f'{way}, {k} instructions from {at:x}, step {m.steps}')
        self.assertEqual((x.cpu.raised, x.cpu.last), (y.cpu.raised, y.cpu.last))
        return x


class Emit(SideBySide):
    def test_every_instruction_has_its_c(self):
        lib = build([])
        self.assertTrue(lib)

    @needs(DATA)
    def test_what_ares_measured(self):
        given = test_vr4300.lines('ares-instructions.txt')
        words, programs = {}, []
        for line in given:
            w = int(line.split()[0], 16)
            i = isa.decode(w, vr4300.VR4300)
            if i is not None and w not in words:
                words[w] = len(programs)
                programs.append((f'w{w:08X}', by_hand([w, 0] if i.has_slot else [w], 0x80001000)))
        lib = build(programs, '-DN64_NO_TLB')
        wrong, compiled = [], 0
        for line in given:
            head, gpr, fpr, memory, after = (p.strip() for p in line.split('|'))
            word, status, fcr31, hi, lo = (int(v, 16) for v in head.split())
            want = {k: int(v, 16) for k, v in (p.split('=') for p in after.split())}
            for way in ('interpreted', 'compiled'):
                ram = bytearray(0x10000)
                ram[0x1000:0x1004] = word.to_bytes(4, 'big')
                ram[0x4000:0x4010] = b''.join(int(w, 16).to_bytes(4, 'big') for w in memory.split())
                m = model.Model(model.Memory(0x80000000, ram), status)
                m.fcr31, m.hi, m.lo = fcr31, hi, lo
                for regs, some in ((m.r, gpr), (m.f, fpr)):
                    for n, v in test_vr4300.pairs(some).items():
                        regs[n] = v
                x = Native(m)
                c = x.cpu
                if way == 'interpreted':
                    lib.test_steps(c, 1)
                    if c.in_branch:
                        lib.test_steps(c, 1)
                elif word in words:
                    c.budget = 100
                    getattr(lib, f'n64_w{word:08X}_80001000')(ctypes.byref(c))
                    compiled += 1
                else:
                    continue
                got = {'pc': c.pc}
                if c.raised:
                    got['exc'] = 0x100000 + (c.last & 0xFF) + 0x100 * (c.last >> 8 & 0xFF) + 0x10000 * (c.last >> 16)
                got.update({f'r{n}': v for n, v in enumerate(c.r) if v != m.r[n]})
                got.update({f'f{n}': v for n, v in enumerate(c.f) if v != m.f[n]})
                for k, v, old in (('hi', c.hi, hi), ('lo', c.lo, lo), ('fcr31', c.fcr31, fcr31), ('ll', c.ll, 0),
                                  ('epc', c.cop0[14], 0), ('badva', c.cop0[8], 0)):
                    if v != old:
                        got[k] = v
                now = bytes(x.ram)
                if now != ram:
                    h = 0xCBF29CE484222325
                    for n in range(0, len(now), 4):
                        h = (h ^ int.from_bytes(now[n:n + 4], 'big')) * 0x100000001B3 & model.M64
                    got['mem'] = h
                if got != want:
                    wrong.append(f'{way}: {line}\n    got ' + ' '.join(f'{k}={v:x}' for k, v in got.items()))
        self.assertGreater(compiled, 1150)
        self.assertEqual(wrong, [], f'{len(wrong)}\n' + '\n'.join(wrong[:10]))

    def random_words(self, r, count):
        """Any instruction of the table, with memory mostly where there is some, and branches a little ahead."""
        rows = [x for x in vr4300.VR4300.rows if x.name not in ('eret', 'jr', 'jalr', 'j', 'jal')]
        out = []
        while len(out) < count:
            row = r.choice(rows)
            w = row.match | r.getrandbits(32) & ~row.mask
            if row.mem or row.name == 'cache':
                w = w & ~(31 << 21 | 0xFFFF) | r.randrange(16, 24) << 21 | (r.randrange(-64, 64) * row_step(row) & 0xFFFF)
            elif row.name in ('mtc0', 'dmtc0') and w >> 11 & 31 in (12, 13):
                continue
            if row.flow == 'branch':
                w = w & 0xFFFF0000 | r.randrange(1, 6)
            i = isa.decode(w, vr4300.VR4300)
            if i.writes | i.delayed and (i.writes | i.delayed) >> 16 & 0xFF and r.random() < .95:
                continue                    # (these hold addresses)
            out.append(w)
        return out

    def test_random_programs(self):
        r = random.Random(20261222)
        handler = [0x401A7000, 0x275A0004, 0x409A7000, ERET]         # on after the instruction that raised it
        programs, contents = [], []
        for n in range(40):
            words = self.random_words(r, 120)
            programs.append((f'p{n}', by_hand(words, 0x80002000 + 0x400 * n)))
            contents.append(words)
        lib = build(programs)
        steps = 0
        for n, words in enumerate(contents):
            for again in range(6):
                ram = bytearray(r.randbytes(0x20000))
                ram[0x180:0x190] = ram[0:0x10] = data(handler)
                at = 0x2000 + 0x400 * n
                ram[at:at + 4 * len(words) + 32] = data(words + [0] * 8)
                m = model.Model(model.Memory(0x80000000, ram), 0x30000000 | r.getrandbits(1) << 26)
                m.memory.write = lambda a, size, v, m=m, at=at: at + 0x80000000 - 8 < a < at + 0x80000200 or \
                    model.Memory.write(m.memory, a, size, v)
                m.r, m.f = registers(r, [0x80010000, 0x80018000]), floats(r)
                m.fcr31 = r.choice([0, 0x01000000]) | r.randrange(4) | (r.getrandbits(5) << 7 if r.random() < .2 else 0)
                m.pc = model.wide(0x80000000 + at)
                del m.memory.write
                x, y = Native(m), Native(m)
                end = model.wide(0x80000000 + at + 4 * len(words))
                trail = []
                for _ in range(400):
                    trail.append(m.pc)
                    k = lib.test_blocks(x.cpu, 300)
                    for _ in range(k):
                        m.step()
                    lib.test_steps(y.cpu, k)
                    steps += k
                    for z, way in ((x, 'compiled'), (y, 'interpreted')):
                        self.assertEqual(z.difference(m), [], f'{way}, program {n}.{again}, after {trail[-1]:x}, now {m.pc:x}')
                    if m.pc == end or not k:
                        break
        self.assertGreater(steps, 20000)

    # ---- programs written for one purpose each, side by side with the model ----
    def test_few_instructions_at_a_time(self):
        words = [addiu(V0, V0, n) for n in range(40)] + [beq(0, 0, -41), addiu(V1, V1, 1)]
        lib = build([('a', by_hand(words, 0x80002000))])
        for chunks in ([1], [5], [41], [1, 7, 42, 43, 100]):
            x = self.together(lib, self.machine({0x80002000: words}), 500, chunks)
        self.assertLess(x.cpu.interpreted, 400)
        x = self.together(lib, self.machine({0x80002000: words}), 42 * 50, [42 * 10])
        self.assertEqual(x.cpu.interpreted, 0)

    def test_stop(self):
        # a store that ends the run: the number that comes back is what was run, translated or not
        words = [addiu(V0, V0, 1), sw(0, 0, S0), addiu(V0, V0, 1), beq(0, 0, 1), addiu(V0, V0, 1), NOP, addiu(V0, V0, 1), beq(0, 0, -8), addiu(V0, V0, 1)]
        lib = build([('a', by_hand(words, 0x80002000))])

        def ends(at, chunk):
            """How far it has to get from the at-th word: to the end of the block with the store (blocks of 5 and 4), or,
            where single instructions are interpreted, to right behind the store."""
            n = 0
            while n < chunk:
                size = {0: 5, 5: 4}.get(at, 1)
                size = size if size <= chunk - n else 1
                n, stopped, at = n + size, at <= 1 < at + size, (at + size) % 9
                if stopped:
                    break
            return n
        for stops in (1, 2, 5):
            for chunk in (1, 2, 3, 6, 100, 100000):
                x = self.stopped(lib, words, chunk, stops, lambda pc, k: self.assertEqual(k, ends((pc & 0xFFF) // 4, chunk), (chunk, stops)))
                self.assertGreater(x, 0, chunk)

    def stopped(self, lib, words, chunk, stops, check, rounds=8):
        """Runs words, whose stores to the device end the run, `rounds` times; check(where it was, the answer) each time.
        The model goes as far as the answer says and has to be at the same place. How many stores the device saw."""
        m = self.machine({0x80002000: words})
        m.r[16] = model.wide(0xBFFFFFF0)
        x, m.memory.write, seen = Native(m, b'x', lib, stops), lambda *_: None, 0
        for _ in range(rounds):
            pc = m.pc
            k = lib.test_run(x.cpu, chunk)
            seen, x.cpu.user = seen + (x.cpu.user or 0), None
            for _ in range(min(k, 5000)):
                m.step()
            self.assertEqual(x.difference(m), [], (chunk, k))
            check(pc, k)
        return seen

    def test_several_stops_in_one_block(self):
        # three stores to the device in one block. Then what gives instructions back that were counted and not run: the slot
        # of a likely branch that isn't taken (behind it a long block, or one of a single instruction), an exception
        store, more = [addiu(V0, V0, 1), sw(0, 0, S0)] * 3, [addiu(V0, V0, 1)] * 3
        for name, words, blocks in (
                ('plain', store + [beq(0, 0, -7), addiu(V0, V0, 1)], (8,)),
                ('likely', store + [bnel(0, 0, 9), addiu(V0, V0, 1)] + more + [beq(0, 0, -12), addiu(V0, V0, 1)], (7, 12)),
                ('likely, short', store + [bnel(0, 0, 9), addiu(V0, V0, 1), bnel(0, 0, 9), NOP, beq(0, 0, -11), NOP], (7, 10)),
                ('exception', store + [lw(V0, 1, S0)] + more + [beq(0, 0, -11), addiu(V0, V0, 1)], (7, 17))):
            lib = build([('a', by_hand(words, 0x80002000))])
            for chunk in (100, 100000, 200000000):
                seen = self.stopped(lib, words, chunk, 1, lambda pc, k: self.assertIn(k, blocks, (name, chunk)))
                self.assertEqual(seen, 24, name)

    def test_interrupt_from_a_device_before_a_long_block(self):
        # the store in the first block's last place asks for it; the next block is longer than what is left
        words = [addiu(V0, V0, 1), beq(0, 0, 1), sw(0, 0, S0), NOP] + [addiu(V1, V1, 1)] * 30 + [beq(0, 0, -35), NOP]
        handler = [0x40806800, addiu(A0, A0, 1), ERET]
        lib = build([('a', by_hand(words, 0x80002000)), ('h', by_hand(handler, 0x80000180))])
        for k in range(1, 30):
            m = self.machine({0x80002000: words, 0x80000180: handler}, 0x34000101)
            m.r[16] = model.wide(0xBFFFFFF0)
            x = Native(m)

            def ask(cpu, at, size, v):
                cpu[0].cop0[13] |= 0x100
                return 1
            x.cpu.io_write = x.ask = WRITE(ask)
            m.memory.write = lambda *_: m.cop0.__setitem__(13, m.cop0[13] | 0x100)
            self.assertEqual(lib.test_run(x.cpu, k), k)
            for _ in range(k):
                m.interrupt()
                m.step()
            self.assertEqual(x.difference(m), [], k)
            self.assertEqual(x.cpu.raised, k > 3, k)

    def test_interrupts(self):
        # allows and forbids them, asks for one itself, with a branch and its slot in between
        words = [addiu(V0, V0, 1), 0x40886000, addiu(V1, V1, 1), 0x40896000, addiu(V1, V1, 2), 0x40886000, 0x408A6800,
                 addiu(V1, V1, 4), bne(V0, 0, 1), addiu(A0, A0, 1), addiu(A0, A0, 2), beq(0, 0, -12), addiu(A1, A1, 1)]
        handler = [0x277B0001, addiu(V1, V1, 8), addiu(V1, V1, 16), 0x40806800, addiu(V1, V1, 32), ERET]
        lib = build([('a', by_hand(words, 0x80002000)), ('h', by_hand(handler, 0x80000180))])
        r = random.Random(3)

        def ask(*all_):
            if r.random() < .5:
                for cop0 in all_:
                    cop0[13] |= 0x100
        for chunks in ([1], [2, 3], [1, 9, 17, 40]):
            m = self.machine({0x80002000: words, 0x80000180: handler})
            m.r[8], m.r[9], m.r[10] = 0x34000301, 0x34000300, 0x200
            x = self.together(lib, m, 4000, chunks, ask)
            self.assertGreater(x.cpu.raised, 200)
            self.assertEqual(x.cpu.last, 0)
        self.assertLess(x.cpu.interpreted, 3000)

    def test_interrupts_that_must_wait(self):
        # a request whose mask bit in Status (IM) is 0 waits, and so does every request while ERL (or EXL) is set; an interrupt
        # has no address, so BadVAddr keeps what it held. Last, the same requests with their mask bit set are taken.
        words = [addiu(V0, V0, 1), addiu(V1, V1, 1), bne(V0, 0, 1), addiu(A0, A0, 1), beq(0, 0, -5), addiu(A1, A1, 1)]
        handler = [0x277B0001, 0x40806800, ERET]          # counts in k1, takes the program's own requests back
        lib = build([('a', by_hand(words, 0x80002000)), ('h', by_hand(handler, 0x80000180))])
        marker = model.wide(0x80BAD000)
        waiting = ((0x34000201, 0x100), (0x3400FE01, 0x100), (0x34007F01, 0x8000), (0x3400FB01, 0x400),
                   (0x3400FF05, 0x8500), (0x3400FF07, 0x8500), (0x34000103, 0x100))
        for status, cause in waiting:
            for chunks in ([1], [7], [2, 50]):
                m = self.machine({0x80002000: words, 0x80000180: handler}, status)
                m.cop0[CAUSE], m.cop0[BAD] = cause, marker
                x = self.together(lib, m, 300, chunks)
                self.assertEqual((x.cpu.raised, m.r[27], m.cop0[BAD]), (0, 0, marker), (hex(status), hex(cause), chunks))
                # (whole pieces until 300 are done, so a few more; the first of a turn's six counts)
                self.assertTrue(300 <= m.steps < 350)
                self.assertEqual(m.r[2], (m.steps + 5) // 6)
        r = random.Random(19)

        def ask(*all_):
            if r.random() < .3:
                for cop0 in all_:
                    cop0[CAUSE] |= 0x100
        for status in (0x34000101, 0x3400FF01):
            for chunks in ([1], [7], [2, 50]):
                m = self.machine({0x80002000: words, 0x80000180: handler}, status)
                m.cop0[BAD] = marker
                x = self.together(lib, m, 3000, chunks, ask)     # (one chance before each piece: over 100 pieces, three in ten ask)
                self.assertGreater(x.cpu.raised, 20, (hex(status), chunks))
                self.assertEqual(m.cop0[BAD], marker)

    def test_eret(self):
        words = [addiu(V0, V0, 1), ERET, addiu(V0, V0, 2), addiu(V0, V0, 4), addiu(V0, V0, 8)]
        lib = build([('a', by_hand(words, 0x80002000)), ('b', by_hand(words[2:], 0x80002008))])
        for low in (0, 2, 4, 6):
            for chunk in (1, 2, 3):
                m = self.machine({0x80002000: words}, 0x34000000 | low)
                m.cop0[14], m.cop0[30], m.ll = model.wide(0x80002008), model.wide(0x8000200C), 1
                self.together(lib, m, 3, [chunk])

    def test_code_that_changes(self):
        # its own next instruction: an ADDIU written over another, then CACHE
        words = [sw(T0, 24, S0), 0xBE000000 | 16, NOP, 0xBE100000 | 24, addiu(V0, V0, 1), addiu(V0, V0, 1), addiu(V0, V0, 1),
                 sw(T1, 24, S0), 0xBE100000 | 24, NOP, beq(0, 0, -11), NOP]
        lib = build([('a', by_hand(words, 0x80002000))])
        for chunks in ([1], [500], [3, 50, 13]):
            m = self.machine({0x80002000: words})
            m.r[16], m.r[8], m.r[9] = model.wide(0x80002000), addiu(V0, V0, 100), words[6]
            x = self.together(lib, m, 1500, chunks)
            self.assertGreater(m.r[2], 100 * 100)
            self.assertEqual(x.cpu.raised, 0)

    def test_mapped_code_that_changes(self):
        # two pieces at 00400000, exchanged through the TLB; the first also exchanges itself while it runs
        one = [addiu(V0, V0, 1), addiu(V1, V1, 1), 0x40891000, 0x42000002, addiu(V0, V0, 3), RETURN, addiu(V0, V0, 5)]
        two = [addiu(V0, V0, 1000), addiu(V1, V1, 7), 0x40881000, NOP, addiu(V0, V0, 3000), RETURN, addiu(V0, V0, 5000)]
        main = [0x40881000, 0x42000002, 0x0200F809, NOP, 0x40891000, 0x42000002, 0x0200F809, addiu(A0, A0, 1), beq(0, 0, -9), NOP]
        lib = build([('m', by_hand(main, 0x80002000)), ('a', by_hand(one, 0x00400000)), ('b', by_hand(two, 0x00400000))])
        for chunks in ([1], [700], [2, 30, 11]):
            m = self.machine({0x80002000: main, 0x80004000: one, 0x80006000: two})
            m.r[8], m.r[9], m.r[16] = 4 << 6 | 7, 6 << 6 | 7, 0x00400000
            m.cop0[3], m.cop0[10] = 1, 0x00400000
            x = self.together(lib, m, 2100, chunks)
            self.assertGreater(m.r[2], 1000 * 100)
            self.assertEqual(x.cpu.raised, 0)
            if chunks == [700]:             # (only the first piece's last instructions, which run without its first ones)
                self.assertLess(x.cpu.interpreted, 700)

    def test_mapped_code_of_two_programs(self):
        # the same address in two address spaces (ASID 5 and 6), changed by MTC0 and by TLBR
        one = [addiu(V0, V0, 1), RETURN, addiu(V0, V0, 5)]
        two = [addiu(V0, V0, 1000), RETURN, addiu(V0, V0, 5000)]
        main = [0x40885000, 0x0200F809, NOP, 0x40895000, 0x0200F809, NOP, 0x42000001, 0x0200F809, NOP, beq(0, 0, -10), NOP]
        lib = build([('m', by_hand(main, 0x80002000)), ('a', by_hand(one, 0x00400000)), ('b', by_hand(two, 0x00400000))])
        for chunks in ([1], [400], [3, 17]):
            m = self.machine({0x80002000: main, 0x80004000: one, 0x80006000: two})
            m.r[8], m.r[9], m.r[16] = 0x00400005, 0x00400006, 0x00400000
            m.tlb[0], m.tlb[1] = [0, 0x00400005, 4 << 6 | 6, 0], [0, 0x00400006, 6 << 6 | 6, 0]
            x = self.together(lib, m, 1200, chunks)
            self.assertEqual(x.cpu.raised, 0)
        self.assertGreater(m.r[2], 6000 * 50)

    def test_mapped_data(self):
        words = [lw(V0, 4, S0), sw(V0, 8, S0), lw(V1, 4, S1), sw(V1, 8, S1), addiu(S0, S0, 0x1000), addiu(S1, S1, 0x1004), beq(0, 0, -7), NOP]
        lib = build([('a', by_hand(words, 0x80002000))])
        m = self.machine({0x80002000: words})
        for n, bits in enumerate((7, 3, 1, 6, 2, 0, 7, 3)):         # G, V, D in all ways; two ASIDs
            m.tlb[n] = [0, 0x00400000 + 0x2000 * n | (n >> 1 & 1) + 5, (n + 4) << 6 | bits, (n + 8) << 6 | bits ^ 4]
        m.cop0[10] = 5
        m.r[16], m.r[17] = 0x00400000, 0x00408000
        self.together(lib, m, 120, [1, 8, 20])
        self.assertEqual({model.MOD, model.TLBL, model.TLBS} - self.codes(words, m), set())

    def codes(self, words, m):
        """The exceptions the program raises in the model from the same start."""
        out, again = set(), self.machine({0x80002000: words})
        again.tlb, again.cop0[10], again.r[16], again.r[17] = [e[:] for e in m.tlb], 5, 0x00400000, 0x00408000
        for _ in range(120):
            again.step()
            if again.raised:
                out.add(again.raised[0])
        return out

    def test_user_mode(self):
        words = [0x0083102D, 0xDE020000, 0x44220000, lw(V0, 0, S1), sw(V0, 0, S1), lw(V0, 0, S0), sw(V0, 4, S0), 0x40026000,
                 0x40226000, 0x40A24000, 0x46000025, 0x46200008, 0x46000009, 0x4620000A, 0x4600000B, 0x46A00020, 0x46A00021, beq(0, 0, -18), 0x0083102D]
        lib = build([('a', by_hand(words, 0x00400000)), ('h', by_hand(self.HANDLER, 0x80000180))])
        for status in (0x24000010, 0x24000030, 0x24000008, 0x24000048, 0x24000018, 0x24000000, 0x34000010, 0x34000030, 0x34000008, 0x34000048):
            m = self.machine({0x80004000: words}, status, 0x00400000)
            m.pc = 0x00400000
            m.tlb[0] = [0, 0x00400000, 4 << 6 | 7, 5 << 6 | 7]
            m.r[16], m.r[17] = 0x00401000, model.wide(0x80008000)
            x = self.together(lib, m, 300, [1, 7, 30])
            self.assertEqual(x.cpu.raised == 0, status == 0x24000000, hex(status))

    def test_any_instruction_in_a_delay_slot(self):
        branches = {'jr': RETURN, 'beq': beq(0, 0, 3), 'bne': bne(0, 0, 3), 'beql': beql(0, 0, 3), 'bnel': bnel(0, 0, 3), 'jal': jal(0x80008000),
                    'jalr': 0x0060F809, 'bgezal': 0x04110003, 'bc1t': 0x45010003, 'bc1tl': 0x45030003}
        slots = {'eret': ERET, 'break': 0x0000000D, 'syscall': 0x0000000C, 'mtc0': 0x40886000, 'mfc0': 0x40026000, 'tlbwi': 0x42000002, 'cache': 0xBE100000,
                 'lw': lw(V0, 1, S0), 'sw': sw(V0, 0, S0), 'fp': 0x46000004, 'cop2': 0x48820000, 'jr': RETURN, 'beq': beq(0, 0, 3), 'sd': 0xFFFFFFFF, 'none': 0xEFEFEFEF}
        programs, contents = [], []
        for b, branch in branches.items():
            for s, slot in slots.items():
                words = [addiu(V0, V0, 1), addiu(V1, V1, 1), branch, slot, addiu(V0, V0, 2), addiu(V0, V0, 4), addiu(V0, V0, 8), NOP]
                # (each at an address of its own: one that is translated only up to the branch would fit for others too)
                programs.append((f'{b}_{s}', by_hand(words, 0x80002000 + 0x20 * len(programs))))
                contents.append(words)
        lib = build(programs)               # (that it compiles is half of the test)
        for status in (0x34000000, 0x14000000):
            for n, ((name, _), words) in enumerate(zip(programs, contents)):
                at = 0x80002000 + 0x20 * n
                for chunk in (1, 4, 5, 6):
                    m = self.machine({at: words, 0x80008000: [addiu(V0, V0, 16)] * 8}, status, at)
                    m.cop0[14], m.r[31], m.r[3], m.r[16], m.r[8] = (model.wide(v) for v in (at + 0x10, 0x80008000, 0x80008000, 0x80005000, 0x34000000))
                    try:
                        x = self.together(lib, m, 5, [chunk])
                        if chunk > 4:       # (one run: at least the two before the branch are translated)
                            self.assertLessEqual(x.cpu.interpreted, chunk - 2)
                    except AssertionError as x:
                        raise AssertionError(f'{name}: {x}') from None

    @needs(DATA)
    def test_whatever_the_finder_takes_for_code(self):
        # words changed at random, many into ERET, branches and jumps: what is written always compiles
        r = random.Random(7)
        with open(os.path.join(DATA, 'mips2-Os.z64'), 'rb') as f:
            image = bytearray(f.read())
        for n in range(900):
            at = r.choice((0x1000, 0x40000, 0x60000, 0x80000)) + 4 * r.randrange(0x800)
            old = int.from_bytes(image[at:at + 4], 'big')
            new = r.choice((ERET, RETURN, beq(0, 0, r.randrange(-20, 20)), 0x0000000D, 0x0000000C, old ^ 1 << r.randrange(32), 0x40886000))
            image[at:at + 4] = new.to_bytes(4, 'big')
        files = [text for p in Cartridge(image).find().pieces for text in n64_emit.write(p.program, f'x{p.offset:x}').values()]
        with tempfile.TemporaryDirectory() as out:
            with open(os.path.join(out, 'code.c'), 'w', encoding='utf-8') as f:
                f.write('\n'.join(files))
            done = subprocess.run([CC, '-w', '-fsyntax-only', '-Werror=implicit-function-declaration', '-I', RUNTIME, 'code.c'], cwd=out,
                                  capture_output=True, text=True)
        self.assertEqual((done.returncode, done.stderr[-2000:]), (0, ''))

    def test_a_jump_table_stays_in_its_function(self):
        # a loop around a switch: one entry into the function is enough for all of it
        at = 0x80002000
        table = at + 0x100
        words = [andi(T0, V0, 3), sltiu(AT, T0, 4), beq(AT, 0, 14), sll(T0, T0, 2), lui(AT, high(table)), addu(AT, AT, T0), lw(T0, table & 0xFFFF, AT),
                 jr(T0), NOP, beq(0, 0, 7), addiu(V1, V1, 1), beq(0, 0, 5), addiu(V1, V1, 10), beq(0, 0, 3), addiu(V1, V1, 100), addiu(V1, V1, 1000), NOP,
                 bne(A0, V0, -18), addiu(V0, V0, 1), RETURN, NOP]
        words += [NOP] * (0x40 - len(words)) + [at + 4 * n for n in (9, 11, 13, 15)]
        prog = N64Program(vr4300.VR4300, [flow.Piece(at, data(words))], [at]).find()
        self.assertEqual([len(t.targets) for t in prog.tables.values()], [4])
        lib = build([('a', prog)])
        m = self.machine({at: words})
        m.r[4] = 1 << 30
        x = Native(m)
        k = lib.test_blocks(x.cpu, 2000)
        self.assertGreater(k, 1950)
        for _ in range(k):
            m.step()
        self.assertEqual((x.difference(m), x.cpu.interpreted), ([], 0))

    @unittest.skipUnless(shutil.which('clang') and NM, 'needs clang and llvm-nm')
    def test_windows_needs_no_library(self):
        # clang's own helpers (__udivti3 and the like) are missing there
        with tempfile.TemporaryDirectory() as out:
            with open(os.path.join(out, 'string.h'), 'w') as f:
                f.write('typedef __SIZE_TYPE__ size_t; void* memcpy(void*, const void*, size_t); void* memset(void*, int, size_t);\n')
            words = [w for w in map(lambda i: i[0], self.one_of_each())]
            with open(os.path.join(out, 'all.c'), 'w', encoding='utf-8') as f:
                f.write(n64_emit.interpreter() + DRIVER + '\n'.join(n64_emit.write(by_hand(words, 0x80002000), 'a').values()))
            for target in ('x86_64-pc-windows-msvc', 'aarch64-linux-android'):
                for level in ('-O0', '-O2'):
                    subprocess.run(['clang', '--target=' + target, level, '-w', '-ffreestanding', '-I', '.', '-I', RUNTIME, '-c', 'all.c', '-o', 'all.o'],
                                   cwd=out, check=True)
                    names = subprocess.run([NM, '-u', 'all.o'], cwd=out, check=True, capture_output=True, text=True).stdout.split()
                    self.assertEqual(set(names) - {'U', 'memcpy', 'memset', '_fltused', 'n64_pieces', 'n64_piece_count'}, set(), (target, level))

    def one_of_each(self):
        return [(row.match | 0x00430000 & ~row.mask, row) for row in vr4300.VR4300.rows if row.flow is None or row.flow in ('', 'next')]

    def compare(self, lib, m, image, limit, chunk=997):
        """Compiled and model side by side; returns the native processor."""
        x = Native(m, image, lib)
        while not m.memory.done and m.steps < limit:
            k = lib.test_run(x.cpu, chunk)
            self.assertGreater(k, 0)
            if x.cpu.user:                  # (it ended in there: the model goes there by itself)
                while not m.memory.done:
                    m.step()
                break
            for _ in range(k):
                m.step()
            self.assertEqual(x.difference(m), [], f'after {m.steps} steps')
        return x

    @needs(DATA)
    def test_cartridges(self):
        same = '00000000 00000bc3 00000000 00000bb8 00000000 8ed16544 8e7fd2a0 f6e849da '
        for name, last in (('mips2-O2', 'e999a904'), ('mips2-Os', 'e999a904'), ('mips3-O2', 'a06a7689')):
            with self.subTest(name):
                with open(os.path.join(DATA, name + '.z64'), 'rb') as f:
                    image = f.read()
                with open(os.path.join(DATA, name + '.expected.json'), encoding='utf-8') as f:
                    result = int(json.load(f)['result_at'], 16) & 0x1FFFFFFF
                lib = build([(f'x{p.offset:x}', p.program) for p in Cartridge(image).find().pieces])
                self.compare(lib, model.boot(image), image, STEPS)
                # to the end: compiled and interpreted
                x, y = Native(model.boot(image), image, lib), Native(model.boot(image), image, lib)
                total = 0
                while not x.cpu.user:
                    k = lib.test_run(x.cpu, 1000003)
                    total += k
                    self.assertTrue(0 < k and total < 1 << 28)
                self.assertLess(x.cpu.interpreted, total / 1000)        # nearly everything was translated
                lib.test_steps(y.cpu, 1 << 28)
                for z in (x, y):
                    self.assertEqual(' '.join(bytes(z.ram)[result + 4 * n:][:4].hex() for n in range(9)), same + last)
                self.assertEqual(bytes(x.ram), bytes(y.ram))
                self.assertEqual((x.cpu.raised, y.cpu.raised), (0, 0))


class Timer:
    """The part of a console that keeps time: Count goes up by one every two instructions, Random down by one with each,
    and Cause bit 15 is set when Count reaches Compare. now(): instructions done; stop(): leave n64_run."""

    def __init__(self, cop0, now, stop=lambda: None):
        self.cop0, self.now, self.stop = cop0, now, stop
        self.base, self.since, self.told = 0, 0, []
        self.set()

    def count(self):
        return self.base + (self.now() - self.since) // 2 & model.M32

    def set(self):
        """When it rings, as a number of instructions."""
        now = self.now()
        ticks = (self.cop0[11] - self.base - (now - self.since) // 2 - 1 & model.M32) + 1
        self.at = self.since + 2 * ((now - self.since) // 2 + ticks)

    def read(self, n):
        self.told.append(('read', n, self.now()))
        self.cop0[n] = model.wide(self.count()) if n == 9 else 31 - self.now() % (32 - self.cop0[6] % 32)

    def write(self, n):
        self.told.append(('written', n, self.cop0[n], self.now()))
        if n == 9:
            self.base, self.since = self.cop0[9] & model.M32, self.now()
        if n in (9, 11):
            self.set()
            self.stop()

    def ring(self):
        """After each run of instructions."""
        if self.now() == self.at:
            self.cop0[13] |= 0x8000
            self.set()


def mtc0(rt, rd): return 0x40800000 | rt << 16 | rd << 11
def mfc0(rt, rd): return 0x40000000 | rt << 16 | rd << 11
def dmtc0(rt, rd): return 0x40A00000 | rt << 16 | rd << 11


TLBR, TLBWI, TLBWR, TLBP, SYSCALL = 0x42000001, 0x42000002, 0x42000006, 0x42000008, 0x0000000C
AGAIN = [beq(0, 0, -1), NOP]                    # stay here
INDEX, LO0, LO1, CONTEXT, MASK, WIRED, BAD, COUNT, HI, COMPARE, STATUS, CAUSE, EPC, XCONTEXT = 0, 2, 3, 4, 5, 6, 8, 9, 10, 11, 12, 13, 14, 20
KX, SX, UX = 0x80, 0x40, 0x20                    # Status: 64-bit addresses in kernel, supervisor and user mode


class System(SideBySide):
    """The system part (chapters 5 and 6), one program for each question, and time from outside."""

    def answer(self, words, n, set_up, status=0x34000000):
        """n instructions of a program that ends in AGAIN, all of them translated, then one at a time; the model."""
        lib = build([('a', by_hand(words, 0x80002000))])
        for chunk in (n, 1):
            m = self.machine({0x80002000: words}, status)
            set_up(m)
            x = self.together(lib, m, n, [chunk])
            if chunk == n:
                self.assertEqual((x.cpu.interpreted, x.cpu.raised), (0, 0))
        return m

    def test_probe_looks_at_the_address_space(self):
        def tlb(m):
            m.tlb[3], m.tlb[9] = [0, 0x00400005, 0x106, 0x146], [0, 0x00400006, 0x106, 0x146]
            m.tlb[12], m.tlb[20] = [0, 0x00600005, 0x107, 0x147], [0x1E000, 0x00800007, 0x106, 0x146]
        for hi, want in ((0x00400005, 3), (0x00400006, 9), (0x00400007, 1 << 31), (0x00600009, 12), (0x00402005, 1 << 31),
                         (0x0081E007, 20), (0x00820007, 1 << 31), (0x0081E005, 1 << 31)):
            m = self.answer([mtc0(T0, HI), TLBP, mfc0(V0, INDEX), *AGAIN], 5, lambda m: (tlb(m), m.r.__setitem__(8, hi)))
            self.assertEqual(m.cop0[INDEX], want, hex(hi))

    def test_halves_of_larger_pages(self):
        # pages of 64 and of 16 KiB: the bit that tells the two pages of an entry apart isn't bit 12
        words = [lw(V0, 0x5000, S0), lw(V1, 0, S1), sw(V0, 4, S1), sw(V1, 0x5004, S0), lw(A0, 0, 18), lw(A1, 0x1000, 18), *AGAIN]

        def set_up(m):
            m.tlb[0], m.tlb[1] = [0x1E000, 0x00400000, 7, 0x10 << 6 | 7], [0x6000, 0x00600000, 0x18 << 6 | 7, 0x1C << 6 | 7]
            m.r[16], m.r[17], m.r[18] = 0x00400000, 0x00412000, 0x00604000
            for at, v in ((0x5000, 0x11), (0x12000, 0x22), (0x1C000, 0x33), (0x1D000, 0x44)):
                m.memory.data[at:at + 4] = v.to_bytes(4, 'big')
        m = self.answer(words, 8, set_up)
        self.assertEqual((m.r[2:6], m.memory.data[0x12007], m.memory.data[0x5007]), ([0x11, 0x22, 0x33, 0x44], 0x11, 0x22))

    def test_code_in_a_larger_page(self):
        words = [addiu(V0, V0, 1), beq(0, 0, -2), NOP]
        lib = build([('a', by_hand(words, 0x00412000))])
        m = self.machine({0x80012000: words}, start=0)
        m.tlb[0], m.pc = [0x1E000, 0x00400000, 7, 0x10 << 6 | 7], 0x00412000
        x = self.together(lib, m, 300, [30])
        self.assertEqual((m.r[2], x.cpu.interpreted, x.cpu.raised), (100, 0, 0))

    def test_random_and_index_write_different_entries(self):
        def set_up(m):
            m.cop0[INDEX], m.cop0[1], m.cop0[LO0], m.cop0[LO1], m.cop0[HI] = 3, 17, 0x107, 0x146, 0x00400005
        for word, there, other in ((TLBWR, 17, 3), (TLBWI, 3, 17)):
            m = self.answer([word, *AGAIN], 3, set_up)
            self.assertEqual((m.tlb[there], m.tlb[other]), ([0, 0x00400005, 0x106, 0x146], [0] * 4))

    def test_what_can_be_written_to_cause(self):
        for move in (mtc0, dmtc0):
            for old, new, want in ((0x1000AC7C, 0xFFFFFFFFFFFFFFFF, 0x1000AF7C), (0x9000FF00, 0, 0x9000FC00), (0, 0x100, 0x100)):
                m = self.answer([move(T0, CAUSE), mfc0(V0, CAUSE), *AGAIN], 4,
                                lambda m: (m.cop0.__setitem__(CAUSE, old), m.r.__setitem__(8, new)))
                self.assertEqual(m.cop0[CAUSE], want, (hex(old), hex(new)))

    def test_where_exceptions_go(self):
        # four handlers, each with a counter of its own; one of them may be reached already "inside a handler" (EXL)
        def handler(counter):
            return [addiu(counter, counter, 1), mfc0(26, EPC), addiu(26, 26, 4), mtc0(26, EPC), ERET]
        places = {0x80000000: T0, 0x80000180: T1, 0xBFC00200: 10, 0xBFC00380: 11}
        rom = bytearray(0x400)
        for at, counter in places.items():
            if at >> 28 == 11:
                rom[at & 0x3FF:(at & 0x3FF) + 20] = data(handler(counter))
        self.assertEqual(rom[0x200:0x204], data([addiu(10, 10, 1)]))
        kinds = {'syscall': [SYSCALL], 'in a slot': [beq(0, 0, 1), SYSCALL], 'overflow': [0x00632020], 'miss': [lw(V0, 0, S0)],
                 'miss, store': [sw(V0, 0, S0)], 'not valid': [lw(V0, 0, S1)], 'not writable': [sw(V0, 0, 18)]}
        programs = [(f'h{at:x}', by_hand(handler(counter), at)) for at, counter in places.items()]
        texts = {}
        for n, (name, words) in enumerate(kinds.items()):
            texts[name] = 0x80002000 + 0x200 * n, [addiu(V1, V1, 1), *words, addiu(V1, V1, 2), *AGAIN]
            programs.append((f'k{n}', by_hand(texts[name][1], texts[name][0])))
            programs.append((f'l{n}', by_hand([addiu(V1, V1, 4), *AGAIN], texts[name][0] + 0x100)))
        lib = build(programs)
        for name, (at, words) in texts.items():
            for low in (0, 2, 0x400000, 0x400002):          # neither, EXL, BEV, both
                for chunk in (30, 7, 1):
                    m = self.machine({**{a: handler(c) for a, c in places.items() if a >> 28 == 8}, at: words,
                                      at + 0x100: [addiu(V1, V1, 4), *AGAIN]}, 0x34000000 | low, at)
                    m.memory = Device(m.memory, 0x1FC00000, bytes(rom))
                    m.r[3], m.r[16], m.r[17], m.r[18] = 0x7FFFFFF0, 0x00700000, 0x00400000, 0x00401000
                    m.tlb[4] = [0, 0x00400000, 0x104, 0x143]
                    m.cop0[EPC], m.cop0[CAUSE] = model.wide(at + 0xFC), 0x80000000 if name != 'in a slot' else 0
                    m.cop0[BAD] = model.wide(0x80BAD000)        # (only the four kinds with an address may change it)
                    x = self.together(lib, m, 30, [chunk])
                    if name in ('syscall', 'in a slot', 'overflow'):
                        self.assertEqual(m.cop0[BAD], model.wide(0x80BAD000), (name, hex(low)))
                    base = 0xBFC00200 if low >> 22 else 0x80000000
                    want = base + (0 if name[:4] == 'miss' and not low & 2 else 0x180)
                    if name == 'in a slot' and not low & 2:         # (goes back to the slot, which raises it again; then on)
                        self.assertEqual((m.r[places[want]], x.cpu.raised), (2, 2), (name, hex(low)))
                    else:
                        self.assertEqual([c for c in places.values() if m.r[c]], [places[want]], (name, hex(low)))
                        self.assertEqual(x.cpu.raised, 1, (name, hex(low)))
                    self.assertEqual(m.cop0[EPC], model.wide(at + (0x100 if low & 2 else 12 if name == 'in a slot' else 8)), (name, hex(low)))
                    self.assertEqual(m.r[3], 0x7FFFFFF1 + (4 if low & 2 else 2), (name, hex(low)))
                    if chunk == 30:
                        self.assertLess(x.cpu.interpreted, 6, (name, hex(low)))

    def test_code_at_a_mapped_address_outside_the_memory(self):
        lib = build([('a', by_hand([jr(S0), NOP], 0x80002000)), ('h', by_hand(self.HANDLER, 0x80000180))])
        for start in (0x007FE004, 0x80002000):
            for chunks in ([1], [40]):
                m = self.machine({0x80002000: [jr(S0), NOP]})
                m.tlb[0] = [0, 0x007FE000, 0x3FE << 6 | 7, 0x3FF << 6 | 7]
                m.pc, m.r[16] = model.wide(start), 0x007FE004
                x = self.together(lib, m, 40, chunks)
                self.assertEqual((m.cop0[BAD] >> 12, x.cpu.last), (0x7FE, model.ADEL))

    def test_asking_for_an_emulator(self):
        # words of coprocessor 0 that name no operation, found by the finder and translated: the answer register keeps its 0
        words = [r(0x21, 0, 0, T0), 0x42800060, andi(T0, T0, 0x400), sltu(V0, 0, T0), addiu(V1, V1, 1), *(0x42000000 | n * 0x00108440 & 0x01FFFFC0 | n for n in range(0x20, 0x2D)),
                 bne(T0, 0, 3), 0x43FFFFEC, RETURN, 0x42800060, RETURN, NOP]
        main = [jal(0x80003000), NOP, beq(0, 0, -3), NOP]
        prog = N64Program(vr4300.VR4300, [flow.Piece(0x80003000, data(words))], [0x80003000]).find()
        self.assertEqual([(f.start, len(f.blocks) > 2) for f in prog.functions], [(0x80003000, True)])
        lib = build([('m', by_hand(main, 0x80002000)), ('a', prog)])
        for chunks in ([1], [260], [3, 14]):
            m = self.machine({0x80002000: main, 0x80003000: words})
            m.r[8] = 0x400
            x = self.together(lib, m, 2600, chunks)
            self.assertEqual((x.cpu.raised, m.r[2], m.r[8]), (0, 0, 0))
            self.assertGreaterEqual(m.r[3], 100)
            if chunks == [260]:
                self.assertEqual(x.cpu.interpreted, 0)

    def test_codes_without_an_operation_in_every_mode(self):
        words = [0x42800060, 0x4200003F, 0x42123440, 0x42000010, 0x42800069, 0x42000011, 0x42000014, 0x42000012, 0x42000019, beq(0, 0, -10), 0x42800060]
        lib = build([('a', by_hand(words, 0x00400000)), ('h', by_hand(self.HANDLER, 0x80000180))])
        for status, turn in ((0x34000000, 1), (0x34000010, 1), (0x24000010, 10), (0x24000008, 10), (0x24000000, 1)):
            for chunks in ([1], [48], [3, 14]):
                m = self.machine({0x80004000: words}, status, 0x00400000)
                m.tlb[0] = [0, 0x00400000, 4 << 6 | 7, 5 << 6 | 7]
                codes = set()
                step = m.step

                def look(m=m, step=step):
                    step()
                    if m.raised:
                        codes.add(m.raised[:2])
                m.step = look
                self.together(lib, m, 480, chunks)
                self.assertEqual(codes, {(model.RI, 0)} | ({(model.CPU, 0)} if turn > 1 else set()), hex(status))

    def test_a_change_in_a_later_stretch(self):
        # the function goes past a few words that aren't its own; what is behind them changes and changes back
        part = [addiu(V0, V0, 1), beq(0, 0, 5), NOP, *[0xEFEFEFEF] * 4, addiu(V1, V1, 1), RETURN, NOP]
        main = [jal(0x80003000), NOP, sw(T0, 28, S0), 0xBE000000 | 28, jal(0x80003000), NOP, sw(T1, 28, S0), 0xBE000000 | 28, beq(0, 0, -9), NOP]
        a = by_hand(part, 0x80003000)
        self.assertEqual(a.functions[0].ranges(), [(0x80003000, 0x8000300C), (0x8000301C, 0x80003028)])
        lib = build([('m', by_hand(main, 0x80002000)), ('a', a)])
        for chunks in ([1], [22], [5, 17, 200]):
            m = self.machine({0x80002000: main, 0x80003000: part})
            m.r[8], m.r[9], m.r[16] = addiu(V1, V1, 100), part[7], model.wide(0x80003000)
            x = self.together(lib, m, 2200, chunks)
            self.assertGreaterEqual(m.r[3], 101 * 100)
            if chunks == [22]:              # (all of it but the changed function)
                self.assertEqual(x.cpu.interpreted, 6 * 100)

    def test_looking_for_a_function_leaves_no_traces(self):
        # both reach into a page that isn't there and don't go there: one that has an entry without V, one without an entry
        part = [addiu(V0, V0, 1), beq(A1, 0, 4), NOP, RETURN, NOP, NOP, addiu(V1, V1, 1), RETURN, NOP]
        main = [0x0200F809, NOP, 0x0220F809, addiu(A0, A0, 1), beq(0, 0, -5), NOP]
        one, two = 0x00400FE8, 0x00603FE8
        lib = build([('m', by_hand(main, 0x80002000)), ('a', by_hand(part, one)), ('b', by_hand(part, two))])
        for chunks, long in (([1], 0), ([160], 0), ([3, 14], 0), ([1], KX), ([160], KX), ([3, 14], KX)):
            m = self.machine({0x80002000: main, 0x80010FE8: part[:6], 0x80013FE8: part[:6]})
            m.tlb[5], m.tlb[6] = [0, 0x00400000, 0x10 << 6 | 6, 0], [0, 0x00602000, 0x12 << 6 | 6, 0x13 << 6 | 6]
            m.r[5], m.r[16], m.r[17] = 1, one, two
            m.cop0[HI], m.cop0[CONTEXT], m.cop0[BAD], m.cop0[XCONTEXT] = 0x12346000, 0xFFFFFFFF8A000000, 0x1234, 0x5678000000000
            m.cop0[STATUS] |= long
            x = self.together(lib, m, 1600, chunks)
            self.assertEqual((x.cpu.raised, m.cop0[HI], m.cop0[XCONTEXT]), (0, 0x12346000, 0x5678000000000))
            self.assertGreaterEqual(m.r[2], 200)

    def test_random_system_programs(self):
        # moves, TLB instructions, loads and stores through what they set up, exceptions, returns
        r = random.Random(1222)
        rom = bytes(0x200) + data(self.HANDLER).ljust(0x180, b'\0') + data(self.HANDLER) + bytes(0x100)
        sources = {INDEX: (14, 14), LO0: (T0, T1), LO1: (T0, T1), MASK: (12, 12), HI: (10, 11), STATUS: (13, 25), CAUSE: (24, 24), EPC: (15, 15),
                   30: (15, 15), CONTEXT: (10, 24), WIRED: (14, 14), COMPARE: (24, 24), COUNT: (14, 14)}
        programs, contents = [], []
        for n in range(20):
            at, words = 0x80002000 + 0x200 * n, []
            while len(words) < 90:
                k, to = r.randrange(20), r.randrange(2, 8)
                if k < 7:
                    reg = r.choice(list(sources) + [LO0, LO1, HI, HI, STATUS, INDEX, MASK])
                    words.append(r.choice((mtc0, dmtc0))(r.choice(sources[reg]), reg))
                elif k < 11:
                    words.append(r.choice((TLBWI, TLBWI, TLBWR, TLBP, TLBR)))
                elif k < 13:
                    words.append(r.choice((0x40000000, 0x40200000)) | to << 16 | r.choice((0, 1, 2, 3, 4, 5, 6, 8, 10, 12, 13, 14, 30)) << 11)
                elif k < 18:
                    words.append(r.choice((lw, sw, ld))(to, 8 * r.randrange(-64, 64), r.randrange(16, 24)))
                elif k == 18:
                    words.append(r.choice((SYSCALL, beq(0, 0, 1), 0xBE000000, addiu(V0, V0, 1))))
                else:
                    words.append(addiu(to, to, n))
            contents.append((at, words + AGAIN))
            programs.append((f'p{n}', by_hand(words + AGAIN, at)))
        programs += [(f'h{at:x}', by_hand(self.HANDLER, at)) for at in (0x80000000, 0x80000180, 0xBFC00200, 0xBFC00380)]
        lib = build(programs)
        kinds, interpreted, steps = set(), 0, 0
        for n, (at, words) in enumerate(contents):
            for chunks in ([1, 2, 5], [150], [150], [30, 200]):
                m = self.machine({at: words}, 0x34000000, at)
                m.memory = Device(m.memory, 0x1FC00000, rom)
                m.memory.data[0x10000:] = r.randbytes(0x10000)
                pages = [0x00400000 + 0x2000 * r.randrange(8) for _ in range(3)]
                for k in (8, 9):
                    m.r[k] = r.randrange(0x10, 0x20) << 6 | r.choice((7, 7, 6, 6, 3, 2, 1))
                m.r[10], m.r[11] = (p | r.randrange(5, 7) for p in pages[:2])
                m.r[12], m.r[14], m.r[15] = r.choice((0, 0, 0x6000, 0x1E000)), r.randrange(32), model.wide(at + 4 * r.randrange(90))
                m.r[13], m.r[25] = (r.choice((0x34000000, 0x34000301, 0x34400000, 0x34000002, 0x34400002, 0x34000004)) for _ in range(2))
                m.r[24] = r.choice((0, 0x100, 0x200, model.M64))
                for k in range(16, 24):
                    m.r[k] = r.choice(pages) + 0x800 * r.randrange(4) if k < 22 else model.wide(0x80018000)
                for k in range(r.randrange(8)):
                    m.tlb[r.randrange(32)] = [r.choice((0, 0, 0x6000)), r.choice(pages) | r.randrange(5, 7), m.r[8], m.r[9]]
                m.cop0[HI], m.cop0[1] = m.r[10], r.randrange(32)
                m.tlb[0][1] &= ~m.tlb[0][0]
                step, saw = m.step, set()

                def look(m=m, step=step):
                    step()
                    if m.raised:
                        saw.add((m.raised[0], m.pc & 0xFFFFFFFF))
                m.step = look
                try:
                    x = self.together(lib, m, 300, chunks)
                except AssertionError as why:
                    raise AssertionError(f'program {n}, pieces of {chunks}: {why}') from None
                kinds |= saw
                interpreted, steps = interpreted + (x.cpu.interpreted if chunks == [150] else 0), steps + 300 * (chunks == [150])
        self.assertLess(interpreted, steps * .2)
        for want in ((model.TLBL, 0x80000000), (model.TLBL, 0x80000180), (model.TLBS, 0x80000000), (model.MOD, 0x80000180),
                     (model.TLBL, 0xBFC00200), (model.TLBL, 0xBFC00380), (model.SYS, 0x80000180)):
            self.assertIn(want, kinds)

    # ---- time, from outside ----
    def console(self, lib, m, steps, chunk, translated=True):
        """The Timer for the model and for the C, compared whenever n64_run comes back; what each was told as well."""
        x = Native(m)
        c = x.cpu
        inside = [False]                    # (a model's step counts itself from its beginning)
        one = Timer(m.cop0, lambda: m.steps - inside[0])
        two = Timer(c.cop0, lambda: lib.test_now(c), lambda: lib.test_halt(c))
        m.cop0_read, m.cop0_write = one.read, one.write
        c.cop0_read, c.cop0_write = x.told = TOLD(lambda _, n: two.read(n)), TOLD(lambda _, n: two.write(n))
        run = lib.test_run if translated else lib.test_run_interpreted
        while m.steps < steps:
            k = min(two.at - two.now(), chunk, steps - m.steps)
            before = two.now()
            done = run(c, k)
            self.assertTrue(0 < done <= k)
            self.assertEqual(two.now(), before + done)
            two.ring()
            for _ in range(done):
                m.interrupt()
                inside[0] = True
                m.step()
                inside[0] = False
                one.ring()
            self.assertEqual(x.difference(m), [], f'step {m.steps}')
            self.assertEqual(two.told, one.told)
        return x, one

    def test_the_timer(self):
        # the handler sets Compare 60 further; the program reads Count and Random in the middle of its blocks and in a slot,
        # writes entries at Random, and once in 64 rounds sets the clock itself, in a slot too
        main = [addiu(V0, V0, 1), mfc0(V1, COUNT), addiu(V0, V0, 1), mfc0(A0, 1), 0x40204800 | A1 << 16, addiu(V0, V0, 1), TLBWR, andi(T0, V0, 0x3F),
                bnel(T0, 0, 5), mfc0(T1, COUNT), mtc0(0, COUNT), beq(0, 0, 1), dmtc0(S0, COMPARE), NOP, beq(0, 0, -15), mfc0(T1, 1)]
        handler = [mfc0(26, COUNT), addiu(27, 27, 1), addiu(26, 26, 60), mtc0(26, COMPARE), ERET]
        programs = [('m', by_hand(main, 0x80002000)), ('h', by_hand(handler, 0x80000180))]
        lib = build(programs)
        for translated in (True, False):
            for chunk in (1, 3, 50, 1 << 30):
                m = self.machine({0x80002000: main, 0x80000180: handler}, 0x34008001)
                m.cop0[COMPARE], m.cop0[WIRED], m.r[16] = 25, 2, 40
                x, timer = self.console(lib, m, 6000, chunk, translated)
                self.assertGreater(m.r[27], 30)
                self.assertEqual((x.cpu.raised, x.cpu.last), (m.r[27], 0))
                self.assertEqual({t[:2] for t in timer.told}, {('read', 9), ('read', 1), ('written', 9), ('written', 11)})
                if translated and chunk > 50:
                    self.assertLess(x.cpu.interpreted, 6000 * .2)

    def test_compare_without_a_console(self):
        for move in (mtc0, dmtc0):
            m = self.answer([move(T0, COMPARE), *AGAIN], 3, lambda m: m.cop0.__setitem__(CAUSE, 0x8700))
            self.assertEqual(m.cop0[CAUSE], 0x700)

    def test_who_is_told_what(self):
        # every register that can be written, once; none of the three that can't; none for what stands still
        words = [mtc0(T0, n) for n in range(32) if n not in (STATUS, CAUSE)] + [mfc0(V0, n) for n in range(32)] + AGAIN
        lib = build([('a', by_hand(words, 0x80002000))])
        m = self.machine({0x80002000: words})
        m.r[8] = 0x5A0
        _, timer = self.console(lib, m, len(words), 1 << 30)
        self.assertEqual([t[1] for t in timer.told if t[0] == 'written'], [n for n in range(32) if n not in (1, BAD, 15, STATUS, CAUSE)])
        self.assertEqual([t[1] for t in timer.told if t[0] == 'read'], [1, 9])

    def test_the_time_in_a_device(self):
        # exact when interpreted; from translated code at most the rest of the block too high
        words = [addiu(V0, V0, 1), sw(V0, 0, S0), lw(V1, 0, S0), addiu(V0, V0, 1), addiu(V0, V0, 1), beq(0, 0, -6), NOP]
        lib = build([('a', by_hand(words, 0x80002000))])
        for run, late, halts in ((lib.test_run_interpreted, 0, 0), (lib.test_run, 5, 0), (lib.test_run_interpreted, 0, 1), (lib.test_run, 5, 1), (lib.test_run, 5, 2)):
            m, seen, total = self.machine({0x80002000: words}), [], 0
            m.r[16] = model.wide(0xBFFFFFF0)
            x = Native(m)

            def store(c, *_):
                seen.append(lib.test_now(c))
                for _ in range(halts):
                    lib.test_halt(c)
                return 1
            x.cpu.io_write = x.a = WRITE(store)
            x.cpu.io_read = x.b = READ(lambda c, at, size, v: seen.append(lib.test_now(c)) or 1)
            while total < 70:
                total += run(x.cpu, 70 - total)
            self.assertEqual(total, 70)
            true = [7 * k + n for k in range(10) for n in (1, 2)]
            self.assertEqual(len(seen), 20)
            self.assertTrue(all(0 <= a - b <= late for a, b in zip(seen, true)), (late, halts, seen))
            self.assertEqual(lib.test_now(x.cpu), 70)

    def test_code_in_a_device_that_stops_the_run(self):
        # n64_stop while the function's bytes are compared
        words = [addiu(V0, V0, 1), addiu(V0, V0, 1), beq(0, 0, -3), NOP]
        lib = build([('a', by_hand(words, 0xBFC00000))])
        for halts in (0, 1, 2):
            m = self.machine({}, start=0xBFC00000)
            m.memory = Device(m.memory, 0x1FC00000, data(words))
            x = Native(m, halt=lambda c: [lib.test_halt(c) for _ in range(halts)])
            for n, chunk in enumerate((100, 4, 1, 100, 7) * 4):
                k = lib.test_run(x.cpu, chunk)
                self.assertEqual(k, chunk if not halts else 1 if not n else k)
                self.assertTrue(0 < k <= chunk)
                for _ in range(k):
                    m.step()
                self.assertEqual((x.difference(m), lib.test_now(x.cpu)), ([], m.steps), (halts, chunk))


class Twice(model.Memory):
    """The memory as both unmapped 32-bit segments show it."""

    def _place(self, addr, size, code):
        return super()._place(addr if addr >> 32 == 1 else addr & ~0x20000000, size, code)


class Long(SideBySide):
    """64-bit addressing (5.2.2 to 5.2.4, 5.4.9, 6.3.5, 6.4). What is expected is worked out by hand from the manual's tables."""
    # address, the least privileged mode that has it (0 kernel, 1 supervisor, 2 user; None: nobody), whether it is mapped
    BORDERS = [
        (0x0000000000000000, 2, True), (0x000000007FFFFFF8, 2, True), (0x0000000080000000, 2, True), (0x00000000FFFFFFF8, 2, True),
        (0x000000FFFFFFFFF8, 2, True), (0x0000010000000000, None, True), (0x3FFFFFFFFFFFFFF8, None, True),
        (0x4000000000000000, 1, True), (0x400000FFFFFFFFF8, 1, True), (0x4000010000000000, None, True), (0x7FFFFFFFFFFFFFF8, None, True),
        (0xC000000000000000, 0, True), (0xC00000FF7FFFFFF8, 0, True), (0xC00000FF80000000, None, True), (0xC000010000000000, None, True),
        (0xFFFFFFFF7FFFFFF8, None, True), (0xFFFFFFFFC0000000, 1, True), (0xFFFFFFFFDFFFFFF8, 1, True), (0xFFFFFFFFE0000000, 0, True),
        (0xFFFFFFFFFFFFFFF8, 0, True), (0xFFFFFFFF80003000, 0, False), (0xFFFFFFFFA0003000, 0, False),
        *((base << 56 | 0x3000, 0, False) for base in range(0x80, 0xC0, 8)),
        *((base << 56 | 0x3000 | 1 << bit, None, False) for base in (0x80, 0x90, 0xB8) for bit in (32, 40, 58))]

    def long_machine(self, parts, status, start=0x80002000):
        m = self.machine({0x80000080: self.HANDLER, **parts}, status, start)
        m.memory = Twice(0x80000000, m.memory.data)
        m.tlb = [[0, 0xFF, 0, 0] for _ in range(32)]        # (another address space's: address 0 has no entry)
        return m

    def test_every_segment(self):
        # one load, store or jump at each border in each mode, with the mode's bit, with the two others, and with none
        code = {'load': [ld(V0, 0, S0), *AGAIN], 'store': [0xFE000000 | V0 << 16, *AGAIN], 'fetch': [jr(S0), NOP]}      # (SD)
        lib = build([(k, by_hand(words, 0x00400000 + 0x100 * n)) for n, (k, words) in enumerate(code.items())])
        seen = set()
        for mode, own in enumerate((KX, SX, UX)):
            for bits in (own, KX | SX | UX, 0, (KX | SX | UX) & ~own):
                for at, least, mapped in self.BORDERS:
                    narrow = at == model.wide(at)
                    there = least is not None and mode <= least and (narrow or bool(bits & own))
                    for n, (kind, words) in enumerate(code.items()):
                        m = self.long_machine({0x80004000 + 0x100 * k: w for k, w in enumerate(code.values())}, 0x34000000 | mode << 3 | bits, 0x00400000 + 0x100 * n)
                        m.memory.data[0x3000:0x3008] = data([0x24420005, 0x24420006])          # (two ADDIU, also a number)
                        m.tlb[0] = [0, 0x00400000, 4 << 6 | 7, 5 << 6 | 7]
                        m.r[16], m.r[2] = at, 0x1122334455667788
                        if kind != 'fetch' and mode and not bits & own:
                            continue                                                          # (LD and SD are reserved there)
                        x = self.together(lib, m, 2 if kind == 'fetch' else 1, [2 if kind == 'fetch' else 1])
                        if kind == 'fetch' and not m.raised:
                            x = self.together(lib, m, 3, [1])
                        name = hex(at), mode, hex(bits), kind
                        if there and not mapped:
                            self.assertIsNone(m.raised, name)
                            self.assertEqual({'load': m.r[2] == 0x2442000524420006, 'store': m.memory.data[0x3000:0x3008] == bytes.fromhex('1122334455667788'),
                                              'fetch': m.r[2] & 0xFFFFFFFF == 0x5566778D}[kind], True, name)
                        else:
                            miss = there and mapped
                            want = {'store': (model.ADES, model.TLBS)}.get(kind, (model.ADEL, model.TLBL))[miss]
                            space = (UX, SX, None, own)[at >> 62]           # (whose the address is: 6.4.8)
                            vector = 0x180 if not miss else 0x80 if bits & space else 0
                            self.assertEqual((m.raised[0], m.pc, m.cop0[BAD]), (want, model.wide(0x80000000) + vector, at), name)
                        seen.add((there, mapped, kind))
        self.assertEqual(len(seen), 12)

    def test_physical_addresses_beyond_the_32_bit_segments(self):
        # translated loads and stores of every size through 9000 0000 xxxx xxxx: the devices see all 32 bits of the address
        base = 0xA4300010
        ops = [0x80, 0x90, 0x84, 0x94, 0x8C, 0x9C, 0xDC, 0xC0, 0xC4, 0xD4]      # LB LBU LH LHU LW LWU LD LL LWC1 LDC1
        words = [op << 24 | S0 << 21 | (n + 2) << 16 for n, op in enumerate(ops)]
        words += [op << 24 | S0 << 21 | V1 << 16 | n * 8 for n, op in enumerate((0xA0, 0xA4, 0xAC, 0xFC, 0xE0, 0xE4))]    # SB SH SW SD SC SWC1
        words += [0x40000000 | T0 << 16 | 17 << 11, *AGAIN]                     # MFC0 of LLAddr
        lib = build([('a', by_hand(words, 0x80002000))])
        for top in (0x9000000000000000, 0x8000000000000000, 0xB800000000000000):
            for chunk in (len(words), 1):
                m = self.long_machine({0x80002000: words}, 0x34000000 | KX)
                m.memory = Device(m.memory, base, bytes(range(0x81, 0x91)))
                m.r[16] = top | base
                x = Native(m)
                one, two = [], []
                m.memory.write = lambda at, size, v: one.append((at - model.FAR, size, v))
                x.cpu.io_write = x.a = WRITE(lambda c, at, size, v: two.append((at, size, v)) or 1)
                for _ in range(len(words) // chunk):
                    self.assertEqual(lib.test_run(x.cpu, chunk), chunk)
                    for _ in range(chunk):
                        m.step()
                    self.assertEqual(x.difference(m), [])
                self.assertEqual((x.cpu.raised, one), (0, two))
                self.assertEqual([(at, size) for at, size, _ in two], [(base, 1), (base + 8, 2), (base + 16, 4), (base + 24, 8), (base + 32, 4), (base + 40, 4)])
                self.assertEqual((m.r[2], m.r[3], m.r[7], m.r[8]), (model.M64 - 0x7E, 1, 0x81828384, base >> 4))       # LB, SC, LWU, LLAddr
                if chunk > 1:
                    self.assertEqual(x.cpu.interpreted, 0)
        # physical addresses that look like the 32-bit segments aren't those: 80002000 isn't the memory's 2000
        for at in (0x80002000, 0xA0002000, 0x20002000, 0xFFFFFFF8):
            m = self.long_machine({0x80002000: words}, 0x34000000 | KX)
            m.r[16] = 0x9000000000000000 | at
            self.together(lib, m, 1, [1])
            self.assertEqual((m.raised[0], m.cop0[BAD]), (model.ADEL, 0x9000000000000000 | at))

    def test_unaligned_pairs_and_the_memory(self):
        words = [0x8A020001, 0x9A020004, 0x6A030003, 0x6E03000A, 0xAA020011, 0xBA020014, 0xB2030023, 0xB603002A, *AGAIN]     # LWL LWR LDL LDR SWL SWR SDL SDR
        lib = build([('a', by_hand(words, 0x80002000))])
        ends = []
        for base in (0x9800000000005000, model.wide(0x80005000)):
            for chunk in (10, 1):
                m = self.long_machine({0x80002000: words, 0x80005000: [0x01020384, 0x85060788, 0x898A8B8C, 0x8D8E8F90]}, 0x34000000 | KX)
                m.r[16] = base
                x = self.together(lib, m, 10, [chunk])
                self.assertEqual(x.cpu.raised, 0)
                ends.append((m.r[2:4], bytes(m.memory.data)))
        self.assertEqual(ends[1:], ends[:1] * 3)
        m = self.long_machine({0x80002000: words}, 0x34000000 | KX)         # an address error tells the whole address
        m.r[16] = 0x9000000100005000
        x = self.together(lib, m, 1, [1])
        self.assertEqual((m.raised[0], m.cop0[BAD]), (model.ADEL, 0x9000000100005001))

    def test_code_at_a_long_address(self):
        # a call into xkphys, from there a JAL (stays in its 256 MiB) and back
        main = [0x0200F809, NOP, addiu(V1, V1, 1), beq(0, 0, -4), NOP]
        there = [r(0x2D, RA, 0, S1), jal(0x00003040), NOP, addiu(V0, V0, 1), jr(S1), NOP]        # (DADDU: MOVE)
        further = [r(0x2D, RA, 0, 18), jr(RA), NOP]
        lib = build([('m', by_hand(main, 0x80002000)), ('t', by_hand(there, 0x80003000))])
        for chunks in ([1], [160], [3, 14]):
            m = self.long_machine({0x80002000: main, 0x80003000: there, 0x80003040: further}, 0x34000000 | KX)
            m.r[16] = 0x9000000000003000
            x = self.together(lib, m, 1400, chunks)
            self.assertEqual((x.cpu.raised, m.r[18]), (0, 0x900000000000300C))
            self.assertGreater(m.r[2], 90)
        # with KX clear the first fetch there is an address error
        m = self.long_machine({0x80002000: main, 0x80003000: there}, 0x34000000)
        m.r[16] = 0x9000000000003000
        self.together(lib, m, 3, [3])
        self.assertEqual((m.raised, m.cop0[BAD], m.cop0[EPC]), ((model.ADEL, 0, False), m.r[16], m.r[16]))

    def test_where_misses_go_and_what_they_leave(self):
        # refill, not valid and not writable, with 64-bit addresses and without; EXL and BEV; Context, XContext, EntryHi by hand
        rom = bytearray(0x400)
        for at in (0x200, 0x280, 0x380):
            rom[at:at + 20] = data(self.HANDLER)
        words = {'load': [ld(V0, 0, S0), *AGAIN], 'store': [0xFE020000, *AGAIN]}
        lib = build([(k, by_hand(w, 0x80002000 + 0x100 * n)) for n, (k, w) in enumerate(words.items())])
        own = 0x5555555400000000                            # PTEBase; what lies below it is the processor's
        cases = (   # address, EntryHi (ASID 5), Context's low 23 bits, XContext's low 33 bits
            (0x0000000000402008, 0x0000000000402005, 0x002010, 0x000002010), (0x000000AB12346008, 0x000000AB12346005, 0x0091A30, 0x055891A30),
            (0x400000FFFFFFE000, 0x400000FFFFFFE005, 0x7FFFF0, 0x0FFFFFFF0), (0xC000001234566000, 0xC000001234566005, 0x1A2B30, 0x1891A2B30),
            (0xFFFFFFFFC0002000, 0xC00000FFC0002005, 0x600010, 0x1FFE00010))
        for at, hi, low, longer in cases:
            space = {0: UX, 1: SX, 3: KX}[at >> 62]
            for long in (KX, KX | SX | UX, SX | UX, 0):
                if not long & KX and at != model.wide(at):
                    continue
                for kind, page, code in (('load', None, model.TLBL), ('store', None, model.TLBS), ('load', 1, model.TLBL), ('store', 1, model.TLBS), ('store', 3, model.MOD)):
                    for bits in (0, 2, 0x400000, 0x400002):
                        m = self.long_machine({0x80002000 + 0x100 * n: w for n, w in enumerate(words.values())}, 0x34000000 | long | bits, 0x80002000 + 0x100 * (kind == 'store'))
                        m.memory = Device(m.memory, 0x1FC00000, bytes(rom))
                        if page is not None:
                            m.tlb[7] = [0, at & 0xC00000FFFFFFE000, page, page]
                        m.r[16], m.cop0[HI], m.cop0[CONTEXT], m.cop0[XCONTEXT] = at, 5, own | 0x7FFFFF, own | 0x7FFFFFFFF
                        self.together(lib, m, 1, [1])
                        name = hex(at), long, kind, page, hex(bits)
                        vector = (0x80 if long & space else 0) if page is None and not bits & 2 else 0x180
                        self.assertEqual((m.raised[0], m.pc), (code, model.wide(0xBFC00200 if bits >> 22 else 0x80000000) + vector), name)
                        self.assertEqual((m.cop0[BAD], m.cop0[HI], m.cop0[CONTEXT]), (at, hi, own | low), name)
                        # (PTEBase, bits 63..33, stays; where nothing is 64 bits wide all of the register does)
                        self.assertEqual(m.cop0[XCONTEXT], (own | 0x7FFFFFFFF) >> 33 << 33 | longer if long & (KX | space) else own | 0x7FFFFFFFF, name)

    def test_a_handler_is_kernel_mode_whatever_KSU_says(self):
        # EXL or ERL with user or supervisor in KSU: KX alone decides, for xkphys, for the user segment's far end and for misses
        lib = build([('a', by_hand([ld(V0, 0, S0), *AGAIN], 0x80002000))])
        for mode in (0, 8, 0x10):
            for level in (2, 4, 6):
                for bits in (KX, SX | UX, UX, SX, KX | SX | UX):
                    for at in (0x9000000000003000, 0x0000008000003000, 0xC000000000003000, 0xFFFFFFFFC0003000):
                        m = self.long_machine({0x80002000: [ld(V0, 0, S0), *AGAIN]}, 0x34000000 | mode | level | bits)
                        m.r[16] = at
                        self.together(lib, m, 1, [1])
                        want = None if at >> 62 == 2 else model.TLBL
                        if not bits & KX and at != model.wide(at):
                            want = model.ADEL
                        # (the refill vectors ask for EXL alone, table 6-3: with ERL only they are used)
                        refill = 0x80 if bits & (KX if at >> 62 else UX) else 0
                        pc = 0x80002004 if want is None else 0x80000180 if want == model.ADEL or level & 2 else 0x80000000 + refill
                        self.assertEqual((m.raised and m.raised[0], m.pc), (want, model.wide(pc)), (mode, level, hex(bits), hex(at)))
                        # (XContext is written where KX is set, whichever vector it is)
                        self.assertEqual(bool(m.cop0[XCONTEXT]), want == model.TLBL and bool(bits & KX), (mode, level, hex(bits), hex(at)))

    def test_ERL_makes_the_low_2_GiB_physical(self):
        # an entry for the same address is there and isn't asked; from 80000000 on (64 bits) it is asked again
        words = [lw(V0, 0, S0), sw(V0, 4, S0), lw(V1, 0, S1), sw(V1, 8, S1), *AGAIN]
        lib = build([('a', by_hand(words, 0x80002000))])
        for status in (4, 6, 4 | KX, 4 | KX | SX | UX, 0x14, 0x0C):
            for chunk in (6, 1):
                m = self.long_machine({0x80002000: words, 0x80006000: [0x01020304], 0x80008000: [5]}, 0x34000000 | status)
                m.memory = Device(m.memory, 0x7FFFFFF0, bytes(range(0x71, 0x81)))
                m.tlb[3], m.r[16], m.r[17] = [0, 0x00006000, 8 << 6 | 7, 7], 0x6000, 0x7FFFFFF0
                x, one, two = Native(m), [], []
                put = m.memory.write
                m.memory.write = lambda at, size, v: one.append((at - model.FAR, size, v)) if at >> 32 == 1 else put(at, size, v)
                x.cpu.io_write = x.a = WRITE(lambda c, at, size, v: two.append((at, size, v)) or 1)
                for _ in range(6 // chunk):
                    self.assertEqual(lib.test_run(x.cpu, chunk), chunk)
                    for _ in range(chunk):
                        m.step()
                    self.assertEqual(x.difference(m), [])
                self.assertEqual((x.cpu.raised, m.r[2], m.r[3], one, two), (0, 0x01020304, 0x71727374, [(0x7FFFFFF8, 4, 0x71727374)], one), hex(status))
                self.assertEqual(m.memory.data[0x6004:0x6008], b'\1\2\3\4')
        for status, at, want in ((4 | KX, 0x80006000, 5), (KX, 0x6000, 5), (0, 0x6000, 5), (2, 0x6000, 5)):
            m = self.long_machine({0x80002000: words, 0x80006000: [0x01020304], 0x80008000: [5]}, 0x34000000 | status)
            m.tlb[3], m.r[16] = [0, at, 8 << 6 | 7, 7], at
            self.together(lib, m, 1, [1])
            self.assertEqual((m.raised, m.r[2]), (None, want), (hex(status), hex(at)))
        m = self.long_machine({0x80002000: words}, 0x34000004 | KX)
        m.r[16] = 0x80006000                            # (no entry: a miss, as without ERL)
        self.together(lib, m, 1, [1])
        self.assertEqual((m.raised[0], m.cop0[BAD]), (model.TLBL, 0x80006000))

    def test_other_code_when_ERL_changes(self):
        # 00006000 is memory's 6000 with ERL and the page 8000 without; ERL goes by MTC0 and by ERET
        one = [addiu(V0, V0, 1), RETURN, addiu(V0, V0, 5)]
        two = [addiu(V0, V0, 1000), RETURN, addiu(V0, V0, 5000)]
        call = [0x0200F809, NOP]
        main = [mtc0(T0, STATUS), *call, mtc0(T1, STATUS), *call, mtc0(T0, STATUS), *call, mtc0(S1, 30), ERET, *call, beq(0, 0, -14), NOP]
        lib = build([('m', by_hand(main, 0x80002000)), ('a', by_hand(one, 0x6000)), ('b', by_hand(two, 0x6000))])
        for chunks in ([1], [270], [2, 30, 11]):
            m = self.long_machine({0x80002000: main, 0x80006000: one, 0x80008000: two}, 0x34000000)
            m.r[8], m.r[9], m.r[16], m.r[17], m.tlb[2] = 0x34000004, 0x34000000, 0x6000, model.wide(0x8000202C), [0, 0x6000, 8 << 6 | 7, 7]
            x = self.together(lib, m, 2700, chunks)
            self.assertEqual(x.cpu.raised, 0)
            self.assertTrue(12012 * 100 <= m.r[2] <= 12012 * 102, m.r[2])
            if chunks == [270]:
                self.assertEqual(x.cpu.interpreted, 0)

    def test_xcontext_worked_out_by_hand(self):
        lib = build([('a', by_hand([ld(V0, 0, S0), *AGAIN], 0x80002000))])
        for at, want in ((0x0000000000002000, 0x10), (0x0000008000000000, 0x40000000), (0x4000000000000000, 0x80000000), (0xC000000000000000, 0x180000000),
                         (0x400000FFFFFFE000, 0xFFFFFFF0), (0xFFFFFFFFC0000000, 0x1FFE00000)):
            m = self.long_machine({0x80002000: [ld(V0, 0, S0), *AGAIN]}, 0x34000000 | KX)
            m.r[16] = at
            self.together(lib, m, 1, [1])
            self.assertEqual(m.cop0[XCONTEXT], want, hex(at))

    def test_which_entry_fits(self):
        # five entries that differ only above bit 31; with 64-bit addresses each address finds its own
        places = [0x0000000000400000, 0x0000000100400000, 0x0000008000400000, 0x4000000000400000, 0xC000000000400000]
        words = [lw(V0 + n, 0, 16 + n) for n in range(5)] + AGAIN
        lib = build([('a', by_hand(words, 0x80002000))])
        for order in (range(5), range(4, -1, -1)):
            for chunk in (7, 1):
                m = self.long_machine({0x80002000: words, **{0x80004000 + 0x1000 * n: [100 + n] for n in range(5)}}, 0x34000000 | KX)
                for k, n in enumerate(order):
                    m.tlb[k], m.r[16 + n] = [0, places[n], (4 + n) << 6 | 3, 1], places[n]
                x = self.together(lib, m, 7, [chunk])
                self.assertEqual((m.r[2:7], x.cpu.raised), ([100, 101, 102, 103, 104], 0))
        m = self.long_machine({0x80002000: words, 0x80005000: [101]}, 0x34000000)       # without them only the low half counts
        m.tlb[4], m.r[16] = [0, places[1], 5 << 6 | 3, 1], places[0]
        self.together(lib, m, 1, [1])
        self.assertEqual((m.raised, m.r[2]), (None, 101))

    def test_other_code_when_KX_changes(self):
        # 00400000 is one piece's address without 64-bit addresses and the other's with them
        one = [addiu(V0, V0, 1), RETURN, addiu(V0, V0, 5)]
        two = [addiu(V0, V0, 1000), RETURN, addiu(V0, V0, 5000)]
        main = [mtc0(T0, STATUS), 0x0200F809, NOP, mtc0(T1, STATUS), 0x0200F809, NOP, beq(0, 0, -7), NOP]
        lib = build([('m', by_hand(main, 0x80002000)), ('a', by_hand(one, 0x00400000)), ('b', by_hand(two, 0x00400000))])
        for chunks in ([1], [700], [2, 30, 11]):
            m = self.long_machine({0x80002000: main, 0x80004000: one, 0x80006000: two}, 0x34000000)
            m.r[8], m.r[9], m.r[16] = 0x34000000, 0x34000000 | KX, 0x00400000
            m.tlb[2], m.tlb[5] = [0, 0x4000000000400000, 4 << 6 | 7, 1], [0, 0x00400000, 6 << 6 | 7, 1]
            x = self.together(lib, m, 1400, chunks)
            self.assertEqual(x.cpu.raised, 0)
            self.assertTrue(6006 * 100 <= m.r[2] <= 6006 * 104, m.r[2])
            if chunks == [700]:
                self.assertEqual(x.cpu.interpreted, 0)

    def test_random_long_programs(self):
        # loads, stores and TLB instructions at addresses of all segments, in kernel mode, with KX on and off
        r = random.Random(1228)
        rom = bytearray(0x400)
        for at in (0x200, 0x280, 0x380):
            rom[at:at + 20] = data(self.HANDLER)
        memory = [lw, sw, ld, *(lambda rt, n, rs, op=op: i(op, rs, rt, n) for op in (0x20, 0x25, 0x27, 0x3F, 0x22, 0x26, 0x1A, 0x1B, 0x2A, 0x2E, 0x2C, 0x2D, 0x30, 0x38, 0x34, 0x3C))]
        programs, contents = [], []
        for n in range(16):
            at, words = 0x80002000 + 0x200 * n, []
            while len(words) < 100:
                k, to = r.randrange(16), r.randrange(2, 8)
                if k < 9:
                    words.append(r.choice(memory)(to, r.choice((0, 0, 8, 0x1000, -8, 3)), r.randrange(16, 24)))
                elif k < 11:
                    words.append(r.choice((mtc0, dmtc0))(r.choice((12, 13)), STATUS))
                elif k < 13:
                    words += [dmtc0(r.randrange(16, 24), HI), r.choice((TLBWI, TLBWR, TLBP))]
                elif k == 13:
                    words.append(mtc0(r.choice((14, 15)), r.choice((INDEX, LO0, LO1))))
                else:
                    words.append(0x40200000 | to << 16 | r.choice((HI, CONTEXT, XCONTEXT, BAD, INDEX, 17)) << 11)
            contents.append((at, words + AGAIN))
            programs.append((f'p{n}', by_hand(words + AGAIN, at)))
        programs += [(f'h{at:x}', by_hand(self.HANDLER, at)) for at in (0x80000000, 0x80000080, 0x80000180, 0xBFC00200, 0xBFC00280, 0xBFC00380)]
        lib = build(programs)
        kinds = set()
        for n, (at, words) in enumerate(contents):
            for chunks in ([1, 2, 5], [150], [30, 200]):
                m = self.long_machine({at: words}, 0x34000000 | r.choice((0, KX, KX)), at)
                m.memory = Device(m.memory, 0x1FC00000, bytes(rom))
                m.memory.data[0x10000:] = r.randbytes(0x10000)
                m.r[12], m.r[13] = (0x34000000 | r.choice((0, KX, KX, KX | SX | UX, 0x400000 | KX, KX | 2)) for _ in range(2))
                m.r[14], m.r[15] = r.randrange(32), r.randrange(0x10, 0x20) << 6 | r.choice((7, 7, 3, 1))
                for k in range(16, 24):
                    segment = r.choice((0, 1, 2, 2, 3, 3))
                    m.r[k] = segment << 62 | r.choice((0x00400000, 0x0100400000, 0x8000402000)) if segment != 2 else r.randrange(16) << 59 & 7 << 59 | 1 << 63 | 0x10000 + 8 * r.randrange(0x1000)
                    if r.random() < .15:
                        m.r[k] ^= 1 << r.randrange(64)
                for k in range(6):
                    m.tlb[r.randrange(32)] = [r.choice((0, 0, 0x6000)), m.r[r.randrange(16, 24)] & 0xC00000FFFFFF8000, *(r.randrange(0x10, 0x20) << 6 | r.choice((7, 7, 7, 3, 1)) for _ in range(2))]
                step = m.step

                def look(m=m, step=step):
                    step()
                    if m.raised:
                        kinds.add((m.raised[0], m.pc & 0xFFFFFFFF))
                m.step = look
                try:
                    self.together(lib, m, 300, chunks)
                except AssertionError as why:
                    raise AssertionError(f'program {n}, pieces of {chunks}: {why}') from None
        for want in ((model.TLBL, 0x80000000), (model.TLBL, 0x80000080), (model.TLBS, 0x80000080), (model.TLBL, 0x80000180), (model.MOD, 0x80000180),
                     (model.TLBL, 0xBFC00280), (model.ADEL, 0x80000180), (model.ADES, 0x80000180)):
            self.assertIn(want, kinds)


def row_step(row):
    return row.mem[0] if row.mem and not row.name[-1] in 'lr' else 1


if __name__ == '__main__':
    if '--help' in sys.argv or '-h' in sys.argv:
        print(__doc__)
    unittest.main()
