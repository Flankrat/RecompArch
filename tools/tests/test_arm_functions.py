# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of tools/arm/flow.py, tools/arm/emit_functions.py and runtime/arm/arm_functions.*: whole ARM
programs, recompiled and run.

arm_programs.txt holds RecompArch's own test programs (arm_program.c in ARM and Thumb code, with and
without optimisation; arm_program.s) as a compiler for the ARM11 made them, with the results an
outside reference got for them. The test finds their functions, writes them as C++, compiles that
for this computer and compares the results. arm_far.txt holds a second one in the same way (arm_far.c, arm_far.s): Thumb
functions of several KB, made by GCC and by clang for ARMv4T to v6K.
"""
import os
import subprocess
import sys
import tempfile
import time
import unittest
import unittest.mock

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, '..'))
from arm import emit_functions, flow, isa, unwind  # noqa: E402
from cxx_compiler import find_cxx  # noqa: E402

RUNTIME = os.path.join(HERE, '..', '..', 'runtime')

# The smallest console there can be: 4 MB of memory at address 0, and nothing else
CONSOLE = '''
#pragma once
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "arm/arm_state.h"
#include "arm/arm_ops.h"
#include "arm/arm_v5te.h"
#include "arm/arm_v6_media.h"
#include "arm/arm_vfp_host.h"
#include "arm/arm_functions.h"
struct Machine { ArmCtx cpu; uint8_t mem[0x400000]; uint32_t marked, markedBytes, swi; bool leaveAtCalls; };
inline Machine& M(ArmCtx* c) { return *(Machine*)c; }
template <class T> inline T Load(ArmCtx* c, uint32_t a) { T v; std::memcpy(&v, M(c).mem + (a & 0x3FFFFF), sizeof v); return v; }
template <class T> inline void Store(ArmCtx* c, uint32_t a, T v) { std::memcpy(M(c).mem + (a & 0x3FFFFF), &v, sizeof v); }
#define ARM_LD8(a, s) Load<uint8_t>(c, (a))
#define ARM_LD16(a, s) Load<uint16_t>(c, (a) & ~1u)
#define ARM_LD32(a, s) Load<uint32_t>(c, (a) & ~3u)
#define ARM_LD16U(a, s) Load<uint16_t>(c, (a))
#define ARM_LD32U(a, s) Load<uint32_t>(c, (a))
#define ARM_ST8(a, v, s) Store<uint8_t>(c, (a), (uint8_t)(v))
#define ARM_ST16(a, v, s) Store<uint16_t>(c, (a) & ~1u, (uint16_t)(v))
#define ARM_ST32(a, v, s) Store<uint32_t>(c, (a) & ~3u, (v))
#define ARM_ST16U(a, v, s) Store<uint16_t>(c, (a), (uint16_t)(v))
#define ARM_ST32U(a, v, s) Store<uint32_t>(c, (a), (v))
[[noreturn]] inline void Undefined(uint32_t word, uint32_t pc) { std::printf("undefined %08x at %08x\\n", word, pc); std::exit(1); }
#define ARM_SWI(n, pc) (c->r[0] = c->r[0] * 3 + (n), M(c).swi++, M(c).leaveAtCalls ? (void)(c->leave = 1) : (void)0)
#define ARM_UNDEF(w, pc) Undefined((w), (pc))
inline uint32_t Take(Machine& m, uint32_t a, uint32_t n) { const bool ok = m.marked == a && m.markedBytes == n; m.markedBytes = 0; return ok; }
#define ARM_EXCL_MARK(a, n) (M(c).marked = (a), M(c).markedBytes = (n))
#define ARM_EXCL_TAKE(a, n) Take(M(c), (a), (n))
#define ARM_EXCL_CLEAR() (M(c).markedBytes = 0)
#define ARM_HINT(n) ((void)0)
#define ARM_CP15_READ(key) 0u
#define ARM_CP15_WRITE(key, v) ((void)(v))
#define ARM_VFP_VECTOR(w) Undefined((w), 0)
'''
MAIN = '''
#include "console.h"
extern const ArmModule test_program;
static int64_t given;
static const bool others = OTHERS;
static ArmCtx kept;
static bool swapped;
static int turns;
// others: another thread gets the processor whenever time is up. Its registers are nonsense, so whoever
// goes on without looking at c->leave, or left something out of *c, gives a wrong result
static void GiveTime(ArmCtx* c)
{
    const int time = others ? 20 : 1000;
    c->ticks += time; given += time;
    if (!others) return;
    kept = *c;
    swapped = true;
    turns++;
    for (uint32_t i = 0; i < 16; i++) c->r[i] = 0xDEAD0001 + 0x111 * i;
    c->n ^= 1; c->z ^= 1; c->c ^= 1; c->v ^= 1;
    c->leave = 1;
}
struct Part { uint32_t address; const char* hex; };
struct Want { uint32_t which, x, value; };
#include "data.inc"
int main()
{
    static Machine m;
    for (const Part& p : parts)
        for (uint32_t i = 0; p.hex[2 * i]; i++) { unsigned b; std::sscanf(p.hex + 2 * i, "%2x", &b); m.mem[p.address + i] = (uint8_t)b; }
    ArmCode code;
    code.tick = GiveTime;
    code.Add(test_program, base);
    m.cpu.code = &code;
    int bad = 0;
    for (const Want& w : wants)
    {
        m.cpu.r[0] = w.which; m.cpu.r[1] = w.x; m.cpu.r[13] = 0x300000; m.cpu.r[14] = 0xFFFFFFF0; m.cpu.r[15] = entry;
        arm::vfp::SetHostFpu(m.cpu.fpscr);
        m.leaveAtCalls = LEAVE_AT_CALLS;
        m.cpu.leave = 0;
        bool done = arm_run(&m.cpu, 0xFFFFFFF0);
        while (others && !done && m.cpu.leave)
        {
            if (swapped) m.cpu = kept;
            swapped = false;
            m.cpu.leave = 0;
            done = arm_run(&m.cpu, 0xFFFFFFF0);
        }
        arm::vfp::LeaveHostFpu();
        if (nowhere)        // no code there: the run ends, and says where
        {
            if (done || m.cpu.r[15] != w.value) bad++, std::printf("run to %x: %s at %x\\n", w.x, done ? "done" : "ended", m.cpu.r[15]);
            continue;
        }
        if (!done || m.cpu.r[0] != w.value || m.cpu.r[13] != 0x300000)
        {
            bad++;
            std::printf("run(%u, %u) = %x, not %x; at %x, stack %x\\n", w.which, w.x, m.cpu.r[0], w.value, m.cpu.r[15], m.cpu.r[13]);
        }
    }
    if (others) std::printf("turns %d\\n", turns);
    std::printf("done %d, %lld ticks, %u system calls\\n", bad, (long long)(given - m.cpu.ticks), m.swi);
    return 0;
}
'''


def load_programs(file='arm_programs.txt'):
    """-> {name: (entry, [Segment], [(which, x, value)])}"""
    out = {}
    with open(os.path.join(HERE, file), encoding='utf-8') as f:
        for line in f:
            word, *rest = line.split()
            if word == 'program':
                name = rest[0]
                out[name] = int(rest[1], 16), [], []
            elif word in ('code', 'const', 'data'):
                data = bytes(int(rest[1][1:])) if rest[1][0] == 'z' else bytes.fromhex(rest[1])
                out[name][1].append(flow.Segment(int(rest[0], 16), data, code=word == 'code', constant=word != 'data'))
            elif word == 'result':
                for pair in rest[1:]:
                    x, value = pair.split('=')
                    out[name][2].append((int(rest[0]), int(x), int(value, 16)))
    return out


def recompile(entry, segments, arch=isa.V6K, folder=None, **options):
    program = flow.discover(flow.Image(segments), [(entry & ~1, bool(entry & 1))], arch)
    report = emit_functions.write(program, folder, emit_functions.Options(header='console.h', name='test_program', **options)) if folder else None
    return program, report


def arm_words(address, *words):
    return flow.Segment(address, b''.join(w.to_bytes(4, 'little') for w in words), code=True)


class ArmFunctions(unittest.TestCase):
    def run_it(self, entry, segments, wants, base=0, flags=('-O1',), nowhere=False, others=False, leave_at_calls=False, **options):
        cxx = find_cxx()
        if not cxx:
            self.skipTest('no C++ compiler')
        with tempfile.TemporaryDirectory() as d:
            _, report = recompile(entry, segments, folder=d, **options)
            shift = base - options['start'] if options.get('movable') else 0
            parts = ', '.join(f'{{0x{s.address + shift:x}u, "{s.data.hex()}"}}' for s in segments if any(s.data))
            rows = ', '.join(f'{{{w}, {x}, 0x{v:x}u}}' for w, x, v in wants)
            for name, text in (('console.h', CONSOLE), ('main.cpp', MAIN.replace('OTHERS', str(others).lower()).replace('LEAVE_AT_CALLS', str(leave_at_calls).lower())), (
                    'data.inc', f'static const uint32_t entry = 0x{entry + shift:x}u, base = 0x{base:x}u;\nstatic const bool nowhere = {str(nowhere).lower()};\nstatic const Part parts[] = {{{parts}}};\n'
                                f'static const Want wants[] = {{{rows}}};\n')):
                with open(os.path.join(d, name), 'w', encoding='utf-8') as f:
                    f.write(text)
            exe = os.path.join(d, 't.exe')
            sources = [os.path.join(d, n) for n in ['main.cpp', *report.files]] + [os.path.join(RUNTIME, 'arm', n) for n in ('arm_functions.cpp', 'arm_vfp.cpp')]
            r = subprocess.run(cxx + ['-std=c++20', *flags, '-frounding-math', '-ffp-contract=off', '-I', RUNTIME, '-I', d, *sources, '-o', exe],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-3000:])
            out = subprocess.run([exe], capture_output=True, text=True, timeout=300).stdout.split('\n')
        self.assertTrue(out[-2].startswith('done'), out[-4:])
        self.assertEqual(out[:-3] if others else out[:-2], [])
        if others:
            self.assertGreater(int(out[-3].split()[1]), 50, out[-3])
        return report, out[-2]

    def test_whole_programs(self):
        for name, (entry, segments, wants) in load_programs().items():
            with self.subTest(name):
                self.assertGreater(len(wants), 80)
                report, _ = self.run_it(entry, segments, wants)
                self.assertEqual(report.bad, [])

    def test_long_thumb_functions(self):
        """Switches in functions a branch can't cross, and a loop of 240,000 rounds that is closed by a BL: that is a jump, and must not
        take host stack. No jump may stay open, and nothing is taken for a function that is a place inside one"""
        archs = {'v4t': isa.V4T, 'v5te': isa.V5TE, 'v6k': isa.V6K}
        far = 0
        for name, (entry, segments, wants) in load_programs('arm_far.txt').items():
            with self.subTest(name), tempfile.TemporaryDirectory() as d:
                self.assertGreater(len(wants), 80)
                arch = archs[name.split('-')[1]]
                program, report = recompile(entry, segments, arch=arch, folder=d)
                self.assertEqual((report.bad, report.missing, report.refused, report.written), ([], [], [], []))
                # (one function may be nothing but BX r3: GCC's way to call a pointer on ARMv4T)
                self.assertEqual([(hex(f), hex(a)) for f, a in report.unknown if a != f], [])
                self.assertEqual({why for _, _, why in report.guesses}, {'a table of labels'})
                self.assertLess(len(program.functions), 20)
                far += sum(len(f.far) for f in program.functions.values())
                self.run_it(entry, segments, wants, arch=arch)
        self.assertGreater(far, 40)

    def test_threads_without_stacks_of_their_own(self):
        """leaves=True: another thread's registers come and go at any loop, and nothing changes: not the results, not the time"""
        for name, (entry, segments, wants) in load_programs().items():
            with self.subTest(name):
                _, alone = self.run_it(entry, segments, wants)
                for at_calls in (False, True):
                    _, together = self.run_it(entry, segments, wants, others=True, leave_at_calls=at_calls, leaves=True)
                    self.assertEqual(alone, together)
        # (jumps written as BL, back and forth)
        entry, segments, wants = load_programs('arm_far.txt')['gcc-v5te-O2']
        _, alone = self.run_it(entry, segments, wants, arch=isa.V5TE)
        _, together = self.run_it(entry, segments, wants, arch=isa.V5TE, others=True, leaves=True)
        self.assertEqual(alone, together)

    def test_leaving_at_a_system_call(self):
        """The run ends behind the call, in the right state, with the registers as the system left them; also below another function"""
        code = arm_words(0x1000, 0xE92D4010, 0xE2814001, 0xEB000001, 0xE0800004, 0xE8BD8010,    # push {r4, lr}; add r4, r1, #1; bl f; add r0, r0, r4; pop {r4, pc}
                         0xE1A00001, 0xEF000005, 0xE12FFF1E)                                    # f: mov r0, r1; svc #5; bx lr
        self.run_it(0x1000, [code], [(0, 7, 7 * 3 + 5 + 8)], leaves=True)
        self.run_it(0x1000, [code], [(0, 7, 0x101C)], leaves=True, leave_at_calls=True, nowhere=True)
        program, _ = recompile(0x1000, [code])
        self.assertIn(0x1014, [key[0] for key in program.functions])
        thumb = flow.Segment(0x1000, bytes.fromhex('081c 05df 7047'.replace(' ', '')), code=True)   # movs r0, r1; svc #5; bx lr
        self.run_it(0x1001, [thumb], [(0, 7, 0x1005)], leaves=True, leave_at_calls=True, nowhere=True)

    def test_every_function_is_found(self):
        """The C programs' functions in number, and no path that ends in something else than code"""
        for name, (entry, segments, _) in load_programs().items():
            program, _ = recompile(entry, segments)
            self.assertFalse([f for f in program.functions.values() if f.bad], name)
            self.assertGreaterEqual(len(program.functions), 18, name)
            self.assertGreaterEqual(sum(len(f.tables) for f in program.functions.values()), 2, name)
            code = sum(len(s.data) for s in segments if s.code)
            self.assertGreater(program.bytes_of_code(), 0.8 * code, name)

    def test_a_module_anywhere(self):
        """Code that is loaded somewhere else than it was made for: nothing in it may be a fixed address"""
        words = (0xE92D4010,     # 1000 push {r4, lr}
                 0xE3510002,     #      cmp r1, #2
                 0x908FF101,     #      addls pc, pc, r1, lsl #2
                 0xEA000002,     #      b 1f
                 0xEA000003,     #      b 2f
                 0xEA000003,     #      b 3f
                 0xEA000000,     #      b 1f
                 0xEAFFFFFF,     #      b 1f
                 0xE3A00064,     # 1:   mov r0, #100        1020
                 0xE8BD8010,     # 2:   pop {r4, pc}        1024
                 0xEB000001,     # 3:   bl 4f               1028
                 0xE0800001,     #      add r0, r0, r1
                 0xE8BD8010,     #      pop {r4, pc}
                 0xE59F0004,     # 4:   ldr r0, [pc, #4]    1034 (the word at 1040)
                 0xE08F0000,     #      add r0, pc, r0      (1040 + 8)
                 0xE12FFF1E,     #      bx lr
                 0x00000008)
        base = 0x200000
        address = base + 0x40 + 8
        self.run_it(0x1000, [arm_words(0x1000, *words)], [(7, 0, 7), (7, 1, address + 1), (7, 2, 100), (7, 3, 100)], base=base, movable=True, number=2, start=0x1000)

    def test_a_floating_point_constant_in_a_module(self):
        words = (0xED9F0A01, 0xEE100A10, 0xE12FFF1E, 0x12345678)        # vldr s0, [pc, #4]; vmov r0, s0; bx lr; the constant
        self.run_it(0x1000, [arm_words(0x1000, *words)], [(0, 0, 0x12345678)], base=0x200000, movable=True, number=0, start=0x1000)

    def test_a_system_call_sees_and_changes_the_registers(self):
        words = (0xE0800001,     # add r0, r0, r1
                 0xEF000005,     # svc #5                   (the test's: r0 = r0 * 3 + 5)
                 0xE2800001,     # add r0, r0, #1
                 0xE12FFF1E)     # bx lr
        _, last = self.run_it(0x1000, [arm_words(0x1000, *words)], [(2, 4, 24), (0, 0, 6)])
        self.assertIn('2 system calls', last)

    def test_a_call_under_a_condition(self):
        """When it isn't made, nothing was written back: what changed before it still has to be"""
        words = (0xE1A0C00E, 0xE2800001, 0xE3510000,        # mov r12, lr; add r0, r0, #1; cmp r1, #0
                 0x1B000000, 0xE12FFF1C,                    # blne 1f; bx r12
                 0xE2800064, 0xE12FFF1E)                    # 1: add r0, r0, #100; bx lr
        self.run_it(0x1000, [arm_words(0x1000, *words)], [(5, 0, 6), (5, 1, 106)])

    def test_code_behind_a_call_under_a_condition(self):
        """When it isn't made, what is behind it runs, whatever it looks like"""
        words = (0xE1A0C00E, 0xE3510000, 0x1B000001,        # mov r12, lr; cmp r1, #0; blne 1f
                 0x00800000, 0xE12FFF1C,                    # addeq r0, r0, r0 (behind any other call taken for data); bx r12
                 0xE2800064, 0xE12FFF1E)                    # 1: add r0, r0, #100; bx lr
        program, _ = recompile(0x1000, [arm_words(0x1000, *words)])
        self.assertEqual(program.functions[0x1000, False].lost, set())
        self.run_it(0x1000, [arm_words(0x1000, *words)], [(5, 0, 10), (5, 1, 105)])

    def test_flags_across_calls(self):
        """A flag read after a call through a pointer, and one that a comparison under a condition leaves alone"""
        words = (0xE1A0C00E, 0xE59F3010, 0xE3510000,        # mov r12, lr; ldr r3, =1f; cmp r1, #0
                 0xE12FFF33, 0x02800064, 0xE12FFF1C,        # blx r3; addeq r0, r0, #100; bx r12
                 0xE320F000, 0x1020,
                 0xE2800001, 0xE12FFF1E)                    # 1: add r0, r0, #1; bx lr
        self.run_it(0x1000, [arm_words(0x1000, *words)], [(5, 0, 106), (5, 1, 6)])
        words = (0xE1A0C00E, 0xEB000003,                    # mov r12, lr; bl 1f
                 0x23510000, 0x42800064, 0xE12FFF1C,        # cmpcs r1, #0; addmi r0, r0, #100; bx r12
                 0xE320F000,
                 0xE3500005, 0xE12FFF1E)                    # 1: cmp r0, #5; bx lr
        self.run_it(0x1000, [arm_words(0x1000, *words)], [(3, 0, 103), (7, 1, 7), (7, 0x80000000, 107)])

    def test_time_passes_in_loops(self):
        words = (0xE2511001,     # subs r1, r1, #1
                 0x1AFFFFFD,     # bne back
                 0xE12FFF1E)     # bx lr
        _, last = self.run_it(0x1000, [arm_words(0x1000, *words)], [(3, 100000, 3)])
        self.assertIn(' 200001 ticks', last)

    def test_flags_nobody_reads_are_not_written_back(self):
        words = (0xE3500005,     # cmp r0, #5
                 0xEB000001,     # bl 1f
                 0xE8BD8010,     # pop {r4, pc}
                 0xE1A00000,
                 0xE2800001,     # 1: add r0, r0, #1
                 0xE12FFF1E)     # bx lr
        with tempfile.TemporaryDirectory() as d:
            for exact in (False, True):
                recompile(0x1000, [arm_words(0x1000, *words)], folder=d, exact_flags=exact)
                with open(os.path.join(d, 'code_000.cpp'), encoding='utf-8') as f:
                    # exact_flags: whoever called this function might read them after it
                    self.assertEqual('c->z =' in f.read(), exact)

    def test_a_loader_fills_words_in(self):
        """A word the loader fills in is read while the program runs, never taken from the file"""
        code = arm_words(0x1000, 0xE59F0000, 0xE12FFF1E, 0x12345678)       # ldr r0, [pc]; bx lr; the word
        for patched, folded in ((), True), ((0x1008,), False):
            program = flow.discover(flow.Image([code], patched), [(0x1000, False)], isa.V6K)
            with tempfile.TemporaryDirectory() as d:
                emit_functions.write(program, d, emit_functions.Options(header='console.h'))
                with open(os.path.join(d, 'code_000.cpp'), encoding='utf-8') as f:
                    self.assertEqual('0x12345678u' in f.read(), folded)

    def test_what_is_no_code(self):
        """A trap ends a path like a return; a call to something that is no instruction is no function"""
        code = arm_words(0x1000, 0xE3500000, 0x0A000001,        # cmp r0, #0; beq 1f
                         0xE7F000F0, 0xE320F000,                # udf #0; nop
                         0xE92D4010, 0xEB000001, 0xE8BD8010,    # 1: push {r4, lr}; bl 2f; pop {r4, pc}
                         0, 0xFFFFFFFF)                         # 2: no instruction
        program = flow.discover(flow.Image([code]), [(0x1000, False)], isa.V6K)
        self.assertEqual((set(program.functions), program.without_code), ({(0x1000, False)}, {(0x1020, False)}))
        self.assertFalse(program.functions[0x1000, False].bad)
        with tempfile.TemporaryDirectory() as d:
            emit_functions.write(program, d, emit_functions.Options(header='console.h'))
            with open(os.path.join(d, 'code_000.cpp'), encoding='utf-8') as f:
                text = f.read()
        self.assertIn('ARM_UNDEF(0xe7f000f0u, 0x00001008u)', text)
        self.assertIn('arm_call(c, (0x00001020u))', text)

    def test_a_call_that_never_comes_back(self):
        """Behind it may lie anything: constants the function loads, filler, the next function"""
        code = arm_words(0x1000, 0xE59F0008, 0xEB000003,                    # ldr r0, =0xE1A00001; bl 1f
                         0xE320F000, 0xEAFFFFFE, 0xE1A00001,                # nop; b .; the constant, which looks like code
                         0, 0xE7F000F0)                                     # 1: udf #0
        program = flow.discover(flow.Image([code]), [(0x1000, False)], isa.V6K)
        self.assertFalse([f for f in program.functions.values() if f.bad])
        code = arm_words(0x1000, 0xE59F0000, 0xEB000000, 0xE1A00001,        # ldr r0, =0xE1A00001; bl 1f; the constant
                         0xE7F000F0)                                        # 1: udf #0
        program = flow.discover(flow.Image([code]), [(0x1000, False)], isa.V6K)
        self.assertEqual((set(program.functions[0x1000, False].code), program.functions[0x1000, False].lost), ({0x1000, 0x1004}, {0x1004}))

    def test_a_table_of_labels(self):
        """An interpreter's loop that jumps by a table of its own labels: one function, not one for each"""
        code = arm_words(0x1000, 0xE4D01001, 0xE59F2014, 0xE792F101,        # ldrb r1, [r0], #1; ldr r2, =0x2000; ldr pc, [r2, r1, lsl #2]
                         0xE2833001, 0xEAFFFFFA,                            # 0: add r3, r3, #1; b start
                         0xE2433001, 0xEAFFFFF8,                            # 1: sub r3, r3, #1; b start
                         0xE12FFF1E, 0x2000)                                # 2, 3: bx lr
        table = flow.Segment(0x2000, b''.join(v.to_bytes(4, 'little') for v in (0x100C, 0x1014, 0x101C, 0x101C)))
        program = flow.discover(flow.Image([code, table]), [(0x1000, False)], isa.V6K)
        self.assertEqual({a for a, _ in program.functions}, {0x1000})
        self.assertEqual(program.functions[0x1000, False].tables, {0x1008: [0x100C, 0x1014, 0x101C]})

    def test_a_switch_without_a_limit(self):
        """Its author ruled the other cases out, so there is no comparison; one case leads back"""
        code = arm_words(0x1000, 0xE2800001, 0xE28F1004, 0xE7910100,        # back: add r0, r0, #1; add r1, pc, #4; ldr r0, [r1, r0, lsl #2]
                         0xE081F000, 12, 0xFFFFFFF0, 16,                    # add pc, r1, r0; the table, from 1010
                         0xE3A00001, 0xE12FFF1E)                            # mov r0, #1; bx lr
        program = flow.discover(flow.Image([code]), [(0x1000, False)], isa.V6K)
        self.assertEqual(program.functions[0x1000, False].tables, {0x100C: [0x101C, 0x1000, 0x1020]})
        self.assertEqual(set(program.functions), {(0x1000, False)})

    def test_a_constant_behind_a_call(self):
        """A word like 00xxxxxx right behind a call is no instruction, even if nothing seen so far loads it"""
        code = arm_words(0x1000, 0xEB000002, 0x00200001, 0x00200001, 0, 0xE7F000F0)     # bl 1f; constants; 1: udf
        program = flow.discover(flow.Image([code]), [(0x1000, False)], isa.V6K)
        self.assertEqual(set(program.functions[0x1000, False].code), {0x1000})

    def test_a_jump_into_a_row_of_steps(self):
        """r0 + r1, as a row of eight additions entered further in for fewer (as GCC writes a division)"""
        step = (0xE2800001, 0xE320F000, 0xE320F000)                     # add r0, r0, #1; nop; nop
        words = (0xE2611008, 0xE0811081, 0xE08FF101, 0xE320F000,        # rsb r1, r1, #8; add r1, r1, r1, lsl #1; add pc, pc, r1, lsl #2; nop
                 *step * 8, 0xE12FFF1E)
        program, _ = recompile(0x1000, [arm_words(0x1000, *words)])
        self.assertEqual(program.functions[0x1000, False].tables, {0x1008: list(range(0x1010, 0x1074, 12))})
        self.run_it(0x1000, [arm_words(0x1000, *words)], [(100, n, 100 + n) for n in range(9)])

    def test_a_jump_by_some_bits_of_a_number(self):
        """r0 + (r1 & 56) / 8. newlib's memcpy for ARMv7 copies its last bytes like this: with all three bits set the jump goes
        to the instruction right behind it, before the place where a row of steps counted from 0 begins"""
        words = (0xE2011038, 0xE2611034, 0xE08FF001,                    # and r1, r1, #56; rsb r1, r1, #52; add pc, pc, r1
                 *(0xE2800001, 0xE320F000) * 7, 0xE12FFF1E)             # add r0, r0, #1; nop
        program, _ = recompile(0x1000, [arm_words(0x1000, *words)])
        f = program.functions[0x1000, False]
        self.assertEqual((sorted(f.tables[0x1008]), f.guesses, f.unknown), (list(range(0x100C, 0x1045, 8)), {}, set()))
        self.run_it(0x1000, [arm_words(0x1000, *words)], [(100, n, 100 + (n >> 3 & 7)) for n in (0, 7, 8, 16, 63, 56, 40, 0xFFFFFFC7)])

    def test_a_jump_by_some_bits_reached_another_way(self):
        """The same row, but r2 is 20 on one of two ways: what the bits allow isn't all there is, so every step counts"""
        words = (0xE3510000, 0x0A000014,                                # cmp r1, #0; beq 1060
                 0xE2012038, 0xE262203C, 0xE08FF002,                    # and r2, r1, #56; 100c: rsb r2, r2, #60; add pc, pc, r2
                 *(0xE2800001,) * 17, 0xE12FFF1E, 0xE1A00000,           # add r0, r0, #1 ...; bx lr; nop
                 0xE3A02014, 0xEAFFFFE8)                                # 1060: mov r2, #20; b 100c
        program, _ = recompile(0x1000, [arm_words(0x1000, *words)])
        f = program.functions[0x1000, False]
        self.assertEqual((f.guesses, f.unknown), ({0x1010: 'a jump into a row of steps'}, set()))
        steps = lambda skipped: 100 + (0x1058 - (0x1018 + 60 - skipped)) // 4
        self.run_it(0x1000, [arm_words(0x1000, *words)], [(100, n, steps(n & 56 if n else 20)) for n in (0, 8, 56, 60)])

    def test_some_bits_of_a_number_and_a_table(self):
        """switch (x & 9), where 0 and 1 were sent elsewhere before the jump and nothing is in the table for them: what lies
        there belongs to another switch. Its places are no functions; the jump stays open, and the report says so"""
        words = (0xE2011009, 0xE3510001, 0x9A000004,                    # and r1, r1, #9; cmp r1, #1; bls 1020
                 0xE2411008, 0xE59F2004, 0xE792F101,                    # sub r1, r1, #8; ldr r2, [101c]; ldr pc, [r2, r1, lsl #2]
                 0xE1A00000, 0x00002020,
                 0xE3A00001, 0xEAFFFFFF,                                # 1020: mov r0, #1; b 1028
                 0xE2800001, 0xE2800002, 0xE2800003, 0xE12FFF1E,        # 1028: what the words before the table point into
                 0xE3A00008, 0xE12FFF1E, 0xE3A00009, 0xE12FFF1E)        # 1038, 1040: the two cases
        table = b''.join(v.to_bytes(4, 'little') for v in (0x102C, 0x1030, 0, 0, 0, 0, 0, 0, 0x1038, 0x1040))
        program = flow.discover(flow.Image([arm_words(0x1000, *words), flow.Segment(0x2000, table, constant=True)]), [(0x1000, False)], isa.V6K, pointers=False, gaps=False)
        f = program.functions[0x1000, False]
        self.assertEqual((set(program.functions), f.tables, f.unknown), ({(0x1000, False)}, {}, {0x1014}))

    def test_a_row_of_steps_by_way_of_a_register(self):
        """r0 + r1 in Thumb-2, entered like libgcc's division: adr r2, first; add r1, r2, r1, lsl #2; mov pc, r1"""
        halves = (0xF1C1, 0x0104, 0xA201, 0xEB02, 0x0181, 0x468F,       # rsb r1, r1, #4; adr r2, 100c; add r1, r2, r1, lsl #2; mov pc, r1
                  *(0x3001, 0xBF00) * 4, 0x4770, 0xBF00)                # 100c: adds r0, #1; nop ...; bx lr
        code = [flow.Segment(0x1000, b''.join(h.to_bytes(2, 'little') for h in halves), code=True)]
        f = flow.discover(flow.Image(code), [(0x1000, True)], isa.V7A).functions[0x1000, True]
        self.assertEqual((f.tables, f.unknown), ({0x100A: [0x100C, 0x1010, 0x1014, 0x1018, 0x101C]}, set()))
        self.assertEqual(f.guesses, {0x100A: 'a jump into a row of steps'})
        # as long as libgcc's: 32 steps of 16 bytes, and the return only behind another instruction
        halves = (0xF1C1, 0x0120, 0xA201, 0xEB02, 0x1101, 0x468F, *(0x3001, *(0xBF00,) * 7) * 32, 0x4602, 0x4770)
        code = [flow.Segment(0x1000, b''.join(h.to_bytes(2, 'little') for h in halves), code=True)]
        f = flow.discover(flow.Image(code), [(0x1000, True)], isa.V7A).functions[0x1000, True]
        self.assertEqual((f.tables, f.unknown), ({0x100A: list(range(0x100C, 0x120D, 16))}, set()))

    def test_a_table_branch_past_another_start(self):
        """cmp r0, #3; bhi 1020; tbh [pc, r0, lsl #1]: something calls the first case, so a function begins there, and every case lies behind it"""
        halves = (0x2803, 0xD80D, 0xE8DF, 0xF010, 8, 4, 10, 6,                      # the table's distances, in halfwords from 1008
                  *(h for n in range(4) for h in (0x200A + n, 0x4770)),             # 1010: movs r0, #10 + n; bx lr
                  0x2063, 0x4770, 0xB510, 0xF7FF, 0xFFF3, 0xBD10)                   # 1020: movs r0, #99; bx lr; 1024: push {r4, lr}; bl 1010; pop {r4, pc}
        code = [flow.Segment(0x1000, b''.join(h.to_bytes(2, 'little') for h in halves), code=True), flow.Segment(0x2000, (0x1025).to_bytes(4, 'little'))]
        program, _ = recompile(0x1001, code, arch=isa.V7A)
        f = program.functions[0x1000, True]
        self.assertIn((0x1010, True), program.functions)
        self.assertEqual((sorted(f.cuts[0x1004]), f.unknown), ([(a, True) for a in (0x1010, 0x1014, 0x1018, 0x101C)], set()))
        self.run_it(0x1001, code, [(0, 0, 12), (1, 0, 10), (2, 0, 13), (3, 0, 11), (4, 0, 99)], arch=isa.V7A)

    def test_a_switch_whose_limit_is_in_a_register(self):
        """A number that doesn't fit into the instruction: movw r5, #4; movw r1, #0x2000; cmp r0, r5; bhi 101c; add r0, r0, r0;
        ldrh r0, [r1, r0]; add pc, pc, r0, lsl #2. What follows the table looks like two more entries"""
        words = (0xE3005004, 0xE3021000, 0xE1500005, 0x8A000002, 0xE0800000, 0xE19100B0, 0xE08FF100, 0xE12FFF1E,      # 101c: bx lr
                 *(w for n in range(7) for w in (0xE3A0000A + n, 0xE12FFF1E)))                                      # 1020: mov r0, #10 + n; bx lr
        code = [arm_words(0x1000, *words), flow.Segment(0x2000, b''.join(n.to_bytes(2, 'little') for n in (8, 2, 4, 6, 0, 10, 12, 0)), constant=True)]
        program, _ = recompile(0x1000, code, arch=isa.V7A)
        f = program.functions[0x1000, False]
        self.assertEqual((sorted(f.tables[0x1018]), f.guesses, f.unknown), ([0x1020, 0x1028, 0x1030, 0x1038, 0x1040], {}, set()))
        self.run_it(0x1000, code, [(0, 0, 14), (1, 0, 11), (2, 0, 12), (3, 0, 13), (4, 0, 10), (5, 0, 5)], arch=isa.V7A)

    def test_a_row_of_steps_with_a_false_start_in_it(self):
        """libgcc's division, 32 steps long, in a program where numbers look like pointers into it and other code jumps to one of them, so that
        a function really begins there: the jump still knows every step. If the steps differ, it is another function and the jump stays open"""
        step = (0x3001, *(0xBF00,) * 7)
        for odd in False, True:
            halves = [0xF1C1, 0x0120, 0xA201, 0xEB02, 0x1101, 0x468F, *step * 32, 0x4602, 0x4610, 0x4770, 0xBF00]     # ...; mov r2, r0; mov r0, r2; bx lr
            other = 0x1000 + 2 * len(halves)
            halves += [0xB510, 0xE000 | (0x110C - other - 6) // 2 & 0x7FF]                                         # other: push {r4, lr}; b 110c
            if odd:
                halves[6 + 8 * 20] = 0x4249                                                                         # step 20: rsbs r1, r1, #0
            code = flow.Segment(0x1000, b''.join(h.to_bytes(2, 'little') for h in halves), code=True)
            data = flow.Segment(0x2000, (0x110D).to_bytes(4, 'little') + (0x115D).to_bytes(4, 'little') + (other + 1).to_bytes(4, 'little'))
            program, _ = recompile(0x1001, [code, data], arch=isa.V7A)
            f = program.functions[0x1000, True]
            if odd:
                self.assertEqual((f.tables, f.unknown), ({}, {0x100A}))
                continue
            self.assertIn((0x110C, True), program.functions)
            everywhere = sorted(f.tables[0x100A] + [a for a, _ in f.cuts.get(0x100A, [])])
            self.assertEqual((everywhere, f.unknown), (list(range(0x100C, 0x120D, 16)), set()))
            self.run_it(0x1001, [code, data], [(100, n, 100 + n) for n in range(33)], arch=isa.V7A)

    def test_a_function_in_pieces(self):
        """A number in the data that looks like a pointer into a function: still one function, switch and all"""
        words = (0xE92D4010, 0xEB00000C, 0xE8BD8010,                    # push {r4, lr}; bl 1f; pop {r4, pc}
                 0xE320F000,
                 0xE2400001,                                            # back: sub r0, r0, #1           1010
                 0xE3500002,                                            # middle: cmp r0, #2             1014
                 0x979FF100, 0xE12FFF1E, 0x102C, 0x1010, 0x1030,        # ldrls pc, [pc, r0, lsl #2]; bx lr; the table
                 0xE2800005, 0xE12FFF1E,                                # add r0, r0, #5; bx lr          102c
                 0xE320F000, 0xE320F000,
                 0xE2811001, 0xE3510007, 0x1AFFFFF2, 0xEAFFFFF1)        # 1: add r1, #1; cmp r1, #7; bne middle; b middle
        code = arm_words(0x1000, *words)
        data = flow.Segment(0x2000, (0x1014).to_bytes(4, 'little') + (0x102C).to_bytes(4, 'little'))
        program = flow.discover(flow.Image([code, data]), [(0x1000, False), (0x1010, False)], isa.V6K)
        self.assertEqual({a for a, _ in program.functions}, {0x1000, 0x1010, 0x1014, 0x103C})      # (103c jumps to 1014: that stays one)
        program = flow.discover(flow.Image([arm_words(0x1000, *words[:15]), data]), [(0x1010, False)], isa.V6K)
        self.assertEqual({a for a, _ in program.functions}, {0x1010})
        f = program.functions[0x1010, False]
        self.assertEqual((f.tables, f.unknown, f.doors), ({0x1018: [0x102C, 0x1010, 0x1030]}, set(), {0x1014, 0x102C}))

    def test_a_function_only_a_jump_leads_to(self):
        """Its caller ends in a jump to it, over a third function that only a pointer or the gap between
        them speaks for: it stays a function of its own"""
        words = (0xEB000001, 0xE1A00000, 0xEAFFFFFE,        # bl 1f; nop; b .
                 0xE2800001, 0xEA000003,                    # 1: add r0, r0, #1; b 2f       100c
                 0xE92D4010, 0xE2800002, 0xE8BD8010,        # push {r4, lr}; add r0, r0, #2; pop {r4, pc}       1014
                 0xE320F000,
                 0xE2800064, 0xE12FFF1E)                    # 2: add r0, r0, #100; bx lr    1024
        code = arm_words(0x1000, *words)
        for segments in [code, flow.Segment(0x2000, (0x1014).to_bytes(4, 'little'))], [code]:
            program = flow.discover(flow.Image(segments), [(0x1000, False)], isa.V6K)
            self.assertEqual({a for a, _ in program.functions}, {0x1000, 0x100C, 0x1014, 0x1024})
            self.assertEqual(program.functions[0x100C, False].tails, {0x1010: (0x1024, False)})
        self.run_it(0x100C, [code, arm_words(0x1100, 0)], [(5, 0, 106)])

    def test_whatever_code_goes_to_is_a_function(self):
        """If a step of the finder loses one all the same, the last check puts it back, or names it"""
        code = arm_words(0x1000, 0xE92D4010, 0xEB000001, 0xE8BD8010, 0xE320F000, 0xE2800064, 0xE12FFF1E)
        lost = 0x1010, False

        def join(program, finder, starts, settle):
            del program.functions[lost], program.found_by[lost]
        with unittest.mock.patch.object(flow, '_join', join):
            program = flow.discover(flow.Image([code]), [(0x1000, False)], isa.V6K)
        self.assertEqual((set(program.functions), program.missing), ({(0x1000, False), lost}, {}))
        del program.functions[lost]
        self.assertEqual(flow._missing(program), {lost: [(0x1000, False)]})

    def test_a_switch_in_a_loop(self):
        """GCC loads the table's address once, before the loop: too far back, or not at all on the way from the loop's end"""
        for gap in 2, 40:
            head = (0xE59FC000 | 4 * (gap + 17) - 8,                    # ldr r12, =table
                    *(0xE320F000,) * gap, 0xE3A01000)                   # nop ...; mov r1, #0
            loop = 0x1000 + 4 * len(head)
            words = (*head,
                     0xE3500003, 0x8A00000A, 0xE19C30D0, 0xE08FF103, 0xE320F000,    # 1: cmp r0, #3; bhi d; ldrsb r3, [r12, r0]; add pc, pc, r3, lsl #2; nop
                     0xE2811001, 0xEA000003,                            # case 0: add r1, r1, #1; b next
                     0xE2811A01, 0xEA000001,                            # case 3: add r1, r1, #4096; b next
                     0xE2811C01, 0xE1A00000,                            # case 1: add r1, r1, #256; nop
                     0xE2800002, 0xEAFFFFF2,                            # next (and case 2): add r0, r0, #2; b 1b
                     0xE1A00001, 0xE12FFF1E,                            # d: mov r0, r1; bx lr
                     0x2000)
            self.assertEqual(words[1 + gap + 16], 0x2000)
            table = flow.Segment(0x2000, bytes((0, 4, 6, 2)), constant=True)
            program, _ = recompile(0x1000, [arm_words(0x1000, *words), table])
            f = program.functions[0x1000, False]
            case = loop + 20
            self.assertEqual((f.tables, f.unknown, f.guesses), ({loop + 12: [case, case + 16, case + 24, case + 8]}, set(), {}), gap)
            self.run_it(0x1000, [arm_words(0x1000, *words), table], [(0, 0, 1), (1, 0, 0x1100), (2, 0, 0), (3, 0, 0x1000), (9, 0, 0)])

    def test_a_switch_behind_a_short_multiply(self):
        """SMLABB r3 leaves r4 alone, and r4 holds the table's address (GCC -Os, a switch on two characters)"""
        words = (0xE92D4010, 0xE59F4038, 0xE3A02000, 0xE1030282,            # push {r4, lr}; ldr r4, =table; mov r2, #0; smlabb r3, r2, r2, r0
                 0xE3530003, 0x8A000008, 0xE19430D3, 0xE08FF103, 0xE320F000,    # cmp r3, #3; bhi d; ldrsb r3, [r4, r3]; add pc, pc, r3, lsl #2; nop
                 0xE3A00001, 0xE8BD8010, 0xE3A00002, 0xE8BD8010, 0xE3A00003, 0xE8BD8010,    # mov r0, #1; pop {r4, pc}; and so on
                 0xE3A00063, 0xE8BD8010, 0x2000)                            # d: mov r0, #99; pop {r4, pc}
        table = flow.Segment(0x2000, bytes((4, 0, 2, 0)), constant=True)
        program, _ = recompile(0x1000, [arm_words(0x1000, *words), table])
        f = program.functions[0x1000, False]
        self.assertEqual((f.tables, f.unknown, f.guesses), ({0x101C: [0x1034, 0x1024, 0x102C]}, set(), {}))
        self.run_it(0x1000, [arm_words(0x1000, *words), table], [(0, 0, 3), (1, 0, 1), (2, 0, 2), (3, 0, 1), (9, 0, 99)])

    def test_a_pointer_to_a_function_that_goes_round_for_ever(self):
        """A thread's function: it only leaves through a call that changes to another stack"""
        words = (0xE92D4010, 0xE59F3018, 0xE1A0400D, 0xE12FFF33, 0xE8BD8010,    # push {r4, lr}; ldr r3, =f; mov r4, sp; blx r3; pop {r4, pc}
                 0xE92D4070, 0xE2800001, 0xEB000002, 0xEAFFFFFC,            # f: push {r4-r6, lr}; 1: add r0, r0, #1; bl g; b 1b
                 0x1014, 0,
                 0xE3500005, 0x01A0D004, 0x059FE000, 0xE12FFF1E, 0x1010)    # g: cmp r0, #5; moveq sp, r4; ldreq lr, =0x1010; bx lr
        program, _ = recompile(0x1000, [arm_words(0x1000, *words)])
        self.assertEqual(program.found_by.get((0x1014, False)), 'pointer')
        self.assertEqual(program.refused, set())
        self.run_it(0x1000, [arm_words(0x1000, *words)], [(0, 0, 5)])

    def test_what_looks_like_a_function_and_is_none(self):
        """Left out, and the report says so"""
        words = (0xE59F0000, 0xE12FFF1E, 0x1010, 0xE320F000,                # ldr r0, =0x1010; bx lr
                 0xE92D4010, 0xE3A00007, 0xFFFFFFFF)                        # push {r4, lr}; mov r0, #7; no instruction
        with tempfile.TemporaryDirectory() as d:
            program, report = recompile(0x1000, [arm_words(0x1000, *words)], folder=d)
        self.assertNotIn((0x1010, False), program.functions)
        self.assertEqual(report.refused, [(0x1010, False)])

    def test_a_thread_function_that_saves_its_return_address_late(self):
        """GCC may put something before the PUSH, and ARM code saves LR alone with STR"""
        for begin in ((0xE3A05001, 0xE92D4010), (0xE3A05001, 0xE52DE004), (0xE52DE004, 0xE3A05001)):       # mov r5, #1; push {r4, lr} | str lr, [sp, #-4]!
            words = (0xE92D4030, 0xE59F301C, 0xE1A0400D, 0xE12FFF33, 0xE8BD8030,        # push {r4, r5, lr}; ldr r3, =f; mov r4, sp; blx r3; pop {r4, r5, pc}
                     *begin, 0xE0800005, 0xEB000002, 0xEAFFFFFC,                        # f: ...; 1: add r0, r0, r5; bl g; b 1b
                     0x1014, 0,
                     0xE3500005, 0x01A0D004, 0x059FE000, 0xE12FFF1E, 0x1010)            # g: cmp r0, #5; moveq sp, r4; ldreq lr, =0x1010; bx lr
            program, _ = recompile(0x1000, [arm_words(0x1000, *words)])
            self.assertEqual((program.found_by.get((0x1014, False)), program.refused), ('pointer', set()))
            self.run_it(0x1000, [arm_words(0x1000, *words)], [(0, 0, 5)])

    def test_a_loop_that_never_ends_and_saves_nothing(self):
        """All of it is code, but data can look like that too: left out, and the report says so"""
        words = (0xE59F0000, 0xE12FFF1E, 0x1010, 0xE320F000,                # ldr r0, =0x1010; bx lr
                 0xE3A00007, 0xE2800001, 0xEAFFFFFD)                        # mov r0, #7; 1: add r0, r0, #1; b 1b
        with tempfile.TemporaryDirectory() as d:
            program, report = recompile(0x1000, [arm_words(0x1000, *words)], folder=d)
        self.assertEqual((set(program.functions), report.refused), ({(0x1000, False)}, [(0x1010, False)]))

    def test_a_pointer_to_a_function_that_saves_nothing_and_never_returns(self):
        """A call that never comes back is an end like any other, whatever the function begins with"""
        words = (0xE92D4010, 0xE59F3004, 0xE12FFF33, 0xE8BD8010, 0x1014,    # push {r4, lr}; ldr r3, =f; blx r3; pop {r4, pc}
                 0xE1A0400E, 0xE3A00007, 0xEB000000, 0xFFFFFFFF,            # f: mov r4, lr; mov r0, #7; bl g; no instruction
                 0xE12FFF14)                                                # g: bx r4 (goes back for f)
        program, _ = recompile(0x1000, [arm_words(0x1000, *words)])
        self.assertEqual((program.found_by.get((0x1014, False)), program.refused), ('pointer', set()))
        self.run_it(0x1000, [arm_words(0x1000, *words)], [(0, 0, 7)])

    def test_refused_at_first_and_compiled_later(self):
        """f's last call never comes back, and what lies behind it is known as Thumb code only once another pointer was
        followed. Then f is a function after all, and no longer among what was left out"""
        words = (0xE92D4010, 0xE59F3004, 0xE12FFF33, 0xE8BD8010, 0x1014,    # push {r4, lr}; ldr r3, =f; blx r3; pop {r4, pc}
                 0xE92D4010, 0xE3A00007, 0xEB000001,                        # f: push {r4, lr}; mov r0, #7; bl g
                 0x47702005, 0xFFFFFFFF,                                    # (Thumb) movs r0, #5; bx lr; no instruction
                 0xE8BD4010, 0xE12FFF1E)                                    # g: pop {r4, lr}; bx lr
        segments = [arm_words(0x1000, *words), flow.Segment(0x2000, (0x1021).to_bytes(4, 'little'))]
        image = flow.Image([*segments, flow.Segment(0x3000, bytes.fromhex('00b500bd'), code=True)])             # (push {lr}; pop {pc})
        self.assertEqual(flow.discover(flow.Image(segments[:1]), [(0x1000, False)], isa.V6K).refused, {(0x1014, False)})
        program = flow.discover(image, [(0x1000, False), (0x3000, True)], isa.V6K)
        self.assertEqual((program.found_by.get((0x1014, False)), program.found_by.get((0x1020, True)), program.refused), ('pointer', 'pointer', set()))
        self.assertEqual(program.functions[0x1014, False].lost, {0x101C})

    def test_code_of_the_other_state_behind_a_call(self):
        """Behind a call that never comes back lies a function of the other state: no part of this one"""
        arm_push, thumb_push = 0xE92D4010, 0x2001B510                       # push {r4, lr} | push {r4, lr}; movs r0, #1
        # Thumb, then ARM: f: bl g; ARM: push {r4, lr}; pop {r4, pc}; g (Thumb): b g
        words = (0xF804F000, arm_push, 0xE8BD8010, 0xE7FE)
        f = flow.discover(flow.Image([arm_words(0x1000, *words)]), [(0x1000, True)], isa.V5TE).functions[0x1000, True]
        self.assertEqual((set(f.code), f.lost, f.bad), ({0x1000}, {0x1000}, {}))
        # ARM, then Thumb: f: bl g; Thumb: push {r4, lr}; movs r0, #1; pop {r4, pc}; g (ARM): b g
        words = (0xEB000001, thumb_push, 0x46C0BD10, 0xEAFFFFFE)
        f = flow.discover(flow.Image([arm_words(0x1000, *words)]), [(0x1000, False)], isa.V5TE).functions[0x1000, False]
        self.assertEqual((set(f.code), f.lost, f.bad), ({0x1000}, {0x1000}, {}))
        # ARM code without a PUSH, called from elsewhere: found after the Thumb code that seemed to run on into it
        words = (0xF804F000, 0xE3A00001, 0xE12FFF1E, 0xE7FE,                # f (Thumb): bl g; ARM h: mov r0, #1; bx lr; g (Thumb): b g
                 0xEAFFFFFB)                                                # ARM: b h
        program = flow.discover(flow.Image([arm_words(0x1000, *words)]), [(0x1010, False), (0x1000, True)], isa.V5TE)
        self.assertEqual((set(program.functions[0x1000, True].code), program.functions[0x1000, True].bad), ({0x1000}, {}))
        self.assertIn((0x1004, False), program.functions)
        # The same place named only by a pointer, and the Thumb code there would even make sense
        words = (0xF804F000, 0xE3A00001, 0xE12FFF1E, 0xE7FE,                # f (Thumb): bl g; ARM h: mov r0, #1; bx lr; g (Thumb): b g
                 0xE59F0000, 0xE12FFF1E, 0x1004)                            # ARM: ldr r0, =h; bx lr
        program = flow.discover(flow.Image([arm_words(0x1000, *words)]), [(0x1010, False), (0x1000, True)], isa.V5TE)
        self.assertEqual((set(program.functions[0x1000, True].code), program.found_by.get((0x1004, False))), ({0x1000}, 'pointer'))

    def test_a_false_start_of_the_other_state(self):
        """A number in the data makes a Thumb function in the middle of good ARM code, right behind a call: the ARM code stays whole"""
        words = (0xE92D4010, 0xEB000002, 0xE1A00001, 0xE8BD8010,            # push {r4, lr}; bl g; mov r0, r1 (Thumb: movs r1, r0; b ...); pop {r4, pc}
                 0x47704770, 0xE12FFF1E, 0xE12FFF1E)                        # (Thumb: bx lr); g: bx lr
        segments = [arm_words(0x1000, *words), flow.Segment(0x2000, (0x1009).to_bytes(4, 'little')), flow.Segment(0x3000, bytes.fromhex('00b500bd'), code=True)]
        f = flow.discover(flow.Image(segments), [(0x1000, False), (0x3000, True)], isa.V5TE).functions[0x1000, False]
        self.assertEqual((sorted(f.code), f.lost), ([0x1000, 0x1004, 0x1008, 0x100C], set()))

    def test_an_answer_in_the_flags(self):
        """ARM's helpers for floating point compare and return with the flags set (__aeabi_cdcmpeq): then ADDEQ makes sense behind the call"""
        words = (0xE92D4010, 0xE3A0400A, 0xEB000002, 0x00844001, 0xE1A00004, 0xE8BD8010,        # push {r4, lr}; mov r4, #10; bl eq; addeq r4, r4, r1; mov r0, r4; pop {r4, pc}
                 0xE92D4008, 0xE1500001, 0x03530000, 0xE8BD8008)            # eq: push {r3, lr}; cmp r0, r1; cmpeq r3, #0; pop {r3, pc}
        code = [arm_words(0x1000, *words)]
        # (r3 is 0 at the start, so r0 = r1 decides)
        report, _ = self.run_it(0x1000, code, [(5, 5, 15), (1, 5, 10)])
        self.assertEqual(report.guesses, [])
        # (a function with an instruction of ARMv5TE's in it answers, too: those have no flags to ask about)
        code = [arm_words(0x1000, *words[:6], 0xE92D4008, 0xE1600080, 0xE8BD8008)]              # push {r3, lr}; smulbb r0, r0, r0; pop {r3, pc}
        self.assertEqual(flow.discover(flow.Image(code), [(0x1000, False)], isa.V6K).functions[0x1000, False].lost, {0x1008})

    def test_the_helpers_gcc_reads_tables_with(self):
        """Old Thumb code: the number is in r0, the helper copies LR before it reads the table behind its own call
        (libgcc's __gnu_thumb1_case_uqi, _uhi and _si do; these three are written for the test)"""
        cases = (0xBD10200A, 0xBD102014, 0xBD10201E, 0xBD102028, 0xBD102063)            # movs r0, #10; pop {r4, pc}; 20; 30; 40; 99
        by_bytes = (0x2803B510, 0xF000D80B, 0x0402F80D, 0x200A0806, 0x2014BD10, 0x201EBD10, 0x2028BD10, 0x2063BD10, 0x46C0BD10,     # push {r4, lr}; cmp r0, #3; bhi; bl h; .byte ...
                    0x4671468C, 0x00490849, 0x00495C09, 0x4661448E, 0x00004770)         # h: mov r12, r1; mov r1, lr; lsrs; lsls r1, r1, #1; ldrb r1, [r1, r0]; lsls; add lr, r1; mov r1, r12; bx lr
        by_halves = (0x2803B510, 0xF000D80D, 0x0004F80F, 0x00080006, 0x200A000A, 0x2014BD10, 0x201EBD10, 0x2028BD10, 0x2063BD10, 0x46C0BD10,
                     0x4671B403, 0x00400849, 0x5A090049, 0x448E0049, 0x4770BC03)        # h: push {r0, r1}; ...; ldrh r1, [r1, r0]; ...; pop {r0, r1}; bx lr
        by_words = (0x2803B510, 0x46C0D812, 0xF812F000, 0x10, 0x14, 0x18, 0x1C, *cases,
                    0x4671B403, 0x08891C89, 0x00890080, 0x18405808, 0xBC034686, 0x000046F7)         # h: ...; ldr r0, [r1, r0]; adds r0, r0, r1; mov lr, r0; pop {r0, r1}; mov pc, lr
        for words, call, first in ((by_bytes, 0x1006, 0x100E), (by_halves, 0x1006, 0x1012), (by_words, 0x1008, 0x101C)):
            code = [arm_words(0x1000, *words)]
            f = flow.discover(flow.Image(code), [(0x1000, True)], isa.V4T).functions[0x1000, True]
            self.assertEqual((f.tables, f.unknown, f.guesses, f.bad), ({call: [first, first + 4, first + 8, first + 12]}, set(), {}, {}))
            self.run_it(0x1001, code, [(0, 7, 10), (1, 7, 20), (2, 7, 30), (3, 7, 40), (4, 7, 99), (0xFFFFFFFF, 7, 99)])
        # A far jump to the default case is a call, and the way through it is followed first
        far = (0x2803B510, 0xF000D901, 0xF000F80C, 0x0402F80D, 0x200A0806, *by_bytes[4:])       # push {r4, lr}; cmp r0, #3; bls 1f; bl 9f; 1: bl h; .byte ...
        f = flow.discover(flow.Image([arm_words(0x1000, *far)]), [(0x1000, True)], isa.V4T).functions[0x1000, True]
        self.assertEqual((f.tables, f.unknown), ({0x100A: [0x1012, 0x1016, 0x101A, 0x101E]}, set()))
        # Without the comparison nobody knows how long the table is: said, not passed over
        words = (0x46C0B510, 0xF00046C0, *by_bytes[2:])                     # (nop; nop in place of cmp, bhi)
        with tempfile.TemporaryDirectory() as d:
            program, report = recompile(0x1001, [arm_words(0x1000, *words)], arch=isa.V4T, folder=d)
        self.assertEqual((program.functions[0x1000, True].tables, report.unknown), ({}, [(0x1000, 0x1006)]))

    def test_a_switch_that_is_not_understood(self):
        """The table's address is one of two: no row of steps, no switch, but an open jump that the report names"""
        words = (0xE59FC030, 0xE3510000, 0x159FC02C,                    # ldr r12, =table; cmp r1, #0; ldrne r12, =other
                 0xE3500001, 0x8A000006, 0xE19C30D0, 0xE08FF103, 0xE320F000,    # cmp r0, #1; bhi d; ldrsb r3, [r12, r0]; add pc, pc, r3, lsl #2; nop
                 0xE3A0000A, 0xE12FFF1E, 0xE3A00014, 0xE12FFF1E,        # mov r0, #10; bx lr; mov r0, #20; bx lr       1020 1028
                 0xE3A0001E, 0xE12FFF1E,                                # d: mov r0, #30; bx lr
                 0x2000, 0x2002)
        segments = [arm_words(0x1000, *words), flow.Segment(0x2000, bytes((0, 2, 2, 0)), constant=True)]
        with tempfile.TemporaryDirectory() as d:
            program, report = recompile(0x1000, segments, folder=d)
        self.assertEqual((program.functions[0x1000, False].tables, report.unknown), ({}, [(0x1000, 0x1018)]))
        self.run_it(0x1000, segments, [(5, 0, 30)])

    def test_a_loop_closed_by_a_call(self):
        """Old Thumb code jumps far with BL. Such a place gives back the stack its function took, or loses LR and never returns to it"""
        halves = (0xB510, 0x2300,                                           # 1000: push {r4, lr}; movs r3, #0
                  0x3303, 0x3901, 0xD001, 0xF7FF, 0xFFFB,                   # 1004: 1: adds r3, #3; subs r1, #1; beq 2f; bl 1b
                  0x1C18, 0xF000, 0xF801, 0x46C0,                           # 100e: 2: adds r0, r3, #0; bl 3f; nop
                  0xBC10, 0xBC02, 0x4708)                                   # 1016: 3: pop {r4}; pop {r1}; bx r1
        code = [flow.Segment(0x1000, b''.join(h.to_bytes(2, 'little') for h in halves), code=True)]
        program, _ = recompile(0x1001, code, arch=isa.V4T)
        f = program.functions[0x1000, True]
        self.assertEqual((set(program.functions), f.far, f.calls, f.unknown), ({(0x1000, True)}, {0x100A, 0x1010}, {}, set()))
        _, last = self.run_it(0x1001, code, [(0, n, 3 * n) for n in (1, 2, 200000)], arch=isa.V5TE, flags=('-O0',))
        # A loop that never ends gives nothing back, but it loses LR: push {r4, lr}; 1: adds r0, #1; bl 1b
        f = flow.discover(flow.Image([arm_words(0x1000, 0x3001B510, 0xFFFDF7FF)]), [(0x1000, True)], isa.V4T).functions[0x1000, True]
        self.assertEqual((set(f.code), f.far), ({0x1000, 0x1002, 0x1004}, {0x1004}))
        # Registers and flags are the same behind such a jump: cmp r0, #3; bhi 9f; bl 1f; 1: bl h, with h and its table as in test_the_helpers_gcc_reads_tables_with
        words = (0x2803B510, 0xF000D80D, 0xF000F800, 0x0402F80D, 0x200A0806, 0x2014BD10, 0x201EBD10, 0x2028BD10, 0x2063BD10, 0x46C0BD10,
                 0x4671468C, 0x00490849, 0x00495C09, 0x4661448E, 0x00004770)
        f = flow.discover(flow.Image([arm_words(0x1000, *words)]), [(0x1000, True)], isa.V4T).functions[0x1000, True]
        self.assertEqual((f.far, f.tables, f.unknown), ({0x1006}, {0x100A: [0x1012, 0x1016, 0x101A, 0x101E]}, set()))
        # cmp r0, #3; bls 1f; bl x; 1: lsls r0, r0, #2; ldr r1, =table; ldr r1, [r1, r0]; mov pc, r1. x never comes back, but nothing says so
        words = (0x2803B510, 0xF000D901, 0x0080F817, 0x58094901, 0x46C0468F, 0x1018, 0x1028, 0x102C, 0x1030, 0x1034,
                 0xBD10200A, 0xBD102014, 0xBD10201E, 0xBD102028, 0x46C0E7FE)
        f = flow.discover(flow.Image([arm_words(0x1000, *words)]), [(0x1000, True)], isa.V4T).functions[0x1000, True]
        self.assertEqual((f.calls, f.tables, f.unknown), ({0x1006: (0x1038, True)}, {0x1010: [0x1028, 0x102C, 0x1030, 0x1034]}, set()))
        # What gives nothing back is a call: a function that returns to LR; a veneer that brings its own way on; one that keeps LR elsewhere;
        # one that calls what never comes back without having saved LR, but returns another way
        for body in ((0x1C40, 0x4770), (0xB403, 0x4801, 0x9001, 0xBD01, 0x1021, 0), (0x4673, 0xF000, 0xF801, 0x4718, 0x4770),
                     (0x2800, 0xD001, 0xF000, 0xF801, 0x4770, 0xE7FE)):
            halves = (0xB510, 0xF000, 0xF803, 0xBD10, 0x46C0, 0x46C0, *body)        # push {r4, lr}; bl 100c; pop {r4, pc}; nop; nop
            program, _ = recompile(0x1001, [flow.Segment(0x1000, b''.join(h.to_bytes(2, 'little') for h in halves), code=True)], arch=isa.V4T)
            self.assertEqual((program.functions[0x1000, True].far, program.functions[0x1000, True].calls), (set(), {0x1002: (0x100C, True)}), body)

    def test_the_first_number_is_no_address_of_an_instruction(self):
        """ARM code that loads a number pointing between two instructions, before the finder has asked about any other"""
        for number in 0x1010, 0x1011, 0x1012, 0x1016:
            words = (0xE92D4010, 0xE59F0000, 0xE8BD8010, number,            # push {r4, lr}; ldr r0, =number; pop {r4, pc}
                     0xE92D4010, 0xE3A00001, 0xE8BD8010)                    # push {r4, lr}; mov r0, #1; pop {r4, pc}
            program, _ = recompile(0x1000, [arm_words(0x1000, *words)])
            self.assertEqual((set(program.functions), program.refused), ({(0x1000, False), (0x1010, False)}, set()), hex(number))
        # What was found out about the number before it (a loop that never ends) says nothing about this one
        words = (0xE59F0004, 0xE59F1004, 0xE12FFF1E, 0x1014, 0x1022,        # ldr r0, =1014; ldr r1, =1022; bx lr
                 0xE3A00007, 0xE2800001, 0xEAFFFFFD, 0xE12FFF1E)            # 1014: mov r0, #7; 1: add r0, r0, #1; b 1b; bx lr
        program = flow.discover(flow.Image([arm_words(0x1000, *words)]), [(0x1000, False)], isa.V6K, gaps=False)
        self.assertEqual(program.refused, {(0x1014, False)})

    def test_a_row_of_steps_by_way_of_a_register_in_arm_code(self):
        """r0 + r1, entered like libgcc's division: add r2, pc, #4; add r1, r2, r1, lsl #2; mov pc, r1"""
        words = (0xE2611004, 0xE28F2004, 0xE0821101, 0xE1A0F001, *(0xE2800001,) * 4, 0xE12FFF1E)      # rsb r1, r1, #4; ...; add r0, r0, #1 ...; bx lr
        f = flow.discover(flow.Image([arm_words(0x1000, *words)]), [(0x1000, False)], isa.V6K).functions[0x1000, False]
        self.assertEqual((f.tables, f.unknown), ({0x100C: [0x1010, 0x1014, 0x1018, 0x101C, 0x1020]}, set()))
        self.assertEqual(f.guesses, {0x100C: 'a jump into a row of steps'})
        self.run_it(0x1000, [arm_words(0x1000, *words)], [(100, n, 100 + n) for n in range(5)])

    def test_a_copy_of_the_number_is_compared(self):
        """GCC -Os for Thumb: movs r0, r1; cmp r1, #3; bhi 9f; bl helper. The helper's number is in r0, and r1 = r0. ADDS r0, r1, #0 copies too"""
        for copy in 0x0008, 0x1C08:
            halves = (0xB510, copy, 0x2903, 0xD80B, 0xF000, 0xF80D, 0x0402, 0x0806,       # push {r4, lr}; copy; cmp r1, #3; bhi; bl h; .byte ...
                      0x200A, 0xBD10, 0x2014, 0xBD10, 0x201E, 0xBD10, 0x2028, 0xBD10,        # 1010: movs r0, #10; pop {r4, pc} ...
                      0x2063, 0xBD10,                                       # 1020: movs r0, #99; pop {r4, pc}
                      0x46C0, 0x46C0,
                      0x468C, 0x4671, 0x0849, 0x0049, 0x5C09, 0x0049, 0x448E, 0x4661, 0x4770)      # 1028: h, as above
            code = [flow.Segment(0x1000, b''.join(h.to_bytes(2, 'little') for h in halves), code=True)]
            program, _ = recompile(0x1001, code, arch=isa.V4T)
            f = program.functions[0x1000, True]
            self.assertEqual((f.tables, f.unknown), ({0x1008: [0x1010, 0x1014, 0x1018, 0x101C]}, set()))
            self.run_it(0x1001, code, [(7, 0, 10), (7, 1, 20), (7, 2, 30), (7, 3, 40), (0, 4, 99)], arch=isa.V5TE)

    def test_a_table_of_labels_is_not_another_switchs_table(self):
        """The first jump's table is out of reach (its address is one of two). The second one's lies there for all to see, and its places
        are followed, but nothing says that it is the first one's: that jump stays open, and the report names it"""
        words = (0xE59F3044, 0xE3510000, 0x159F3040,                        # ldr r3, =2100; cmp r1, #0; ldrne r3, =2200
                 0xE3510009, 0x0A000000, 0xE793F100,                        # cmp r1, #9; beq 1018; ldr pc, [r3, r0, lsl #2]
                 0xE3500003, 0x979FF100, 0xE12FFF1E,                        # 1018: cmp r0, #3; ldrls pc, [pc, r0, lsl #2]; bx lr
                 0x1034, 0x1038, 0x103C, 0x1040,                            # 1024
                 0xE2800001, 0xE2800001, 0xE2800001, 0xE2800001, 0xE12FFF1E,     # 1034: add r0, r0, #1 ...; bx lr
                 0xE320F000, 0x2100, 0x2200)
        with tempfile.TemporaryDirectory() as d:
            _, report = recompile(0x1000, [arm_words(0x1000, *words)], folder=d)
        self.assertEqual((report.unknown, report.guesses), ([(0x1000, 0x1014)], [(0x1000, 0x1014, 'a table of labels')]))
        self.run_it(0x1000, [arm_words(0x1000, *words)], [(0, 9, 4), (3, 9, 4), (4, 9, 4)])

    def test_a_return_by_way_of_a_register(self):
        """POP {r1}; BX r1 is how code for ARMv4T returns to either state. 200,000 such calls in a loop take no host stack, and none is an open jump"""
        halves = (0xB510, 0x000C, 0x2000,                                   # push {r4, lr}; movs r4, r1; movs r0, #0
                  0xF000, 0xF805, 0x3C01, 0xD1FB, 0xBC10, 0xBC02, 0x4708,   # 1006: 1: bl f; subs r4, #1; bne 1b; pop {r4}; pop {r1}; bx r1
                  0xB500, 0x3001, 0xBC02, 0x4708)                           # 1014 f: push {lr}; adds r0, #1; pop {r1}; bx r1
        code = [flow.Segment(0x1000, b''.join(h.to_bytes(2, 'little') for h in halves), code=True)]
        report, _ = self.run_it(0x1001, code, [(0, 1, 1), (0, 200000, 200000)], arch=isa.V4T, flags=('-O0',))
        self.assertEqual((report.functions, report.unknown), (2, []))

    def test_flags_behind_a_call_that_comes_back_after_all(self):
        """Taken for one that never does. The place behind it is reached another way too, so the run goes on there, and reads the flags
        the function left"""
        for eq, answer in (((0xE050C001, 0xE12FFF1E), 15), ((0xE030C001, 0xE12FFF1E), 15),      # eq: subs r12, r0, r1 | eors r12, r0, r1; bx lr
                           ((0xE1500001, 0x03A02001, 0xE12FFF1E), 15)):                         # cmp r0, r1; moveq r2, #1; bx lr
            words = (0xE92D4010, 0xE3A0400A, 0xE3510001, 0x0A000000, 0xEB000002,                # push {r4, lr}; mov r4, #10; cmp r1, #1; beq 1f; bl eq
                     0x00844001, 0xE1A00004, 0xE8BD8010, *eq)                                   # 1: addeq r4, r4, r1; mov r0, r4; pop {r4, pc}
            report, _ = self.run_it(0x1000, [arm_words(0x1000, *words)], [(5, 5, answer), (9, 5, 10), (7, 1, 11), (0, 0, 10)])
            self.assertEqual(report.guesses, [(0x1000, 0x1010, 'a call that never comes back')])

    def test_a_variable_beside_the_code(self):
        """A program in ordinary memory may write among its code. What it writes by a fixed address isn't read ahead of time, and the report names it"""
        words = (0xE28F2010, 0xE5820000, 0xE59F0008, 0xE5823004, 0xE59F1004, 0xE12FFF1E,        # adr r2, var; str r0, [r2]; ldr r0, var; str r3, [r2, #4]; ldr r1, ...; bx lr
                 77, 78, 79)
        report, _ = self.run_it(0x1000, [arm_words(0x1000, *words)], [(5, 0, 5), (123456, 1, 123456)])
        self.assertEqual(report.written, [(0x1018, 0x1004), (0x101C, 0x100C)])
        with tempfile.TemporaryDirectory() as d:        # (data that isn't constant anyway is no news)
            _, report = recompile(0x1000, [flow.Segment(0x1000, arm_words(0x1000, *words).data, code=True, constant=False)], folder=d)
        self.assertEqual(report.written, [])
        # A pointer kept there: the place it had in the file is no longer the only one the jump can go to
        words = (0xE59F2010, 0xE28F3010, 0xE3500005, 0x05832000, 0xE59F3004, 0xE12FFF13, 0x1024, 0x1024,       # ldr r2, =b (1024); adr r3, var; cmp r0, #5; streq r2, [r3]; ldr r3, var; bx r3
                 0xE1A00000, 0xE3A00002, 0xE12FFF1E)
        report, _ = self.run_it(0x1000, [arm_words(0x1000, *words)], [(5, 0, 2), (1, 0, 2)])
        self.assertEqual(report.written, [(0x101C, 0x100C)])

    def test_every_way_to_write_a_variable(self):
        """... by a fixed address, as far as one function's registers tell it. r2 and r3 hold the variable's address, r12 is 0"""
        for name, words, where in (
                ('str r0, var', (0xE58F0000,), (0,)), ('strb r0, var + 5', (0xE5CF0005,), (4,)),
                ('strd r0, [r2]', (0xE1C200F0,), (0, 4)), ('strd r0, [r3, r12]', (0xE18300FC,), (0, 4)),
                ('strd r0, [r2], #8; strd r0, [r2]', (0xE0C200F8, 0xE1C200F0), (0, 4, 8, 12)),
                ('swp r0, r1, [r2]', (0xE1020091,), (0,)), ('strex r0, r1, [r2]', (0xE1820F91,), (0,)),
                ('mov r12, #1; str r0, [r3, r12, lsl #2]', (0xE3A0C001, 0xE783010C), (4,)),
                ('str r0, [r2], #4; the same', (0xE4820004, 0xE4820004), (0, 4)), ('str r0, [r2, #4]!; the same', (0xE5A20004, 0xE5A20004), (4, 8)),
                ('mov r12, #1; str r0, [r2], r12, lsl #2; strb r0, [r2]', (0xE3A0C001, 0xE682010C, 0xE5C20000), (0, 4)),
                ('stmia r2!, {r0, r1}; str r0, [r2]', (0xE8A20003, 0xE5820000), (0, 4, 8)), ('stmib r2, {r0, r1}', (0xE9820003,), (4, 8)),
                ('add r2, r2, #8; stmda r2, {r0, r1}', (0xE2822008, 0xE8020003), (4, 8)),
                ('add r2, r2, #8; stmdb r2!, {r0}; str r0, [r2, #-4]', (0xE2822008, 0xE9220001, 0xE5020004), (0, 4)),
                ('mov r3, sp; add sp, r2, #8; push {r0}; mov sp, r3', (0xE1A0300D, 0xE282D008, 0xE52D0004, 0xE1A0D003), (4,)),
                ('vstr d0, [r2, #8]', (0xED820B02,), (8, 12)), ('vstmia r2!, {s0}; vstmia r2, {s0}', (0xECA20A01, 0xEC820A01), (0, 4)),
                ('ldmia r2!, {r0, r1}; str r0, [r2]', (0xE8B20003, 0xE5820000), (8,)), ('ldr r0, [r2], #8; str r0, [r2]', (0xE4920008, 0xE5820000), (8,)),
                ('strne r0, [r2]', (0x15820000,), (0,)), ('ldr r0, [r2]', (0xE5920000,), ()), ('str r0, [r2, r1]', (0xE7820001,), ())):
            with self.subTest(name):
                var = 0x1010 + 4 * len(words)
                code = arm_words(0x1000, 0xE28F2000 | var - 0x1008, 0xE1A03002, 0xE3A0C000, *words, 0xE12FFF1E, *[77] * 6)
                program = flow.discover(flow.Image([code]), [(0x1000, False)], isa.V6K, pointers=False, gaps=False)
                self.assertEqual({a - var for a in program.written}, set(where))
        # ... and what is read there afterwards is what was written
        for name, *words in (('str r0, var; ldr r0, var; bx lr', 0xE58F0004, 0xE59F0000, 0xE12FFF1E, 77),
                             ('adr r2, var; swp r3, r0, [r2]; ldr r0, var; bx lr', 0xE28F2008, 0xE1023090, 0xE59F0000, 0xE12FFF1E, 77),
                             ('adr r2, var; mov r3, #1; str r0, [r2, r3, lsl #2]; ldr r0, var + 4; bx lr', 0xE28F200C, 0xE3A03001, 0xE7820103, 0xE59F0004, 0xE12FFF1E, 77, 78),
                             ('adr r2, var; strd r0, [r2]; ldr r0, var; bx lr', 0xE28F2008, 0xE1C200F0, 0xE59F0000, 0xE12FFF1E, 77, 78)):
            with self.subTest(name):
                self.run_it(0x1000, [arm_words(0x1000, *words)], [(5, 0, 5), (123456, 1, 123456)])

    def test_writes_with_thumb2_exclusives_and_neon(self):
        """Thumb-2's STREX has an offset of its own; NEON's VST1-4 write as many bytes as their registers hold, and may move the base"""
        # adr r2, var; strex r1, r0, [r2, #8]; bx lr; nop; var (1008)
        halves = (0xA201, 0xE842, 0x0102, 0x4770, *(77, 0) * 6)
        code = [flow.Segment(0x1000, b''.join(h.to_bytes(2, 'little') for h in halves), code=True)]
        program = flow.discover(flow.Image(code), [(0x1000, True)], isa.V7A, pointers=False, gaps=False)
        self.assertEqual({a - 0x1008 for a in program.written}, {8})
        for name, words, where in (
                ('vst1.32 {d0}, [r2]', (0xF402078F,), (0, 4)),
                ('vst1.8 {d0, d1}, [r2]!; str r0, [r2]', (0xF4020A0D, 0xE5820000), (0, 4, 8, 12, 16)),
                ('mov r12, #4; vst1.32 {d0[1]}, [r2], r12; str r0, [r2]', (0xE3A0C004, 0xF482088C, 0xE5820000), (0, 4)),
                ('vld1.32 {d0}, [r2]', (0xF422078F,), ())):
            with self.subTest(name):
                var = 0x1010 + 4 * len(words)
                code = arm_words(0x1000, 0xE28F2000 | var - 0x1008, 0xE1A03002, 0xE3A0C000, *words, 0xE12FFF1E, *[77] * 6)
                program = flow.discover(flow.Image([code]), [(0x1000, False)], isa.V7A, pointers=False, gaps=False)
                self.assertEqual({a - var for a in program.written}, set(where))

    def test_a_thumb_function_that_ends_in_a_tail_call_or_abort(self):
        """ldr r3, =g; bx r3 on one way, bl abort on the other: a function, which may come back, not a piece of its caller's"""
        halves = (0xB510, 0xF000, 0xF803, 0x3001, 0xBD10, 0x46C0,          # push {r4, lr}; bl f; adds r0, #1; pop {r4, pc}; nop
                  0x2800, 0xD001, 0x4B02, 0x4718,                          # f (100c): cmp r0, #0; beq 1f; ldr r3, =g; bx r3
                  0xF000, 0xF800, 0xE7FE, 0x46C0,                          # 1: bl abort; abort (1018): b .; nop
                  0x1021, 0x0000, 0x300A, 0x4770)                          # =g; g (1020): adds r0, #10; bx lr
        code = [flow.Segment(0x1000, b''.join(h.to_bytes(2, 'little') for h in halves), code=True)]
        for arch in isa.V4T, isa.V6K:               # (both without Thumb-2's long branch; on v4T POP {pc} doesn't leave Thumb, so only v6K is run)
            program = flow.discover(flow.Image(code), [(0x1000, True)], arch)
            self.assertEqual(program.functions[0x1000, True].far, set())
            self.assertIn(0x1006, program.functions[0x1000, True].code)
        self.run_it(0x1001, code, [(5, 0, 16), (1, 0, 12)], arch=isa.V6K)

    def test_flags_behind_a_call_through_a_pointer(self):
        """The function called through a pointer answers in the flags, and the code behind the call reads them (hand-written)"""
        for call in ((0xE12FFF33,), (0xE1A0E00F, 0xE12FFF13)):           # blx r3 | mov lr, pc; bx r3
            with self.subTest(len(call)):
                words = (0xE92D4010, 0xE59F3010, *call,                 # push {r4, lr}; ldr r3, =1f; (the call)
                         0x02800064, 0xE8BD8010,                        # addeq r0, r0, #100; pop {r4, pc}
                         *(0xE320F000,) * (3 - len(call)), 0x1020,      # nop ...; =1f (101c)
                         0xE3500005, 0xE12FFF1E)                        # 1 (1020): cmp r0, #5; bx lr
                self.run_it(0x1000, [arm_words(0x1000, *words)], [(5, 0, 105), (7, 0, 7)])

    @staticmethod
    def settled(code, entries, arch=isa.V6K):
        """discover + emit_functions' flags across functions, as write() does -> {key: _Function}"""
        program = flow.discover(flow.Image(code), entries, arch)
        options = emit_functions.Options(header='x.h')
        functions = {key: emit_functions._Function(program.functions[key], program, options, program.functions)
                     for key in sorted(program.functions)}
        emit_functions._settle_flags(functions)
        return functions

    def test_no_flags_kept_for_a_pointer_call_above_a_lost_call(self):
        """newlib's exit(): `blx r3` (the cleanup hook), then `bl _exit`, which never comes back. The guess behind the lost call
        (all flags read, should it come back) is no flag that code reads behind the pointer call: no function keeps flags for it"""
        words = (0xE92D4010, 0xE1A04000, 0xE59F300C, 0xE12FFF33,      # push {r4, lr}; mov r4, r0; ldr r3, =h; blx r3
                 0xE1A00004, 0xEB000002, 0xFFFFFFFF, 0x1020,           # mov r0, r4; bl g; no instruction; =h (101c)
                 0xE12FFF1E, 0xE12FFF1E)                               # h (1020): bx lr; g (1024): bx lr
        functions = self.settled([arm_words(0x1000, *words)], [(0x1000, False)])
        self.assertEqual(functions[0x1000, False].f.lost, {0x1014})
        self.assertIn((0x1020, False), functions)
        # (the guess itself stays: only g keeps all flags, in case it comes back to the code behind its call)
        self.assertEqual({key: w.saved_flags for key, w in functions.items() if w.saved_flags},
                         {(0x1024, False): emit_functions.ALL_FLAGS})
        self.assertEqual({key: w.real_saved for key, w in functions.items() if w.real_saved}, {})

    def test_no_flags_kept_for_a_direct_call_to_no_function(self):
        """A BL to an address that is none of the functions (outside the image), flags read behind it: no function is told"""
        words = (0xE92D4010, 0xEB001BFD, 0x02800064, 0xE8BD8010)      # push {r4, lr}; bl 0x8000; addeq r0, r0, #100; pop {r4, pc}
        functions = self.settled([arm_words(0x1000, *words)], [(0x1000, False)])
        self.assertEqual(functions[0x1000, False].f.calls.get(0x1004), (0x8000, False))
        self.assertEqual(functions[0x1000, False].saved_flags, 0)

    def test_a_thumb_piece_that_calls_before_its_tail_call(self):
        """bl abort, then ldr r3, =g; bx r3: LR is gone by then, so that tail call doesn't go back to the caller: still a piece"""
        halves = (0xB510, 0xF000, 0xF803, 0x3001, 0xBD10, 0x46C0,          # push {r4, lr}; bl 1f; adds r0, #1; pop {r4, pc}; nop
                  0xF000, 0xF804, 0x4B02, 0x4718, 0x46C0, 0x46C0,          # 1 (100c): bl abort; ldr r3, =g; bx r3; nop; nop
                  0xE7FE, 0x46C0, 0x1021, 0x0000, 0x300A, 0x4770)          # abort (1018): b .; nop; =g; g (1020): adds r0, #10; bx lr
        code = [flow.Segment(0x1000, b''.join(h.to_bytes(2, 'little') for h in halves), code=True)]
        program = flow.discover(flow.Image(code), [(0x1000, True)], isa.V6K)
        self.assertEqual(program.functions[0x1000, True].far, {0x1002})

    def test_a_wrong_guess_about_a_call(self):
        """Taken for one that never comes back, but it does: the run ends behind it, and goes on nowhere else"""
        words = (0xE92D4010, 0xE3500005, 0x0A000003,                    # push {r4, lr}; cmp r0, #5; beq 1f
                 0xEB000006, 0x00811001, 0xE3A00007, 0xE8BD8010,        # bl 2f; addeq r1, r1, r1; mov r0, #7; pop {r4, pc}
                 0xE3A00063, 0xE8BD8010, 0xE1A00000, 0xE1A00000,        # 1: mov r0, #99; pop {r4, pc}
                 0xE12FFF1E)                                            # 2: bx lr
        code = [arm_words(0x1000, *words)]
        report, _ = self.run_it(0x1000, code, [(0, 0, 0x1010)], nowhere=True)
        self.assertEqual(report.guesses, [(0x1000, 0x100C, 'a call that never comes back')])
        self.run_it(0x1000, code, [(5, 0, 99)])
        program = flow.discover(flow.Image(code), [(0x1000, False), (0x1010, False)], isa.V6K)      # (what --missed does)
        self.assertEqual(program.functions[0x1000, False].falls, {0x100C: (0x1010, False)})
        self.assertFalse(program.functions[0x1000, False].guesses)

    def test_a_pointer_to_a_function_that_never_returns(self):
        """Only its address is known, and it ends in a call that never comes back: still a function"""
        words = (0xE92D4010, 0xE59F3004, 0xE12FFF33, 0xE8BD8010, 0x1014,    # push {r4, lr}; ldr r3, =f; blx r3; pop {r4, pc}
                 0xE92D4010, 0xE3A00007, 0xEB000000, 0xFFFFFFFF,            # f: push {r4, lr}; mov r0, #7; bl g; no instruction
                 0xE8BD4010, 0xE12FFF1E)                                    # g: pop {r4, lr}; bx lr (goes back for f)
        program, _ = recompile(0x1000, [arm_words(0x1000, *words)])
        self.assertEqual(program.found_by.get((0x1014, False)), 'pointer')
        self.assertEqual(program.functions[0x1014, False].lost, {0x101C})
        self.run_it(0x1000, [arm_words(0x1000, *words)], [(0, 0, 7)])

    def test_a_branch_to_no_instruction(self):
        words = (0xE3500000, 0x0A000001, 0xE3A00001, 0xE12FFF1E, 0xFFFFFFFF)       # cmp r0, #0; beq 1f; mov r0, #1; bx lr; 1: no instruction
        report, _ = self.run_it(0x1000, [arm_words(0x1000, *words)], [(5, 0, 1)])
        self.assertEqual(report.bad, [(0x1000, 0x1010, 'no instruction')])
        self.run_it(0x1000, [arm_words(0x1000, *words)], [(0, 0, 0x1010)], nowhere=True)

    def test_a_number_that_looks_like_an_address(self):
        """It lies in the middle of a function only a pointer names, between a switch and one of its cases: no case may be lost"""
        head = (0xE92D4010, 0xE59F3008, 0xE5933000, 0xE12FFF33, 0xE8BD8010, 0x2000, 0xE320F000, 0xE320F000)     # calls what the word at 2000 names
        cases = (0xE3A0000A, 0xE8BD8010, 0xE3A00014, 0xE2800000, 0xE8BD8010, 0xE3A0001E, 0xE8BD8010)
        for first in 0xE92D4010, 0xE1A0C00D:        # push {r4, lr}: begins as a function does; mov r12, sp: doesn't
            body = (0xE3500002, 0x979FF100, 0xEA000008, 0x103C, 0x1044, 0x1050, *cases)
            if first != 0xE92D4010:
                body = tuple(0xE12FFF1E if w == 0xE8BD8010 else w for w in body)
            code = arm_words(0x1000, *head, first, *body)
            wants = [(0, 0, 10), (1, 0, 20), (2, 0, 30), (7, 0, 7)]
            for number in 2, 0x1048, 0x1044:
                with self.subTest(first=first, number=number):
                    data = flow.Segment(0x2000, (0x1020).to_bytes(4, 'little') + number.to_bytes(4, 'little'))
                    program, _ = recompile(0x1000, [code, data])
                    self.assertFalse(program.missing)
                    found = {a for f in program.functions.values() for a in f.code}
                    self.assertTrue({0x103C, 0x1044, 0x1050} <= found)
                    if first == 0xE92D4010:
                        self.assertEqual({a for a, _ in program.functions}, {0x1000, 0x1020})
                    self.run_it(0x1000, [code, data], wants)

    def test_a_jump_to_where_no_code_is(self):
        """The run ends there and says where: also at address 0, a pointer nobody set"""
        words = (0xE12FFF11, 0xE320F000,                        # bx r1; nop
                 0xE92D4010, 0xE12FFF31, 0xE8BD8010)            # push {r4, lr}; blx r1; pop {r4, pc}
        for entry in 0x1000, 0x1008:
            self.run_it(entry, [arm_words(0x1000, *words)], [(0, to, to) for to in (0x5000, 1, 4, 0)], nowhere=True)

    def test_a_constant_on_one_way_only(self):
        """The switch's register is 1 on the way that is followed first, and the program's second number on the other"""
        words = (0xE3500005, 0xE1A03001, 0x0A000000, 0xE3A03001,        # cmp r0, #5; mov r3, r1; beq 1f; mov r3, #1
                 0xE3530001, 0x979FF103, 0xE12FFF1E, 0x1024, 0x102C,    # 1: cmp r3, #1; ldrls pc, [pc, r3, lsl #2]; bx lr; the table
                 0xE3A0000A, 0xE12FFF1E, 0xE3A00014, 0xE12FFF1E)        # mov r0, #10; bx lr; mov r0, #20; bx lr
        program, _ = recompile(0x1000, [arm_words(0x1000, *words)])
        self.assertEqual((program.functions[0x1000, False].tables, program.functions[0x1000, False].tails), ({0x1014: [0x1024, 0x102C]}, {}))
        self.run_it(0x1000, [arm_words(0x1000, *words)], [(5, 0, 10), (5, 1, 20), (4, 0, 20), (5, 2, 5)])

    def test_a_jump_too_far_for_a_branch(self):
        words = (0xE59FF000, 0xE320F000, 0x2000)                        # ldr pc, [pc]; nop; the address
        far = arm_words(0x2000, 0xE2800007, 0xE12FFF1E)                 # add r0, r0, #7; bx lr
        program, _ = recompile(0x1000, [arm_words(0x1000, *words), far])
        self.assertEqual(program.functions[0x1000, False].tails, {0x1000: (0x2000, False)})
        self.run_it(0x1000, [arm_words(0x1000, *words), far], [(5, 0, 12)])

    def test_what_a_switch_is_not(self):
        def tables(*words, entries=(0x1000,)):
            program = flow.discover(flow.Image([arm_words(0x1000, *words)]), [(e, False) for e in entries], isa.V6K)
            f = program.functions[0x1000, False]
            return f.tables, f.unknown
        # str r0, [sp]; mov r0, r1; cmp r0, #2; ldr r2, [sp]; ldrls pc, [pc, r2, lsl #2]: the comparison is about another value
        self.assertEqual(tables(0xE58D0000, 0xE1A00001, 0xE3500002, 0xE59D2000, 0x979FF102, 0xE12FFF1E, 0x1024, 0x1024, 0x1024, 0xE12FFF1E), ({}, {0x1010}))
        # add r1, pc, #4; ldr r0, [r1, r0, lsl #2]; add pc, r1, r0; no limit, and the last entry would lead into the table
        self.assertEqual(tables(0xE28F1004, 0xE7910100, 0xE081F000, 12, 16, 0, 0xE3A00001, 0xE12FFF1E), ({0x1008: [0x1018, 0x101C]}, set()))
        # cmp r0, #2; ldrls pc, [pc, r0, lsl #2]: the last case leads to the next function's start
        self.assertEqual(tables(0xE3500002, 0x979FF100, 0xE12FFF1E, 0x1018, 0x101C, 0x1020, 0xE3A00001, 0xE12FFF1E, 0xE3A00002, 0xE12FFF1E,
                                entries=(0x1000, 0x1020)), ({0x1004: [0x1018, 0x101C]}, set()))

    def test_exception_tables(self):
        """The list of functions, and a place in one of them that only the unwinder jumps to"""
        mov, back = 0xE3A00004, 0xE12FFF1E
        code = [0xE3A00001, back, mov, back, mov, back, mov, back, mov, back,       # five functions; 1004 is one's end
                0xE3A00002, back]                                                   # 1028: the first one's landing pad
        code[2:4] = [0xE3A00003, back]
        lists, extra = 0x2000, 0x2048
        prel = lambda to, at: to - at & 0x7FFFFFFF
        rows = []
        for k, f in enumerate((0x1000, 0x1008, 0x1010, 0x1018, 0x1020)):
            rows += [prel(f, lists + 8 * k), prel(extra, lists + 8 * k + 4) if k == 4 else 1]
        table = bytes((0xFF, 0xFF, 1, 8, 0, 4, 0, 0, 4, 4, 8, 0))                   # two call sites; the second one's pad is 8 bytes in
        rows += [prel(0x1030, lists + 40), 1]                                       # the end
        data = b''.join(w.to_bytes(4, 'little') for w in rows + [0] * 6 + [prel(0x1000, extra), 0x00B0B0B0]) + table
        image = flow.Image([arm_words(0x1000, *code), flow.Segment(0x2000, data, constant=True)])
        self.assertEqual(unwind.read(image), ([0x1000, 0x1008, 0x1010, 0x1018, 0x1020], {0x1020: [0x1028]}))
        program = flow.discover(image, [(0x1000, False)], isa.V6K, pointers=False, gaps=False)
        self.assertEqual({a for a, _ in program.functions}, {0x1000, 0x1008, 0x1010, 0x1018, 0x1020})
        self.assertEqual(program.functions[0x1020, False].doors, {0x1028})
        self.assertIn(0x102C, program.functions[0x1020, False].code)

    def test_rows_of_zeros_are_no_exception_table(self):
        """Every zero looks like a row that points to itself. Without an end mark they were walked again from each of them: 32 KB took half a
        minute, 1 MB hours. And the list behind them is found all the same"""
        class Counting(flow.Image):
            reads = 0

            def read(self, *args, **options):
                self.reads += 1
                return super().read(*args, **options)
        code = arm_words(0x1000, *(0xE3A00001, 0xE12FFF1E) * 5)
        prel = lambda to, at: to - at & 0x7FFFFFFF
        for size in (0x8000, 0x8004):               # (rows may begin at every 4th byte)
            at = 0x2000 + size
            rows = [w for k in range(5) for w in (prel(0x1000 + 8 * k, at + 8 * k), 1)]
            image = Counting([code, flow.Segment(0x2000, bytes(size) + b''.join(w.to_bytes(4, 'little') for w in rows) + bytes(0x8000), code=True)])
            self.assertEqual(unwind.read(image).starts, [0x1000, 0x1008, 0x1010, 0x1018, 0x1020])
            self.assertLess(image.reads, 5 * (len(image.segments[0].data) + len(image.segments[1].data)) // 4)
        # The list goes on into higher addresses: its first rows are zeros then, and those are neither functions nor worth a word in the report
        at = 0x1000 + 64
        rows = [w for k in range(5) for w in (prel(0x1080 + 8 * k, at + 8 * k), 1)]
        image = flow.Image([arm_words(0x1000, *[0xE3A00001, 0xE12FFF1E] * 2, *[0] * 12, *rows, *[0] * 6, *(0xE3A00001, 0xE12FFF1E) * 5)])
        program = flow.discover(image, [(0x1000, False)], isa.V6K, pointers=False, gaps=False)
        self.assertEqual({a for a, _ in program.functions}, {0x1000, 0x1080, 0x1088, 0x1090, 0x1098, 0x10A0})
        self.assertEqual(program.refused, set())

    def test_exception_table_names_a_function_before_one_of_the_other_state(self):
        """if/else, then a call that never returns, and right behind it Thumb code: ARM's reading ran on into that, and nobody said so"""
        code = arm_words(0x1000, 0xE3500005, 0xC3A00001, 0xD3A00002, 0xEB000003,        # 1000: cmp r0, #5; movgt r0, #1; movle r0, #2; bl 1020
                         0x6A494901, 0x47701808, 0x00031210, 0,                         # 1010: (Thumb) ldr r1, =v; ldr r1, [r1, #0x24]; adds r0, r1, r0; bx lr; v
                         0xEAFFFFFE,                                                    # 1020: b .
                         0xE92D4010, 0xFAFFFFF8, 0xE8BD8010, 0xE12FFF1E)                # 1024: push {r4, lr}; blx 1010; pop {r4, pc}; 1030: bx lr
        prel = lambda to, at: to - at & 0x7FFFFFFF
        rows = [w for k, f in enumerate((0x1000, 0x1010, 0x1020, 0x1024, 0x1030, 0x1034)) for w in (prel(f, 0x2000 + 8 * k), 1)]
        image = flow.Image([code, flow.Segment(0x2000, b''.join(w.to_bytes(4, 'little') for w in rows), constant=True)])
        for arch in (isa.V5TE, isa.V6K):
            program = flow.discover(image, [(0x1024, False)], arch, pointers=False, gaps=False)
            self.assertEqual(set(program.functions), {(0x1000, False), (0x1010, True), (0x1020, False), (0x1024, False), (0x1030, False)})
            self.assertEqual(program.functions[0x1000, False].lost, {0x100C})
            self.assertEqual(program.refused, set())
        # One that can't be read either way is named
        code.data = code.data[:0x30] + b'\xff' * 4
        program = flow.discover(flow.Image([code, image.segments[1]]), [(0x1024, False)], isa.V6K, pointers=False, gaps=False)
        self.assertEqual(program.refused, {(0x1030, False)})

    def test_exception_table_names_an_arm_function(self):
        """The list doesn't say ARM or Thumb. An ARM function that ends in a call that never returns, read as Thumb, is one instruction and
        a jump to somewhere (11 of 85 functions built for the ARM11 were lost that way): that is no return"""
        code = arm_words(0x1000, 0xBD00B500, 0, 0, 0,                               # 1000: (Thumb) push {lr}; pop {pc}
                         0xE0800001, 0xEB000005, 0xFFFFFFFF, 0,                     # 1010: add r0, r0, r1; bl 1030; no instruction. As Thumb: movs r1, r0; b 1116
                         0xBD00B500, 0, 0, 0,                                       # 1020: (Thumb) push {lr}; pop {pc}
                         0xEAFFFFFE, 0xE12FFF1E, *(0x47704770,) * 80)               # 1030: b .; 1034: bx lr; (Thumb) bx lr ...
        prel = lambda to, at: to - at & 0x7FFFFFFF
        rows = [w for k, f in enumerate((0x1000, 0x1010, 0x1020, 0x1030, 0x1034, 0x1038)) for w in (prel(f, 0x2000 + 8 * k), 1)]
        image = flow.Image([code, flow.Segment(0x2000, b''.join(w.to_bytes(4, 'little') for w in rows), constant=True)])
        program = flow.discover(image, [(0x1000, True), (0x1020, True)], isa.V6K, pointers=False, gaps=False)
        self.assertEqual(program.found_by.get((0x1010, False)), 'table')
        self.assertEqual(program.functions[0x1010, False].lost, {0x1014})
        self.assertNotIn((0x1010, True), program.functions)

    def test_exception_table_names_a_thumb_function(self):
        """The list doesn't say ARM or Thumb. The second of these Thumb functions, read as ARM, is a call into data, and behind it is no instruction:
        that passed for a call that never comes back (four functions of a C++ program for the Vita)"""
        code = bytearray(0x40)
        code[0:4] = bytes.fromhex('00b500bd')                                       # 1000: push {lr}; pop {pc}
        code[0x10:0x18] = bytes.fromhex('020000eb00007047')                         # 1010: movs r2, r0; add.w r0, r0, r0; bx lr. As ARM: bl 1020
        code[0x18:0x40] = bytes.fromhex('ffffffff') * 10
        prel = lambda to, at: to - at & 0x7FFFFFFF
        rows = [w for k, f in enumerate((0x1000, 0x1010, 0x1018, 0x101C, 0x1040)) for w in (prel(f, 0x2000 + 8 * k), 1)]
        image = flow.Image([flow.Segment(0x1000, bytes(code), code=True), flow.Segment(0x2000, b''.join(w.to_bytes(4, 'little') for w in rows), constant=True)])
        program = flow.discover(image, [(0x1000, True)], isa.V7A, pointers=False, gaps=False)
        self.assertIn((0x1010, True), program.functions)
        self.assertNotIn((0x1010, False), program.functions)
        self.assertEqual([f.bad for f in program.functions.values() if f.bad], [])

    def test_exception_table_names_an_arm_function_on_v6k_and_v7a(self):
        """The other way round: an ARM function that never returns. Its first word read as Thumb is an instruction and a jump a few bytes back,
        which looks like an end, but isn't a return (11 of 85 such functions built for the 3DS's processor were taken for Thumb)"""
        code = bytearray(b'\xFF' * 0xC0)
        code[0:4] = bytes.fromhex('00b500bd')                                       # 1000: push {lr}; pop {pc}, Thumb
        words = (0xE7D01001, 0xE3510000, 0x0A000000, 0xE2811001, 0xEB000002)        # 1080: ldrb r1, [r0, r1]; cmp r1, #0; beq 1f; add r1, r1, #1; 1: bl 10A0
        code[0x80:0x94] = b''.join(w.to_bytes(4, 'little') for w in words)
        code[0xA0:0xA4] = 0xEAFFFFFE .to_bytes(4, 'little')                         # 10A0: b 10A0
        prel = lambda to, at: to - at & 0x7FFFFFFF
        rows = [w for k, f in enumerate((0x1000, 0x1080, 0x10A0, 0x10C0)) for w in (prel(f, 0x2000 + 8 * k), 1)]
        image = flow.Image([flow.Segment(0x1000, bytes(code), code=True), flow.Segment(0x2000, b''.join(w.to_bytes(4, 'little') for w in rows), constant=True)])
        for arch in (isa.V6K, isa.V7A):
            finder = flow.Finder(image, arch)
            self.assertIsNotNone(finder.plausible(0x1080, True, []))             # (both ways could be code)
            program = flow.discover(image, [(0x1000, True)], arch, pointers=False, gaps=False)
            self.assertIn((0x1080, False), program.functions)
            self.assertNotIn((0x1080, True), program.functions)

    def test_hints(self):
        """What a relocation table points to: functions nobody calls, and places inside known ones"""
        code = arm_words(0x1000, 0xE3A00001, 0xE12FFF1E,                    # mov r0, #1; bx lr
                         0xE1A00000, 0xE1A00000, 0xE0800000, 0xE12FFF1E)    # nop; nop; add r0, r0, r0; bx lr
        for hints, found in (((), {0x1000}), ((0x1010,), {0x1000, 0x1010}), ((0x1004,), {0x1000})):
            program = flow.discover(flow.Image([code]), [(0x1000, False)], isa.V6K, pointers=False, gaps=False, hints=hints)
            self.assertEqual({a for a, _ in program.functions}, found)
            self.assertEqual(program.functions[0x1000, False].doors, {0x1004} if hints == (0x1004,) else set())

    def test_many_hints(self):
        """A big module's table names thousands of functions: the time grows with their number, not its square"""
        code = arm_words(0, *(0xE2800001, 0xE12FFF1E) * 10000)       # add r0, r0, #1; bx lr
        began = time.process_time()
        program = flow.discover(flow.Image([code]), [], isa.V6K, pointers=False, hints=range(0, 80000, 8))
        self.assertEqual(len(program.functions), 10000)
        self.assertLess(time.process_time() - began, 12)            # (0.5 s; looking at every function for each took a minute)

    def test_same_program_same_files(self):
        entry, segments, _ = load_programs()['odd']
        with tempfile.TemporaryDirectory() as d:
            recompile(entry, segments, folder=d)
            before = {n: os.stat(os.path.join(d, n)).st_mtime_ns for n in os.listdir(d)}
            recompile(entry, segments, folder=d)
            self.assertEqual(before, {n: os.stat(os.path.join(d, n)).st_mtime_ns for n in os.listdir(d)})


if __name__ == '__main__':
    unittest.main()
