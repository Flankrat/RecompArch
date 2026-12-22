/* SPDX-License-Identifier: MIT */
/* code_table.h: which compiled code belongs to the bytes that are in memory now.
 *
 * WHY
 * N64 games load many pieces of code to the same address one after another, so an address alone never says which
 * compiled code is right. Each function is therefore known by its address AND the bytes it was made from (a hash).
 * It is "live" while memory holds exactly those bytes; a game that changes one instruction loses that one function,
 * not the rest. Memory is looked at again when the game clears the instruction cache (the hardware requires that
 * after loading code) or wrote into bytes that live code was made from. */
#ifndef RECOMPARCH_N64_CODE_TABLE_H
#define RECOMPARCH_N64_CODE_TABLE_H
#include "vr4300.h"

typedef void (*N64CompiledFn)(N64Cpu* s);
typedef struct N64Entry { uint32_t pc, function; N64CompiledFn fn; } N64Entry;   /* one block that can be entered */
typedef struct N64Function { uint32_t start, size, first; uint64_t hash; } N64Function;   /* first: its first word */
typedef struct N64Piece                    /* what the game loads in one go                        */
{
    uint32_t start, size;                  /* its compiled range in memory (KSEG0 address, bytes)  */
    const N64Function* functions;
    const N64Entry* entries;               /* sorted by pc; `function` counts within the piece     */
    uint32_t function_count, entry_count;
} N64Piece;
/* What a game's library hands over. `abi` is the size of N64Cpu, so a library built for another layout is refused. */
typedef struct N64GameCode { uint32_t abi, piece_count, function_count; const N64Piece* pieces; } N64GameCode;

/* What is live now. The caller gives the memory: one byte per function and one number per piece. */
typedef struct N64Live { uint8_t* functions; uint32_t* pieces; uint32_t piece_count; } N64Live;

/* 64-bit FNV-1a over the big-endian words. Written the same way in tools/n64/n64_recompile.py. */
N64_NOINLINE uint64_t n64_hash(const uint8_t* p, uint32_t size)
{
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint32_t i = 0; i + 4 <= size; i += 4)
    {
        uint32_t w;
        __builtin_memcpy(&w, p + i, 4);
        h = (h ^ N64_BSWAP4(w)) * 0x100000001B3ull;
    }
    return h;
}

/* Looks which functions are in memory and marks their lines. Returns how many are. */
N64_NOINLINE uint32_t n64_refresh(N64Cpu* s, const N64GameCode* g, N64Live* live)
{
    uint32_t total = 0, base = 0;
    for (uint32_t i = 0; i < s->ram_size >> 5; i++) s->code_lines[i] = 0;
    live->piece_count = 0;
    for (uint32_t i = 0; i < g->piece_count; base += g->pieces[i++].function_count)
    {
        const N64Piece* p = &g->pieces[i];
        uint32_t here = 0;
        for (uint32_t k = 0; k < p->function_count; k++)
        {
            const N64Function* f = &p->functions[k];
            uint32_t pa = f->start & 0x1FFFFFFFu;
            int yes = pa < s->ram_size && f->size <= s->ram_size - pa && (uint32_t)n64_get(s->ram + pa, 4) == f->first &&
                      n64_hash(s->ram + pa, f->size) == f->hash;
            live->functions[base + k] = (uint8_t)yes;
            if (!yes) continue;
            here++;
            for (uint32_t line = pa >> 5; line <= (pa + f->size - 1) >> 5; line++) s->code_lines[line] = 1;
        }
        if (here) live->pieces[live->piece_count++] = i;
        total += here;
    }
    s->code_written = 0;
    return total;
}
/* The compiled block at pc, or NULL. Call n64_refresh first when code_written is set. */
N64_NOINLINE N64CompiledFn n64_find(const N64GameCode* g, const N64Live* live, uint32_t pc)
{
    uint32_t base = 0, at = 0;
    for (uint32_t i = 0; i < live->piece_count; i++)
    {
        const N64Piece* p;
        while (at < live->pieces[i]) base += g->pieces[at++].function_count;
        p = &g->pieces[at];
        if (pc - p->start >= p->size) continue;
        uint32_t lo = 0, hi = p->entry_count;
        while (lo < hi)
        {
            uint32_t mid = (lo + hi) / 2;
            if (p->entries[mid].pc < pc) lo = mid + 1; else hi = mid;
        }
        if (lo < p->entry_count && p->entries[lo].pc == pc && live->functions[base + p->entries[lo].function])
            return p->entries[lo].fn;
    }
    return NULL;
}

#endif
