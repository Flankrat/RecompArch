# SPDX-License-Identifier: GPL-3.0-or-later
"""Recompiled code's accesses to memory (runtime/cpu/ppc_context.h): in a game's library the rare ways (hardware registers, the
command port, the paging games' lookups, paired singles as integers) are functions of their own; the program (the interpreter) has them
in place. Both must do the same: the same bytes in memory, the same registers, the same calls of the runtime in the same order.

Made-up accesses to made-up memory: every kind at every sort of place (a page's end, a segment's end, the registers' borders, the command
port), every paired-single format and scale, NaNs among the numbers. Skipped where there is no clang."""
import os
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cxx_compiler import find_cxx                # noqa: E402

RUNTIME = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), 'runtime')
CXX = find_cxx()

# what both sides compile: SIDE is ours (the game's library) or theirs (the program)
ACCESS = """
#include "ppc_context.h"
#define JOIN2(a, b) a##b
#define JOIN(a, b) JOIN2(a, b)
extern "C" void JOIN(SIDE, _access)(PPCContext& __restrict ctx, uint8_t* __restrict base, uint32_t kind, uint32_t ea, uint64_t v, uint32_t w, uint32_t i)
{
    switch (kind)
    {
    case 0: ctx.r[3] = ld8(base, ea); break;
    case 1: ctx.r[3] = ld16(base, ea); break;
    case 2: ctx.r[3] = ld32(base, ea); break;
    case 3: { uint64_t x = ld64(base, ea); ctx.r[3] = (uint32_t)x; ctx.r[4] = (uint32_t)(x >> 32); break; }
    case 4: st8(base, ea, (uint32_t)v); break;
    case 5: st16(base, ea, (uint32_t)v); break;
    case 6: st32(base, ea, (uint32_t)v); break;
    case 7: st64(base, ea, v); break;
    case 8: ctx.r[3] = ppc_mmu_ld16(ctx, base, ea); break;
    case 9: ctx.r[3] = ppc_mmu_ld32(ctx, base, ea); break;
    case 10: { uint64_t x = ppc_mmu_ld64(ctx, base, ea); ctx.r[3] = (uint32_t)x; ctx.r[4] = (uint32_t)(x >> 32); break; }
    case 11: ppc_mmu_st16(ctx, base, ea, (uint32_t)v); break;
    case 12: ppc_mmu_st32(ctx, base, ea, (uint32_t)v); break;
    case 13: ppc_mmu_st64(ctx, base, ea, v); break;
    case 14: ctx.f[5].f64 = ppc_mmu_ldf32(ctx, base, ea); break;
    case 15: ppc_mmu_stf32(ctx, base, ea, (float)ctx.f[2].f64); break;
    case 16: if (w) ppc_psq_load(ctx, base, ea, 1, i, 5); else ppc_psq_load(ctx, base, ea, 0, i, 5); break;
    case 17: if (w) ppc_psq_store(ctx, base, ea, 1, i, 2); else ppc_psq_store(ctx, base, ea, 0, i, 2); break;
    case 18: if (w) ppc_mmu_psq_load(ctx, base, ea, 1, i, 5); else ppc_mmu_psq_load(ctx, base, ea, 0, i, 5); break;
    case 19: if (w) ppc_mmu_psq_store(ctx, base, ea, 1, i, 2); else ppc_mmu_psq_store(ctx, base, ea, 0, i, 2); break;
    // GX's writes: the address is known when it is compiled
    case 20: st8(base, 0xCC008000u, (uint32_t)v); st16(base, 0xCC008000u, (uint32_t)v); st32(base, 0xCC008004u, (uint32_t)v); st64(base, 0xCC008000u, v); break;
    case 21: ppc_mmu_st32(ctx, base, 0xCC008000u, (uint32_t)v); ppc_mmu_st64(ctx, base, 0xCC008000u, v); ppc_mmu_st16(ctx, base, 0xCC008000u, (uint32_t)v); break;
    case 22: ppc_psq_store(ctx, base, 0xCC008000u, w, i, 2); break;
    // many values alive over the accesses: the rare functions must leave them alone
    case 23:
    {
        uint32_t a[14];
        double d[14];
        for (int k = 0; k < 14; k++) { a[k] = ctx.r[k + 8] * (k + 3u); d[k] = (double)ctx.r[k + 8] * (k + 0.5); }
        a[13] += ld32(base, ea); st32(base, ea ^ 16u, a[1]); a[12] ^= ppc_mmu_ld32(ctx, base, ea ^ 32u); ppc_mmu_st32(ctx, base, ea ^ 48u, a[2]);
        ppc_psq_load(ctx, base, ea ^ 64u, 0, i, 6); ppc_psq_store(ctx, base, ea ^ 80u, 0, i, 2);
        for (int k = 0; k < 14; k++) { ctx.r[k + 8] = a[k] + a[(k + 5) % 14]; ctx.f[k + 8].f64 = d[k] - d[(k + 3) % 14]; }
        break;
    }
    }
}
"""
OURS = """
#define SIDE ours
%s
extern "C" const PPCRegionCode* const g_ppcGameCodes[] = { nullptr };
extern "C" const PPCHostOverride g_ppcHostOverrides[] = { { nullptr, nullptr } };
extern "C" const char g_ppcCodeStamp[] = "";
""" % ACCESS
MAIN = """
#define SIDE theirs
%s
#undef g_ppcPipeN
#undef g_ppcPipeBuf
#include <setjmp.h>
#include <stdio.h>
#include <vector>
#ifdef _WIN32
#include <windows.h>
static uint8_t* Reserve() { return (uint8_t*)VirtualAlloc(nullptr, 1ull << 32, MEM_RESERVE, PAGE_NOACCESS); }
static void Commit(uint8_t* p, size_t n) { VirtualAlloc(p, n, MEM_COMMIT, PAGE_READWRITE); }
#else
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
static uint8_t* Reserve() { return (uint8_t*)mmap(nullptr, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); }
static void Commit(uint8_t* p, size_t n)
{
    const uintptr_t whole = sysconf(_SC_PAGESIZE) - 1, from = (uintptr_t)p & ~whole;   // (Apple's pages are 16 KB: whole ones)
    if (mprotect((void*)from, ((uintptr_t)p + n + whole & ~whole) - from, PROT_READ | PROT_WRITE)) { perror("mprotect"); exit(3); }
}
#endif
extern "C" const PPCGameModule* RecompGame_Init(const PPCHostApi* host);
extern "C" void ours_access(PPCContext& __restrict ctx, uint8_t* __restrict base, uint32_t kind, uint32_t ea, uint64_t v, uint32_t w, uint32_t i);

// the runtime: it notes what it is asked
struct Call { uint32_t what, a, b; bool operator==(const Call& o) const { return what == o.what && a == o.a && b == o.b; } };
static std::vector<Call> s_calls;
static uint32_t Note(uint32_t what, uint32_t a, uint32_t b) { s_calls.push_back({ what, a, b }); return (a * 2654435761u) ^ what; }
static uint32_t s_pipeN;
static jmp_buf s_out;
static uint8_t s_pipe[PPC_PIPE_STAGE + 8];
static uint32_t* s_n; static uint8_t* s_b;                                          // (the side's that runs now)
PPCGuestVars g_ppcGuest;
PPCHwAccess g_ppcHw;
extern "C" {
uint32_t mmio_read8(uint32_t ea) { return Note(1, ea, 0) & 0xFF; }
uint32_t mmio_read16(uint32_t ea) { return Note(2, ea, 0) & 0xFFFF; }
uint32_t mmio_read32(uint32_t ea) { return Note(3, ea, 0); }
void mmio_write8(uint32_t ea, uint32_t v) { Note(4, ea, v & 0xFF); }
void mmio_write16(uint32_t ea, uint32_t v) { Note(5, ea, v & 0xFFFF); }
void mmio_write32(uint32_t ea, uint32_t v) { Note(6, ea, v); }
void gx_pipe_flush() { for (uint32_t k = 0; k < *s_n; k++) Note(7, s_b[k], k); *s_n = 0; }
// a page of virtual memory lies in one of the windows below, another one each
uint32_t ppc_mmu_translate(PPCContext& ctx, uint8_t*, uint32_t ea, uint32_t write)
{
    Note(8, ea, write);
    ctx.r[30]++;                                                                    // (the runtime may change the registers)
    if ((ea >> 2) %% 61 == 7) longjmp(s_out, 1);                                     // (a page that isn't there: the game goes on elsewhere)
    static const uint32_t to[] = { 0x80003000u, 0x80000000u, 0x9FFFF000u, 0x80001000u, 0xC0002000u, 0xCC008000u, 0xCC003000u };
    return to[(ea >> 12) %% 7] | (ea & 0xFFF);
}
}
static uint32_t s_seed = 1;
static uint32_t Any() { s_seed = s_seed * 1664525u + 1013904223u; return s_seed ^ s_seed >> 15; }
// where memory is: four pages from each of these
static const uint32_t WINDOWS[] = { 0x00000000u, 0x7E000000u, 0x7FFFC000u, 0x80000000u, 0x9FFFC000u, 0xA0000000u, 0xBFFFC000u, 0xC0000000u, 0xC7FFC000u, 0xC8000000u,
                                    0xCBFFE000u, 0xCC001000u, 0xCC006000u, 0xCDFFC000u, 0xCE000000u, 0xD0000000u, 0xDFFFC000u, 0xE0000000u, 0xFFFFC000u };

int main()
{
    PPCHostApi host = {};
    host.version = PPC_HOST_API_VERSION;
    host.size = sizeof(host);
    host.mmio_read8 = mmio_read8; host.mmio_read16 = mmio_read16; host.mmio_read32 = mmio_read32;
    host.mmio_write8 = mmio_write8; host.mmio_write16 = mmio_write16; host.mmio_write32 = mmio_write32;
    host.gx_pipe_flush = gx_pipe_flush; host.ppc_mmu_translate = ppc_mmu_translate;
    const PPCGameModule* m = RecompGame_Init(&host);
    if (m->error) { puts(m->error); return 1; }
    g_ppcGuest.g_ppcPipeN = &s_pipeN;
    g_ppcGuest.g_ppcPipeBuf = s_pipe;
    uint8_t* mem[2] = { Reserve(), Reserve() };
    for (uint32_t at : WINDOWS)
        for (int side = 0; side < 2; side++)
        {
            Commit(mem[side] + at, at == 0xFFFFC000u ? 0x4000 : 0x5000);           // (one more: a single over a page's end isn't cut up)
            uint32_t x = at;
            for (uint32_t k = 0; k < 0x4000; k++) mem[side][(size_t)at + k] = (uint8_t)((x = x * 69069u + 1u) >> 24);
        }
    static PPCContext ctx[2];
    uint64_t rare = 0;
    const int rounds = %d;
    for (int n = 0; n < rounds; n++)
    {
        uint32_t kind = Any() %% 24, window = WINDOWS[Any() %% (sizeof(WINDOWS) / 4)];
        // (at the end of a page mostly, also where the registers begin and end; not at the end of all memory: nothing is behind it)
        uint32_t off = Any() %% 4 ? (Any() %% (window == 0xFFFFC000u ? 3 : 4) + 1) * 0x1000u - 12u + Any() %% 24u : 128u + Any() %% 0x3E00u;
        if (Any() %% 8 == 0) off = 0x2000u + (Any() & 0xF);
        uint32_t ea = window + off;
        uint64_t v = (uint64_t)Any() << 32 | Any();
        PPCContext& c = ctx[0];
        for (int k = 0; k < 32; k++) c.r[k] = Any();
        for (int k = 0; k < 8; k++) c.gqr[k] = Any() & 0x3F073F07u;
        if (Any() & 1) for (int k = 0; k < 8; k++) c.gqr[k] &= ~0x00040004u;
        for (int k = 0; k < 32; k++)
        {
            static const double some[] = { 0.0, -0.0, 1.0, 127.5, -129.0, 65535.9, 1e30, -1e300, 1e-320, __builtin_inf(), __builtin_nan("1"), 3.14159, -0.75 };
            c.f[k].f64 = Any() & 1 ? some[Any() %% 13] : (double)(int32_t)Any() / 65536.0;
            c.f[k].ps1 = Any() & 1 ? some[Any() %% 13] : (double)(int32_t)Any() / 65536.0;
        }
        ctx[1] = ctx[0];
        uint32_t w = Any() & 1, i = Any() & 7;
        std::vector<Call> calls[2];
        for (volatile int side = 0; side < 2; side++)
        {
            s_calls.clear();
            s_n = side ? &s_pipeN : m->vars.g_ppcPipeN;
            s_b = side ? s_pipe : m->vars.g_ppcPipeBuf;
            if (!setjmp(s_out)) (side ? theirs_access : ours_access)(ctx[side], mem[side], kind, ea, v, w, i);
            else Note(9, 0, 0);
            calls[side] = s_calls;
        }
        rare += !calls[0].empty();
        const char* why = !(calls[0] == calls[1]) ? "calls" : memcmp(&ctx[0], &ctx[1], sizeof(PPCContext)) ? "registers"
                        : *m->vars.g_ppcPipeN != s_pipeN || memcmp(m->vars.g_ppcPipeBuf, s_pipe, s_pipeN) ? "the command port" : nullptr;
        if (!why && (n %% 64 == 0 || n + 1 == rounds))
            for (uint32_t at : WINDOWS)
                if (memcmp(mem[0] + at, mem[1] + at, 0x4000)) why = "memory";
        if (why)
        {
            printf("%%s differ: access %%u, address %%08X, w %%u, gqr %%08X (round %%d)\\n", why, kind, ea, w, ctx[0].gqr[i], n);
            return 1;
        }
    }
    printf("%%d the same, %%llu of them asked the runtime\\n", rounds, (unsigned long long)rare);
}
""" % (ACCESS, 3000000)
FLAGS = ['-std=c++20', '-O2', '-w', '-fno-strict-aliasing', '-I' + os.path.join(RUNTIME, 'cpu'), '-I' + RUNTIME]


@unittest.skipUnless(CXX and 'clang' in os.path.basename(CXX[0]), 'no clang')
class MemoryAccess(unittest.TestCase):
    def test_the_library_does_what_the_program_does(self):
        with tempfile.TemporaryDirectory() as folder:
            def compiled(name, text, *flags):
                if text:
                    with open(os.path.join(folder, name), 'w', encoding='utf-8') as f:
                        f.write(text)
                    name = os.path.join(folder, name)
                out = os.path.join(folder, os.path.basename(name) + '.o')
                r = subprocess.run([*CXX, *FLAGS, *flags, '-c', name, '-o', out], capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr[-3000:])
                return out
            library = ['-DPPC_GAME_DLL', '-fno-math-errno']
            parts = [compiled('ours.cpp', OURS, *library), compiled('main.cpp', MAIN),
                     compiled(os.path.join(RUNTIME, 'cpu', 'game_dll_support.cpp'), None, *library, '-fno-builtin')]
            exe = os.path.join(folder, 'run.exe')
            r = subprocess.run([*CXX, *parts, '-o', exe], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-3000:])
            r = subprocess.run([exe], capture_output=True, text=True, timeout=300)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr[-500:])
            self.assertIn('the same', r.stdout)


if __name__ == '__main__':
    unittest.main()
