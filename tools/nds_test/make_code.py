#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""make_code.py: the test programs' code compiled ahead of time, for recomparch_nds_test's part "compiled code".

Reads programs.inc (both processors' code of each test program, made by make_programs.py), puts each into a game file as
main.cpp's MakeRom does, and turns it into C++ with tools/nds_recomp.py, one NdsCodeModule per program:

  python3 make_code.py --out <folder>       writes <folder>/<program>/*.cpp and <folder>/nds_test_code.inc

nds_test_code.inc declares `nds_test_code_<program>` for each and lists them in kTestCode (name, module). CMake runs this
when it configures the build (cmake/nds.cmake); without Python the part is left out.
"""
import argparse
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
sys.path.insert(0, HERE)
import nds_recomp  # noqa: E402
import nds_rom  # noqa: E402
from arm import flow  # noqa: E402
from make_programs import rom  # noqa: E402


def programs(text):
    """{name: (arm9 bytes, arm7 bytes)} from programs.inc"""
    arrays = {m.group(1): b''.join(int(w, 16).to_bytes(4, 'little') for w in re.findall(r'0x([0-9a-f]+)', m.group(2)))
              for m in re.finditer(r'constexpr uint32_t k_(\w+)\[\] = \{(.*?)\};', text, re.S)}
    names = re.findall(r'\{ "(\w+)", k_\w+9,', text)
    return {n: (arrays[n + '9'], arrays[n + '7']) for n in names}


# arm9.c's TEST 6 ("moves") writes one of two pieces of code in turns to one address in main memory and to eight in fast memory,
# and runs it there. Compiled as if the first piece were known there ahead (as an overlay would be), the compiled one may only
# run while that piece is really there: a test of noticing written code and of the hash
PIECE_A = struct.pack('<3I', 0xE0800080, 0xE2800007, 0xE12FFF1E)   # r0 = r0 * 3 + 7; bx lr


# Programs that write over their own code while it runs, hand-assembled (rev-nds12's, Dec 23): ARM9 words; the ARM7 only waits.
# Each stores its result at 0x02200000; the test compares memory after every picture.
MOV_R6, NOP, LOOP = 0xE3A06622, 0xE1A00000, 0xEAFFFFFE      # mov r6, #0x02200000; mov r0, r0; b .
OWN_CODE = {
    # a function is called, its first instruction overwritten (an MCR then empties the instruction cache), called again
    'smc_call': [MOV_R6, 0xEB000006, 0xE5860000, 0xE59F1018, 0xE58F100C, 0xEE070F15, 0xEB000001, 0xE5860004, LOOP,
                 0xE3A00001, 0xE12FFF1E, 0xE3A00002],
    # a store writes the instruction three ahead in the same function: the processor runs the new one
    'smc_ahead': [MOV_R6, 0xE59F1014, 0xE58F1004, NOP, NOP, 0xE3A00001, 0xE5860000, LOOP, 0xE3A00003],
    # a store writes the instruction two ahead, already fetched: the processor runs the old one (melonDS's two fetched words)
    'smc_pipe': [MOV_R6, 0xE59F1014, 0xE58F1000, NOP, 0xE3A00001, 0xE5860000, LOOP, NOP, 0xE3A00003],
    # smc_ahead after 65536 turns of a loop, so that the store doesn't fall into the start's short turns
    'smc_ahead2': [MOV_R6, 0xE3A02801, 0xE2522001, 0x1AFFFFFD, 0xE59F1014, 0xE58F1004, NOP, NOP, 0xE3A00001, 0xE5860000, LOOP,
                   0xE3A00003],
}


def extra(name):
    if name != 'moves':
        return []
    return [nds_recomp.Piece(9, [flow.Segment(a, PIECE_A, code=True, constant=False)], [(a, False)], f'moved {a:08x}')
            for a in [0x02240000, *(0x01FF8000 + k * 16 for k in range(8))]]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--out', required=True, help='the folder for the C++')
    args = ap.parse_args()
    with open(os.path.join(HERE, 'programs.inc'), encoding='utf-8') as f:
        found = programs(f.read())
    os.makedirs(args.out, exist_ok=True)
    lines = ['// Made by tools/nds_test/make_code.py: don\'t edit.']
    own = {n: (struct.pack(f'<{len(w)}I', *w), struct.pack('<I', LOOP)) for n, w in OWN_CODE.items()}
    for name, (arm9, arm7) in {**found, **own}.items():
        module = f'nds_test_code_{name}'
        nds_recomp.recompile(nds_rom.NdsRom(rom(name, arm9, arm7)), os.path.join(args.out, name), module, extra=extra(name))
        lines.append(f'extern const NdsCodeModule {module};')
    for name, words in OWN_CODE.items():     # (programs.inc has the others)
        lines.append(f'static const uint32_t k_{name}9[] = {{ {", ".join(f"0x{w:08x}" for w in words)} }};')
        lines.append(f'static const uint32_t k_{name}7[] = {{ 0x{LOOP:08x} }};')
    lines.append('static const Program kOwnCode[] = {')
    lines += [f'    {{ "{n}", k_{n}9, std::size(k_{n}9), k_{n}7, 1 }},' for n in OWN_CODE]
    lines.append('};')
    lines.append('// own: the program, when it isn\'t one of programs.inc\'s; most: the least share of instructions that must run compiled')
    lines.append('struct TestCode { const char* name; const NdsCodeModule* module; const Program* own; double most; };')
    lines.append('static const TestCode kTestCode[] = {')
    lines += [f'    {{ "{n}", &nds_test_code_{n}, nullptr, 0.9 }},' for n in found]
    lines += [f'    {{ "{n}", &nds_test_code_{n}, &kOwnCode[{k}], 0.0 }},' for k, n in enumerate(OWN_CODE)]
    lines.append('};')
    nds_recomp._put(os.path.join(args.out, 'nds_test_code.inc'), '\n'.join(lines) + '\n')
    print(f'{len(found) + len(own)} programs')
    return 0


if __name__ == '__main__':
    sys.exit(main())
