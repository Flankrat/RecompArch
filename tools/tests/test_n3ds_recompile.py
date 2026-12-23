# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of the 3DS recompiler: tools/n3ds and runtime/n3ds/cpu/n3ds_code.*. A small made-up program and a
made-up code module are recompiled, compiled for this computer and run together. Everything in
them was written for this test; nothing comes from a game or a console.
"""
import json
import os
import struct
import subprocess
import sys
import tempfile
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, '..'))
from cxx_compiler import find_cxx  # noqa: E402
from n3ds import modules, recompile  # noqa: E402

RUNTIME = os.path.join(HERE, '..', '..', 'runtime')
TEXT, DATA_AT = 0x100000, 0x102000
MAIN = (0xE0800000, 0xE12FFF1E,                             # 00 add r0, r0, r0; bx lr
        0xEE1D0F70, 0xE12FFF1E,                             # 08 mrc p15, 0, r0, c13, c0, 3; bx lr
        0xEF000032, 0xE2800001, 0xE12FFF1E,                 # 10 svc #0x32; add r0, r0, #1; bx lr
        0xE5900000, 0xE12FFF1E,                             # 1c ldr r0, [r0]; bx lr
        0xE5801000, 0xE12FFF1E,                             # 24 str r1, [r0]; bx lr
        0xE320F001, 0xE2500001, 0x1AFFFFFD, 0xE12FFF1E,     # 2c yield; 1: subs r0, r0, #1; bne 1b; bx lr
        0xEE000A10, 0xEE001A90, 0xEE800A20, 0xEE100A10, 0xE12FFF1E,     # 3c fmsr s0, r0; fmsr s1, r1; fdivs s0, s0, s1; fmrs r0, s0; bx lr
        0xEEE11A10, 0xEE344A08, 0xEE140A90, 0xE12FFF1E,     # 50 fmxr fpscr, r1; fadds s8, s8, s16; fmrs r0, s9; bx lr
        0xE7F000F0, 0xE12FFF1E,                             # 60 udf; bx lr
        0xE1902F9F, 0xE0822001, 0xE1803F92, 0xE1A00003, 0xE12FFF1E,     # 68 ldrex r2, [r0]; add r2, r2, r1; strex r3, r2, [r0]; mov r0, r3; bx lr
        0xEF000032, 0xEE800A20, 0xEE100A10, 0xE12FFF1E)     # 7c svc #0x32; fdivs s0, s0, s1; fmrs r0, s0; bx lr
PLACES = (0x08, 0x10, 0x1C, 0x24, 0x2C, 0x3C, 0x50, 0x60, 0x68, 0x7C)
MODULE = (0xE92D4010, 0xE59F1010, 0xE5911000, 0xE0800001,   # 00 push {r4, lr}; ldr r1, =its data; ldr r1, [r1]; add r0, r0, r1
          0xE59F3008, 0xE12FFF33, 0xE8BD8010,               # 10 ldr r3, =the main program's first function; blx r3; pop {r4, pc}
          0, 0,                                             # 1c the two addresses, for the loader to fill in
          0xE2800005, 0xE12FFF1E)                           # 24 add r0, r0, #5; bx lr: only the module's data points here


def words(values):
    return struct.pack(f'<{len(values)}I', *values)


def make_module(own=None, name=b'test'):
    """A .cro: code, eight bytes of data (1000, then the address of the code's second function), its tables"""
    out = bytearray(0x180)
    head = [0] * 46

    def add(data):
        while len(out) % 4:
            out.append(0)
        at = len(out)
        out.extend(data)
        return at
    code = add(words(MODULE))
    data = add(words((1000, 0)))
    head[1] = add(name + b'\0')
    exported = add(b'triple\0')
    tag = lambda segment, offset: offset << 4 | segment
    segments = add(struct.pack('<9I', code, len(MODULE) * 4, 0, data, 8, 2, 0, 0x20, 3))
    named = add(struct.pack('<2I', exported, tag(0, 0)))
    if own is None:
        own = [(tag(0, 0x1C), 2, 1, 0), (tag(1, 4), 2, 0, 0x24)]        # code + 1c = data; data + 4 = code + 24
    internal = add(b''.join(struct.pack('<IBBHI', t, kind, symbol, 0, addend) for t, kind, symbol, addend in own))
    external = add(struct.pack('<IBBBBI', tag(0, 0x20), 2, 1, 0, 0, 0))
    head[0], head[4] = 0x304F5243, len(out)
    head[8:12] = [modules.NOWHERE] * 4
    head[12:16] = code, len(MODULE) * 4, data, 8
    head[18:22] = segments, 3, named, 1
    head[30:32] = external, 1
    head[42:44] = internal, len(own)
    struct.pack_into('<46I', out, 0x80, *head)
    return bytes(out), code, data


RUNNER = '''
#include <cstdio>
#include <cstdlib>
#include <memory>
#include "n3ds/cpu/n3ds_code.h"
extern const ArmModule n3ds_main, n3ds_module_1;
using namespace n3ds;
static int fails;
static void Equal(uint32_t got, uint32_t want, const char* what) { if (got != want) fails++, std::printf("%s: %x, not %x\\n", what, got, want); }
constexpr uint32_t kText = 0x100000, kData = 0x102000, kModule = 0x400000, kAsk = 0x700000;
static std::vector<uint8_t*> s_read(1 << 20), s_write(1 << 20);
struct Host final : Arm11Host
{
    uint32_t called = 0, timeUps = 0, lastStore = 0; volatile float three = 3.0f;
    void Usual() { volatile float one = 1.0f; float third = one / three; uint32_t b; std::memcpy(&b, &third, 4); Equal(b, 0x3EAAAAAB, "host code rounds to nearest"); }
    void SystemCall(Arm11State& cpu, uint32_t number) override { Usual(); called = number; cpu.r[0] = cpu.r[0] * 10; }
    void TimeUp(Arm11State& cpu) override { Usual(); timeUps++; cpu.ticks += 1000; cpu.CancelExclusive(); }
    uint32_t Load(Arm11State&, uint32_t address, uint32_t bytes) override { Usual(); return address * 2 + bytes; }
    void Store(Arm11State&, uint32_t address, uint32_t bytes, uint32_t value) override { Usual(); lastStore = address ^ bytes ^ value; }
    [[noreturn]] void Undefined(Arm11State& cpu, uint32_t word, uint32_t address) override
    {
        Equal(word, 0xE7F000F0, "the refused instruction"); Equal(address, kText + 0x60, "its address"); Equal(cpu.r[5], 55, "registers at that moment");
        std::printf("done %d\\n", fails); std::exit(0);
    }
};
int main()
{
    static uint8_t memory[0x800000];
    for (uint32_t page = 0x100; page < 0x700; page++) s_read[page] = s_write[page] = memory + page * 0x1000;
    s_write[kText >> 12] = nullptr;                 // (code can't be written to)
    Host host;
    Arm11State cpu;
    ArmCode code;
    Arm11_Prepare(code);
    code.Add(n3ds_main);
    code.Add(n3ds_module_1, kModule);
    cpu.code = &code; cpu.host = &host; cpu.readPages = s_read.data(); cpu.writePages = s_write.data(); cpu.ticks = 1000; cpu.threadLocal = 0x1FF82000;
    const auto put = [&](uint32_t a, uint32_t v) { std::memcpy(memory + a, &v, 4); };
    const auto get = [&](uint32_t a) { uint32_t v; std::memcpy(&v, memory + a, 4); return v; };
    const auto call = [&](uint32_t to, uint32_t a, uint32_t b) {
        cpu.r[0] = a; cpu.r[1] = b; cpu.r[13] = 0x500000; cpu.r[14] = 0xFFFF0000; cpu.r[15] = to;
        if (!Arm11_Run(cpu, 0xFFFF0000)) fails++, std::printf("no code at %x\\n", cpu.r[15]);
        host.Usual();
        return cpu.r[0];
    };
    Equal(call(kText, 21, 0), 42, "a function");
    Equal(call(kText + 0x08, 0, 0), 0x1FF82000, "the thread's own storage");
    Equal(call(kText + 0x10, 7, 0), 71, "a system call");
    Equal(host.called, 0x32, "its number");
    put(kData + 0xFFC, 0x44332211); put(kData + 0x1000, 0x88776655);
    Equal(call(kText + 0x1C, kData + 0xFFE, 0), 0x66554433, "a load across two pages");
    Equal(call(kText + 0x1C, kAsk, 0), kAsk * 2 + 4, "a load the host answers");
    Equal(call(kText + 0x1C, kAsk - 1, 0) >> 8 & 0xFF, (kAsk * 2 + 1) & 0xFF, "a load half answered by the host");
    call(kText + 0x24, kData + 0xFFF, 0xAABBCCDD);
    Equal(get(kData + 0xFFC), 0xDD332211, "a store across two pages"); Equal(get(kData + 0x1000), 0x88AABBCC, "its other half");
    call(kText + 0x24, kText, 5);
    Equal(host.lastStore, kText ^ 4 ^ 5, "a store the host hears of");
    host.timeUps = 0;
    call(kText + 0x2C, 10000, 0);
    Equal(host.timeUps >= 20 && host.timeUps <= 22, 1, "a loop gives others their turn");
    Equal(call(kText + 0x3C, 0x3F800000, 0x40400000), 0x3EAAAAAA, "a thread rounds towards zero");
    const float oneAndThree[2] = { 1.0f, 3.0f };
    std::memcpy(cpu.s, oneAndThree, 8);
    Equal(call(kText + 0x7C, 0, 0), 0x3EAAAAAA, "also after a system call");
    const float parts[4] = { 1.5f, 2.5f, 10.0f, 20.0f };
    std::memcpy(&cpu.s[8], parts, 8); std::memcpy(&cpu.s[16], parts + 2, 8);
    Equal(call(kText + 0x50, 0, 0x03C10010), 0x41B40000, "vectors");        // 22.5
    cpu.fpscr = kThreadStartFpscr;
    put(kData, 40);
    Equal(call(kText + 0x68, kData, 2), 0, "an exclusive store"); Equal(get(kData), 42, "what it stored");

    // The module, loaded: its data elsewhere, the addresses filled in as the system's loader does
    #include "module.inc"
    for (uint32_t i = 0; i < sizeof module; i++) memory[kModule + i] = module[i];
    put(kData + 0x100, 1000); put(kData + 0x104, kModule + codeAt + 0x24);
    put(kModule + codeAt + 0x1C, kData + 0x100);
    put(kModule + codeAt + 0x20, kText);
    Equal(call(kModule + codeAt, 7, 0), 2014, "a module that calls the main program");
    Equal(call(get(kData + 0x104), 7, 0), 12, "a function of the module's that only data points to");
    code.Remove(n3ds_module_1);
    cpu.r[15] = kModule + codeAt;
    Equal(Arm11_Run(cpu, 0xFFFF0000), 0, "a module that is gone"); Equal(cpu.r[15], kModule + codeAt, "and where that was");

    cpu.r[5] = 55;
    call(kText + 0x60, 0, 0);
    std::printf("not reached\\n");
    return 1;
}
'''


class N3dsRecompile(unittest.TestCase):
    def folder(self, d, module, crs=None):
        """What recomparch_n3ds_unpack writes"""
        found = [{'name': 'test.cro', 'file': 'module_0.bin'}]
        files = {'text.bin': words(MAIN), 'readonly.bin': b'', 'data.bin': bytes(16), 'module_0.bin': module}
        if crs:
            found.append({'name': 'static.crs', 'file': 'module_1.bin'})
            files['module_1.bin'] = crs
        part = lambda address, name: {'address': address, 'memorySize': 0x1000, 'file': name}
        files['program.json'] = json.dumps({'entry': TEXT, 'text': part(TEXT, 'text.bin'), 'readOnly': part(TEXT + 0x1000, 'readonly.bin'),
                                            'data': part(DATA_AT, 'data.bin'), 'modules': found}).encode()
        for name, data in files.items():
            with open(os.path.join(d, name), 'wb') as f:
                f.write(data)

    def test_program_and_module(self):
        cxx = find_cxx()
        if not cxx:
            self.skipTest('no C++ compiler')
        module, code_at, _ = make_module()
        with tempfile.TemporaryDirectory() as d:
            self.folder(d, module)
            out = os.path.join(d, 'out')
            with open(os.path.join(d, 'missed.txt'), 'w', encoding='utf-8') as f:
                f.write('# places nobody had found\n' + ''.join(f'{TEXT + p:x}\n' for p in PLACES))
            report = recompile.recompile(d, out, recompile.read_missed(os.path.join(d, 'missed.txt')))
            self.assertEqual(report['main']['functions'], 1 + len(PLACES) + 1)       # (and the bx lr behind the udf)
            self.assertEqual(report['modules']['test.cro']['functions'], 2)
            with open(os.path.join(d, 'module.inc'), 'w', encoding='utf-8') as f:
                f.write(f'const uint32_t codeAt = {code_at};\nstatic const uint8_t module[] = {{{",".join(map(str, module))}}};\n')
            with open(os.path.join(d, 'main.cpp'), 'w', encoding='utf-8') as f:
                f.write(RUNNER)
            sources = [os.path.join(d, 'main.cpp')]
            for folder, part in (('main', report['main']), ('module_1', report['modules']['test.cro'])):
                sources += [os.path.join(out, folder, n) for n in part['files']]
            sources += [os.path.join(RUNTIME, *n) for n in (('arm', 'arm_functions.cpp'), ('arm', 'arm_vfp.cpp'), ('n3ds', 'cpu', 'arm11_execute.cpp'),
                                                           ('n3ds', 'cpu', 'n3ds_code.cpp'))]
            exe = os.path.join(d, 't.exe')
            r = subprocess.run(cxx + ['-std=c++20', '-O2', '-frounding-math', '-ffp-contract=off', '-I', RUNTIME, '-I', d, *sources, '-o', exe],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-3000:])
            r = subprocess.run([exe], capture_output=True, text=True, timeout=300)
        self.assertEqual(r.stdout.split('\n'), ['done 0', ''])

    def test_reading_a_module(self):
        data, code, own_data = make_module()
        m = modules.read(data)
        self.assertEqual((m.name, m.exports, m.pointers), ('test', {code: 'triple'}, [code + 0x24]))
        self.assertEqual(m.patched, {code + 0x1C, code + 0x20})                 # its data is loaded elsewhere; the other module's word
        self.assertEqual(struct.unpack_from('<I', m.data, own_data + 4)[0], code + 0x24)
        self.assertEqual(m.odd, set())
        relative = modules.read(make_module(own=[(0x1C << 4, 3, 0, 0x24)])[0])      # the distance from one place in the code to another
        self.assertEqual(struct.unpack_from('<I', relative.data, code + 0x1C)[0], 8)
        self.assertEqual(modules.read(make_module(own=[(0, 28, 0, 0)])[0]).odd, {28})

    def test_broken_modules(self):
        """Any answer but a crash, whatever is wrong"""
        data, _, _ = make_module()
        for bad in (b'', data[:0x100], b'\0' * 0x200, make_module(own=[(7, 2, 0, 0)])[0], make_module(own=[(0, 2, 9, 0)])[0], make_module(own=[(0, 77, 0, 0)])[0]):
            self.assertRaises(modules.BadModule, modules.read, bad)
        for at in range(0x80, len(data), 4):
            for value in (1, 0x7FFFFFFF, 0xFFFFFFFF):
                changed = bytearray(data)
                struct.pack_into('<I', changed, at, value)
                try:
                    modules.read(bytes(changed))
                except modules.BadModule:
                    pass

    def test_tables_over_and_over(self):
        """A megabyte of tables that name the same bytes again and again: refused, or read in one go"""
        size = 1 << 20

        def made(entries, table, names=b''):
            """A module with one segment (or the ones in table) and a table of exports that takes half of it"""
            out = bytearray(size)
            head = [0] * 46
            head[0], head[8:12] = 0x304F5243, [modules.NOWHERE] * 4
            head[modules.SEGMENTS:modules.SEGMENTS + 2] = 0x138, len(table) // 3
            struct.pack_into(f'<{len(table)}I', out, 0x138, *table)
            at = 0x138 + 4 * len(table)
            head[modules.NAMED_EXPORTS:modules.NAMED_EXPORTS + 2] = at, len(entries) // 2
            struct.pack_into(f'<{len(entries)}I', out, at, *entries)
            out[size - 1 - len(names):size - 1] = names
            struct.pack_into('<46I', out, 0x80, *head)
            return bytes(out)
        whole = 0, size, modules.CODE
        long_name = b'a' * (size // 2)
        first = size - 1 - len(long_name)
        self.assertRaisesRegex(modules.BadModule, 'more segments', modules.read, made([], whole * 40000))
        self.assertRaisesRegex(modules.BadModule, 'segments lie over', modules.read, made([], whole * 2))
        self.assertRaisesRegex(modules.BadModule, 'names lie over', modules.read, made([v for k in range(60000) for v in (first + k, 0)], whole, long_name))
        began = time.process_time()
        m = modules.read(made([first, 0] * 60000, whole, long_name))        # one name, many times
        self.assertEqual(len(m.exports[0]), len(long_name))
        self.assertLess(time.process_time() - began, 5)                     # (0.1 s; reading it each time took 20)

    def test_the_main_programs_description(self):
        """A .crs names functions of the main program at their real addresses"""
        crs, code, _ = make_module(own=[])
        crs = bytearray(crs)
        segments = struct.unpack_from('<I', crs, 0x80 + 18 * 4)[0]
        struct.pack_into('<2I', crs, segments, TEXT, len(MAIN) * 4)
        named = struct.unpack_from('<I', crs, 0x80 + 20 * 4)[0]
        struct.pack_into('<I', crs, named + 4, 0x10 << 4)
        m = modules.read(bytes(crs), main_program=True)
        self.assertEqual((m.exports, m.patched), ({TEXT + 0x10: 'triple'}, {TEXT + 0x20}))
        with tempfile.TemporaryDirectory() as d:
            self.folder(d, make_module()[0], bytes(crs))
            report = recompile.recompile(d, os.path.join(d, 'out'))
        self.assertEqual(report['main']['foundBy']['entry'], 2)
        self.assertEqual(list(report['modules']), ['test.cro'])

    def test_what_was_left_out_is_in_the_report(self):
        """With bit 0 set for Thumb code, as --missed takes it"""
        code = words((0xE59F0008, 0xE59F1008, 0xE12FFF1E, 0xE320F000, 0x1018, 0x1025,       # ldr r0, =0x1018; ldr r1, =0x1025; bx lr; nop
                      0xE92D4010, 0xE3A00007, 0xFFFFFFFF,                                   # 1018 push {r4, lr}; mov r0, #7; no instruction
                      0xDEFFB510))                                                          # 1024 (Thumb) push {r4, lr}; no instruction
        image = recompile.flow.Image([recompile.flow.Segment(0x1000, code, code=True)])
        program = recompile.flow.discover(image, [(0x1000, False)], recompile.isa.V6K)
        with tempfile.TemporaryDirectory() as d:
            report = recompile.emit_functions.write(program, d, recompile.emit_functions.Options(header='x.h', name='x'))
        self.assertEqual(recompile._numbers(program, report, 'x')['leftOut'], ['1018', '1025'])


if __name__ == '__main__':
    unittest.main()
