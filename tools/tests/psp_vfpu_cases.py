# SPDX-License-Identifier: GPL-3.0-or-later
"""Made-up test cases for the PSP processor's code writer (tools/mips/allegrex.py, vfpu.py).

Each case is one instruction with random fields, often with random prefixes in front of it. The code
writer turns it into a C function; program() is the C++ program that runs every function on random
registers and memory and prints one line per case with a checksum of everything it may have changed.
The same cases run through PPSSPP's interpreter gave tools/tests/data/psp_golden.json (made by the
toolbox's psp/allegrex_lockstep, which holds the comparison with PPSSPP itself), so
test_psp_vfpu.py can tell, without PPSSPP, that the written code still gives the same results.

Nothing here comes from a game: the words are random numbers.
"""
import random

from mips import allegrex, emit, flow, isa, vfpu

# Memory accesses and the alignment their address needs
_MEMORY = {'lv_s': 4, 'sv_s': 4, 'lvl_q': 4, 'lvr_q': 4, 'svl_q': 4, 'svr_q': 4, 'lv_q': 16, 'sv_q': 16, 'lwc1': 4, 'swc1': 4,
           'll': 4, 'sc': 4, 'lw': 4, 'sw': 4, 'lh': 2, 'lhu': 2, 'sh': 2, 'lb': 1, 'lbu': 1, 'sb': 1, 'lwl': 1, 'lwr': 1, 'swl': 1, 'swr': 1}
MEMORY_BASE = 0x08900000
MEMORY_SIZE = 1024
STATES = 24         # random starting states per case


def _word(rng, name, mask, match, size=None):
    """One random word of an instruction; size: 0-3 for a single, pair, triple or quad"""
    word = match | (rng.getrandbits(32) & ~mask & 0xFFFFFFFF)
    if size is not None and match >> 26 in (24, 25, 27, 52, 60):
        word = word & ~0x8080 | (size & 1) << 7 | (size >> 1) << 15
    if name in _MEMORY:     # an address inside the test memory: any register but r0, a small offset
        offset = rng.randrange(-256, 256, _MEMORY[name]) & 0xFFFF
        low = 3 if name[1] == 'v' else 0        # (the vector unit keeps part of the register number there)
        word = word & (0xFC1F0000 | low) | rng.randrange(1, 32) << 21 | offset
    elif name in ('mfv', 'mtv', 'vmfvc', 'vmtvc') and rng.random() < 0.5:   # half of them on control registers
        field = 0x80 | rng.randrange(20)
        word = word & ~0xFF | field if name in ('mfv', 'mtv') else \
            word & ~(0x7F << 8) | (field & 0x7F) << 8 if name == 'vmfvc' else word & ~0x7F | field & 0x7F
    elif name[0] == 'v' and match >> 26 in (24, 25, 27, 52, 60) and rng.random() < 0.6:
        # operands and result in the same 4x4 matrix, so that they often share registers
        matrix = (word >> 10) & 7
        for shift in (2, 18):
            bits = 7 << shift & ~mask
            word = word & ~bits | matrix << shift & bits
        if name == 'vrot' and rng.random() < 0.6:       # the angle in one of the registers written: a rule of its own
            lanes = 1 + ((word >> 7) & 1) + ((word >> 14) & 2)
            target = rng.choice(vfpu.vector_regs(word & 0x7F, lanes))
            own = next(r for r in range(128) if vfpu.vector_regs(r, 1)[0] == target)
            word = word & ~(0x7F << 8) | own << 8
    return word


def cases(per_instruction=12, seed=20261222):
    """[(name, [words])]: always the same ones for the same arguments."""
    rng = random.Random(seed)
    out = []
    skip = set(allegrex.interpreted_only()) | {'cache'}
    for row in allegrex.ALLEGREX.rows:
        name, mask, match = row.name, row.mask, row.match
        if name in skip or row.flow:
            continue
        for i in range(per_instruction * (6 if name == 'vrot' else 1)):   # (vrot has the most special cases)
            words = []
            if name[0] == 'v' and i % 3:
                for prefix in (0, 1, 2):
                    if rng.random() < 0.6:
                        value = rng.getrandbits(20)
                        if i % 3 == 1 and prefix < 2:     # one that games would use: every lane exists, no constants
                            value = value & 0xF0F00 | 0xE4
                        words.append(0xDC000000 | prefix << 24 | value & (0xFFF if prefix == 2 else 0xFFFFF))
            words.append(_word(rng, name, mask, match, i // 3 % 4))
            if name in ('mtv', 'vmtvc') or name.startswith('vpfx'):
                # what a prefix loaded from a register does is only seen in the next instruction
                words.append(_word(rng, 'vadd', 0xFF800000, 0x60000000))
            if name in ('ctc1', 'div.s'):           # what they leave in the float unit's control register
                words.append(_word(rng, 'cfc1', 0xFFE0F800, 0x4440F800))
            if name == 'cfc1' and i < 2:            # register 0 says which unit this is
                words[-1] &= ~(31 << 11)
            if name == 'll':
                words.append(_word(rng, 'sc', 0xFC000000, 0xE0000000))
            out.append((name, words))
    # rare enough that chance may leave it out: a T prefix alone, naming a lane vrot's operand doesn't have
    out.append(('vrot', [0xDD0000E5, 0xF3A4A184]))
    return out


class _Context(emit.BlockWriter):
    """What the meaning plug works with, for instructions on their own: no block, and nothing traps"""

    def __init__(self):
        super().__init__(emit.FunctionWriter(flow.Program(allegrex.ALLEGREX, [], []), 'alone'), None)

    def trap(self, *_args, **_more):
        return ';'

    def leave_as_is(self):
        return ';'


def function(index, words):
    """One case as a C++ function."""
    ctx = _Context()
    lines = []
    for word in words:
        lines += allegrex.emit(isa.decode(word, allegrex.ALLEGREX), ctx)
    end, _interpreter = ctx.scratch.get('prefixes', vfpu.Prefixes()).finish()
    return f'static void case{index}(State* s)\n{{\n    ' + '\n    '.join(lines + end) + '\n}\n'


# What the console's own header will define, on a plain struct
HEAD = r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "psp/allegrex_ops.h"
#include "psp/fpu_ops.h"
#include "psp/vfpu_ops.h"

struct State
{
    uint32_t r[32], hi, lo, v[128], ctrl[16], f[32], fcr31, fcond, ll;
    alignas(16) uint8_t mem[%d];
};
typedef State MipsState;
static uint32_t Load(State* s, uint32_t at, uint32_t size) { uint32_t v = 0; memcpy(&v, s->mem + (at - 0x%Xu), size); return v; }
static void Store(State* s, uint32_t at, uint32_t v, uint32_t size) { memcpy(s->mem + (at - 0x%Xu), &v, size); }
void Interpret(State* s, uint32_t word);
#define R32(n) (s->r[n])
#define W32(n, value) (s->r[n] = (value))
#define MIPS_HI (s->hi)
#define MIPS_LO (s->lo)
#define MIPS_V(n) (s->v[n])
#define MIPS_VCTRL(n) (s->ctrl[n])
#define MIPS_F(n) (s->f[n])
#define MIPS_FCR31 (s->fcr31)
#define MIPS_FCOND (s->fcond)
#define MIPS_LLBIT (s->ll)
#define MIPS_LD8(s, at, left) Load(s, at, 1)
#define MIPS_LD16(s, at, left) Load(s, at, 2)
#define MIPS_LD32(s, at, left) Load(s, at, 4)
#define MIPS_ST8(s, at, value, left) Store(s, at, value, 1)
#define MIPS_ST16(s, at, value, left) Store(s, at, value, 2)
#define MIPS_ST32(s, at, value, left) Store(s, at, value, 4)
#define MIPS_ALIGN16(s, at) ((void)(at))
#define MIPS_ALIGN_CHECK 0
#define MIPS_INTERP(s, word) Interpret(s, word)
#define MIPS_STATE_FROM_CONSOLE
#include "mips/mips_ops.h"
''' % (MEMORY_SIZE, MEMORY_BASE, MEMORY_BASE)

# Random states (always the same ones), and the checksum
TAIL = r'''
static uint64_t g_seed;
static uint32_t Next()
{
    g_seed ^= g_seed << 13; g_seed ^= g_seed >> 7; g_seed ^= g_seed << 17;
    return (uint32_t)(g_seed >> 16);
}
// Half ordinary numbers, the rest what code gets wrong: zeros, limits, infinities, NaNs, denormals, any bits
static uint32_t NextFloat()
{
    static const uint32_t special[] = {0, 0x80000000, 0x3F800000, 0xBF800000, 0x7F800000, 0xFF800000, 0x7F800001, 0xFF800001, 0x7FC00000,
                                       0xFFC01234, 1, 0x80000001, 0x007FFFFF, 0x00800000, 0x80800000, 0x7F7FFFFF, 0xFF7FFFFF, 0x3F000000, 0x40000000};
    const uint32_t pick = Next() %% (ORDINARY ? 10 : 16);
    if (pick < 8) return (Next() & 0x807FFFFF) | ((112 + Next() %% 32) << 23);
    if (pick < 10) { const float f = (float)((int)(Next() %% 2001) - 1000) * 0.25f; uint32_t u; memcpy(&u, &f, 4); return u; }
    if (pick < 13) return special[Next() %% (sizeof(special) / 4)];
    return Next();
}
void MakeState(State* s, uint32_t index, uint32_t round, bool addresses)
{
    g_seed = 0x9E3779B97F4A7C15ull * (index * 64ull + round + 1);
    for (int i = 0; i < 8; i++) Next();
    memset(s, 0, sizeof(*s));
    for (int i = 1; i < 32; i++) s->r[i] = addresses ? 0x%Xu + %d / 2 + (Next() %% 4) * 16 : (Next() & 1 ? Next() : NextFloat());
    s->hi = Next(); s->lo = Next();
    for (uint32_t& v : s->v) v = NextFloat();
    s->ctrl[0] = s->ctrl[1] = 0xE4;     // no prefix waiting
    s->ctrl[3] = Next() & 0x3F;
    s->ctrl[4] = Next();
    s->ctrl[7] = 0x7772CEAB;
    for (int i = 8; i < 16; i++) s->ctrl[i] = 0x3F800000 | (Next() & 0xFFFFF);
    for (uint32_t& f : s->f) f = NextFloat();
    s->fcr31 = Next() & 0x0101FFFC & ~(FLUSH ? 0u : 1u << 24);      // half of the states round to nearest, as games do
    if (Next() & 1) s->fcr31 |= Next() & 3;
    s->fcond = Next() & 1;
    s->ll = Next() & 1;
    for (int i = 0; i < %d; i += 4) { const uint32_t v = NextFloat(); memcpy(s->mem + i, &v, 4); }
}
// Which NaN comes out of plain float arithmetic depends on the PC, so all NaNs count the same
static uint32_t Plain(uint32_t u) { return (u & 0x7FFFFFFF) > 0x7F800000 ? 0x7FC00000 : u; }
uint64_t Checksum(uint64_t h, const State* s)
{
    auto add = [&h](uint32_t u) { h = (h ^ Plain(u)) * 0x100000001B3ull; h ^= h >> 29; };
    for (uint32_t r : s->r) add(r);
    add(s->hi); add(s->lo);
    for (uint32_t v : s->v) add(v);
    for (uint32_t c : s->ctrl) add(c);
    for (uint32_t f : s->f) add(f);
    add(s->fcr31); add(s->fcond); add(s->ll);
    for (int i = 0; i < %d; i += 4) { uint32_t v; memcpy(&v, s->mem + i, 4); add(v); }
    return h;
}
''' % (MEMORY_BASE, MEMORY_SIZE, MEMORY_SIZE, MEMORY_SIZE)


def tables(all_cases):
    """The functions and the list of them."""
    text = [function(i, words) for i, (_name, words) in enumerate(all_cases)]
    text.append('struct Case { const char* name; void (*run)(State*); bool addresses; uint32_t words[5]; int count; };')
    text.append('const Case g_cases[] = {')
    for i, (name, words) in enumerate(all_cases):
        text.append(f'    {{"{name}", case{i}, {"true" if name in _MEMORY else "false"}, {{{", ".join(vfpu.hexu(w) for w in words)}}}, {len(words)}}},')
    text.append('};')
    text.append('const int g_caseCount = %d;' % len(all_cases))
    return '\n'.join(text) + '\n'


# The stand-alone program: "name checksum" per case. An instruction the writer leaves to the
# interpreter is a known one here: vadd without prefixes is all that follows a prefix from a register,
# and this program has no interpreter, so those cases print "-".
MAIN = r'''
static bool g_interpreted;
void Interpret(State*, uint32_t) { g_interpreted = true; }
int main()
{
    static State s;
    for (int i = 0; i < g_caseCount; i++)
    {
        uint64_t h = 0xCBF29CE484222325ull;
        g_interpreted = false;
        for (int round = 0; round < %d; round++)
        {
            MakeState(&s, (uint32_t)i, (uint32_t)round, g_cases[i].addresses);
            g_cases[i].run(&s);
            h = Checksum(h, &s);
        }
        if (g_interpreted) printf("%%s -\n", g_cases[i].name);
        else printf("%%s %%016llx\n", g_cases[i].name, (unsigned long long)h);
    }
    return 0;
}
''' % STATES


def program(all_cases, like_base=True, ordinary=False, flush=False):
    """like_base: calculate as PPSSPP's interpreter does (vfpu_ops.h); ordinary: no NaNs, infinities,
    denormals or random bits among the numbers; flush: also states whose float unit drops tiny results"""
    return (('#define VFPU_LIKE_BASE\n' if like_base else '') + f'#define ORDINARY {int(ordinary)}\n#define FLUSH {int(flush)}\n'
            + HEAD + TAIL + tables(all_cases) + MAIN)
