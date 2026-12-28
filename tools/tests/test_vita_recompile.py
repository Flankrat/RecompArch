# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of tools/vita/recompile.py and runtime/vita/cpu/vita_code.*: a made-up game of a program and a library is
recompiled, compiled for this computer and run. Everything in it was written for this test."""
import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, '..', 'vita')]
import recompile  # noqa: E402
import relocations as rel  # noqa: E402
from container import ET_SCE_EXEC, PT_LOAD, PT_SCE_RELA, BadFile, Package, read_program  # noqa: E402
from cxx_compiler import find_cxx  # noqa: E402
from test_vita_module import CODE, DATA, long_entry, make_code, make_elf  # noqa: E402

RUNTIME = os.path.join(HERE, '..', '..', 'runtime')


def blx(at, to):
    """Thumb's BLX to ARM code further on"""
    distance = to - (at + 4 & ~3)
    return 0xF000 | distance >> 12, 0xE800 | distance >> 1 & 0x7FE


def make(library=None, code=(0x0040, 0x4770), kind=0xFE04, name=b'main'):
    """make_code()'s program. Its start: r0 = 20, its two imported functions, then one that only a pointer names (adds 5).
    library: the number of the library it takes both functions from. code: the exported function at 0x20"""
    seg, pointers = make_code()
    seg = bytearray(seg)
    halves = {0x10: (0xE016,), 0x20: code,                                              # b 40
              0x40: (0xB510, 0x2014, *blx(0x44, 0x80), *blx(0x48, 0x90), 0x4B01, 0x4798, 0xBD10, 0xBF00),    # ldr r3, [54]; blx r3
              0x60: (0x3005, 0x4770)}
    for at, values in halves.items():
        struct.pack_into(f'<{len(values)}H', seg, at, *values)
    struct.pack_into('<I', seg, 0x54, CODE + 0x61)
    pointers.append((0x54, 0x61))
    seg[0x104:0x11F] = name.ljust(27, b'\0')
    if library:
        struct.pack_into('<I', seg, 0x190, 0x1111)          # (what it offers itself has another library's number)
        struct.pack_into('<I', seg, 0x1B0, library)
        struct.pack_into('<I', seg, 0x224, 0x5555)          # the second function is the one the other program offers
    table = b''.join(long_entry(rel.ABS32, 0, at, 0, to) for at, to in pointers)
    return read_program(make_elf([(PT_LOAD, CODE, 5, len(seg), bytes(seg)), (PT_LOAD, DATA, 6, 0x100, b'data'), (PT_SCE_RELA, 0, 0, 0, table)], 0x100, kind))


RUNNER = '''
#include <cstdio>
#include <cstdlib>
#include <memory>
#include "vita/cpu/vita_code.h"
extern const ArmModule vita_program;
using namespace vita;
struct Host : VitaHost
{
    void SystemFunction(VitaCpu& cpu, uint32_t number) override { printf("system %x with %u\\n", number, cpu.r[0]); cpu.r[0] += number; }
    void TimeUp(VitaCpu& cpu) override { cpu.ticks += 1000; }
    [[noreturn]] void Undefined(VitaCpu&, uint32_t, uint32_t at) override { printf("undefined at %x\\n", at); exit(1); }
};
int main(int, char** v)
{
    std::unique_ptr<uint8_t[]> piece(new uint8_t[0x100000]());
    Host host; ArmCode code; Vita_Prepare(code); code.Add(vita_program);
    for (int i = 2; v[i]; i += 2)
        if (FILE* f = fopen(v[i], "rb")) { const size_t n = fread(piece.get() + (strtoul(v[i + 1], 0, 16) - 0x81000000u), 1, 0x10000, f); (void)n; fclose(f); }
    VitaCpu cpu; cpu.code = &code; cpu.host = &host; cpu.memory = piece.get() - 0x81000000u;
    cpu.r[13] = 0x810FFFF0u; cpu.r[14] = 0xFFFFFFF0u; cpu.r[15] = (uint32_t)strtoul(v[1], 0, 16);
    const bool arrived = Vita_Run(cpu, 0xFFFFFFF0u); printf("%d %u\\n", arrived, cpu.r[0]);
}
'''


class RecompileTest(unittest.TestCase):
    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.dir = d.name

    def game(self):
        return Package({'TITLE': 'Test', 'TITLE_ID': 'TEST00001'}, make(library=0xABCD, code=(0x2000, 0x4770)), {'sce_module/two.suprx': make(name=b'two')})

    def test_places_and_links(self):
        r = recompile.recompile(self.game(), self.dir)
        main, two = r['modules']
        self.assertEqual((main['path'], main['name'], main['start']), ('eboot.bin', 'main', 0x81000011))
        self.assertEqual([s['address'] for s in main['segments']], [0x81000000, 0x81010000])
        self.assertEqual([s['address'] for s in two['segments']], [0x81020000, 0x81030000])     # the next free 64 KB
        # the main program takes 5555 from the library; everything else is the system's
        self.assertEqual([(f['number'], f['nid']) for f in r['systemFunctions']], [(0x100, 0xAAAA), (0x101, 0xAAAA), (0x102, 0xBBBB)])
        self.assertEqual((r['computedJumpsLeftOpen'], r['pathsWithoutCode'], r['placesNotCompiled']), (0, 0, 0))
        with open(os.path.join(self.dir, 'memory', '0_0.bin'), 'rb') as f:
            memory = f.read()
        self.assertEqual(struct.unpack_from('<4I', memory, 0x80), (0xEF000100, 0xE12FFF1E, 0, 0))
        self.assertEqual(struct.unpack_from('<2I', memory, 0x90), (0xE51FF004, 0x81020021))
        with open(os.path.join(self.dir, 'report.json'), encoding='utf-8') as f:
            self.assertEqual(json.load(f), r)

    def test_fixed_addresses(self):
        """A program that can't be moved keeps its place; the others go round it. Two of them can clash"""
        game = self.game()
        game.libraries['sce_module/fixed.suprx'] = make(kind=ET_SCE_EXEC)
        placed = {path: min(m.bases) for path, m in recompile.place(game)}
        self.assertEqual(placed, {'eboot.bin': 0x81020000, 'sce_module/fixed.suprx': 0x81000000, 'sce_module/two.suprx': 0x81040000})
        game.libraries['sce_module/other.suprx'] = make(kind=ET_SCE_EXEC)
        with self.assertRaises(BadFile):
            recompile.place(game)

    def test_thread_that_never_ends(self):
        """A function that only a pointer names, that goes round for ever and doesn't save where it would return to: found by the list of addresses, and in a
        program without one by a MOVW and a MOVT"""
        endless = (0x2000, 0x3001, 0xE7FD)                                      # movs r0, #0; adds r0, #1; b back to it
        for kind in (0xFE04, ET_SCE_EXEC):
            program = make(library=0xABCD, kind=kind)
            image = bytearray(program.segments[0].data)
            struct.pack_into('<3H', image, 0x60, *endless)
            if kind == ET_SCE_EXEC:                                             # movw r3, #0x61; movt r3, #0x8100; blx r3; pop. No list entry names it
                struct.pack_into('<6H', image, 0x44, 0xF240, 0x0361, 0xF2C8, 0x1300, 0x4798, 0xBD10)
                struct.pack_into('<I', image, 0x54, 0)
                program.segments[2].data = program.segments[2].data[:-12]
            program.segments[0].data = bytes(image)
            modules = recompile.place(Package({'TITLE': 'Test', 'TITLE_ID': 'TEST00001'}, program, {}))
            recompile.link(modules)
            self.assertIn((min(modules[0][1].bases) + 0x60, True), recompile.find_code(modules).functions, hex(kind))

    def test_stub_outside_the_code(self):
        for at in (CODE + 0x3FC, DATA, CODE + 0x82):        # cut off by the end; in the data; not at a word's start
            m = recompile.place(self.game())
            m[0][1].imports[0] = m[0][1].imports[0]._replace(stub=at)
            with self.assertRaises(BadFile):
                recompile.link(m)

    def test_runs(self):
        cxx = find_cxx()
        if not cxx:
            self.skipTest('no C++ compiler')
        r = recompile.recompile(self.game(), self.dir)
        main = os.path.join(self.dir, 'main.cpp')
        with open(main, 'w', encoding='utf-8') as f:
            f.write(RUNNER)
        exe = os.path.join(self.dir, 'game.exe')
        sources = [main, os.path.join(RUNTIME, 'vita', 'cpu', 'vita_code.cpp'), *(os.path.join(RUNTIME, 'arm', n) for n in ('arm_functions.cpp', 'arm_vfp.cpp')),
                   *(os.path.join(self.dir, 'code', n) for n in r['files'])]
        built = subprocess.run([*cxx, '-std=c++20', '-O1', '-frounding-math', '-ffp-contract=off', '-I', RUNTIME, *sources, '-o', exe], capture_output=True, text=True, errors='replace')
        self.assertEqual(built.returncode, 0, built.stderr[-3000:])
        parts = [x for m in r['modules'] for s in m['segments'] for x in (os.path.join(self.dir, 'memory', s['file']), f'{s["address"]:x}')]
        out = subprocess.run([exe, f'{r["modules"][0]["start"]:x}', *parts], capture_output=True, text=True)
        self.assertEqual(out.stdout.split('\n')[:2], ['system 100 with 20', f'1 {(20 + 0x100) * 2 + 5}'])


if __name__ == '__main__':
    unittest.main()
