# SPDX-License-Identifier: GPL-2.0-or-later
"""Test of the order of 64-bit guest accesses to hardware registers (runtime/cpu/ppc_context.h
ld64 / st64): on an MMIO address ([0xC8000000, 0xCE000000)) they make two 32-bit accesses, the
word at ea (the high word) first and the word at ea + 4 second; a 64-bit store to the command
port's page (the write-gather pipe, 0xCC008000) goes only to the staging buffer, with no MMIO
function called; a 64-bit access to plain memory calls no MMIO function at all.

The order matters because hardware registers can change on a read or act on a write: a pair of
registers read or written in the other order gives the game other values, or starts the
hardware's action before its second word is in place. The test compiles a small C++ program
that includes the header, defines stand-ins for the runtime's MMIO functions that log each call,
runs the accesses and checks the logged calls (which function, in what order, with which
address and value). It is skipped where no C++ compiler is on PATH.

  python -m unittest discover -s tools/tests      (from the repo root)
  python tools/tests/test_mmio_order.py
"""
import os
import subprocess
import tempfile
import sys
import unittest

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROOT = os.path.dirname(TOOLS)

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cxx_compiler import find_cxx   # noqa: E402


CXX = find_cxx()

PROGRAM = r'''
#include "runtime/cpu/ppc_context.h"
#include <cstdio>
#include <cstring>
// the runtime's functions, as loggers: one line per call, in the order of the calls
extern "C" uint32_t mmio_read32(uint32_t ea)
{
    uint32_t v = 0x10000000u + (ea & 0xFFFF);   // a value that tells which address was read
    printf("r32 %08x -> %08x\n", ea, v);
    return v;
}
extern "C" void mmio_write32(uint32_t ea, uint32_t v) { printf("w32 %08x %08x\n", ea, v); }
extern "C" uint32_t mmio_read8(uint32_t ea) { printf("r8 %08x\n", ea); return 0; }
extern "C" uint32_t mmio_read16(uint32_t ea) { printf("r16 %08x\n", ea); return 0; }
extern "C" void mmio_write8(uint32_t ea, uint32_t v) { printf("w8 %08x %08x\n", ea, v); }
extern "C" void mmio_write16(uint32_t ea, uint32_t v) { printf("w16 %08x %08x\n", ea, v); }
extern "C" void gx_pipe_flush() { printf("flush\n"); }
// the command port's staging variables: the program reaches them through g_ppcGuest's pointers
static uint32_t pipe_n = 0;
static uint8_t pipe_buf[PPC_PIPE_STAGE + 8];
extern "C" PPCGuestVars g_ppcGuest;
PPCGuestVars g_ppcGuest;
#undef g_ppcPipeN     // (the header's names for the variables are macros that read the pointers;
#undef g_ppcPipeBuf   // the members are set by name here)
int main()
{
    g_ppcGuest.g_ppcPipeN = &pipe_n;
    g_ppcGuest.g_ppcPipeBuf = pipe_buf;
    static uint8_t mem[64];
    // plain memory: no MMIO function, the value comes back as stored (big-endian in memory)
    printf("== plain\n");
    st64(mem, 0x10, 0x0102030405060708ull);
    printf("bytes %02x %02x %02x %02x %02x %02x %02x %02x\n", mem[0x10], mem[0x11], mem[0x12],
           mem[0x13], mem[0x14], mem[0x15], mem[0x16], mem[0x17]);
    printf("ld %016llx\n", (unsigned long long)ld64(mem, 0x10));
    // a hardware register pair: the word at ea first, then the one at ea + 4
    printf("== mmio load\n");
    printf("ld %016llx\n", (unsigned long long)ld64(nullptr, 0xCC003000u));
    printf("== mmio store\n");
    st64(nullptr, 0xCC004000u, 0xAAAAAAAA55555555ull);
    // the command port's page: the staging buffer only, the 8 bytes in order, no MMIO call
    printf("== pipe\n");
    st64(nullptr, 0xCC008000u, 0x1122334455667788ull);
    st64(nullptr, 0xCC008FF8u, 0x99AABBCCDDEEFF00ull);
    printf("pipe %u:", pipe_n);
    for (uint32_t i = 0; i < pipe_n; i++) printf(" %02x", pipe_buf[i]);
    printf("\n");
}
'''

EXPECTED = '''== plain
bytes 01 02 03 04 05 06 07 08
ld 0102030405060708
== mmio load
r32 cc003000 -> 10003000
r32 cc003004 -> 10003004
ld 1000300010003004
== mmio store
w32 cc004000 aaaaaaaa
w32 cc004004 55555555
== pipe
pipe 16: 11 22 33 44 55 66 77 88 99 aa bb cc dd ee ff 00
'''


def run_program(source_path=None):
    """Compile and run PROGRAM against the header tree at ROOT; returns the program's output.
    source_path: another copy of the tree to include (a scratch copy with a deliberate defect)"""
    root = source_path or ROOT
    with tempfile.TemporaryDirectory() as tmp:
        src, exe = os.path.join(tmp, 't.cpp'), os.path.join(tmp, 't.exe')
        with open(src, 'w') as f:
            f.write(PROGRAM)
        subprocess.run([*CXX, '-std=c++20', '-I', root, '-o', exe, src], check=True)
        return subprocess.run([exe], check=True, capture_output=True, text=True).stdout


@unittest.skipUnless(CXX, 'no C++ compiler on PATH')
class MmioOrder(unittest.TestCase):
    def test_order(self):
        out = run_program(os.environ.get('MMIO_ORDER_TREE'))
        self.assertEqual(out, EXPECTED)


if __name__ == '__main__':
    unittest.main()
