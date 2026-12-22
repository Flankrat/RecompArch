/* SPDX-License-Identifier: GPL-3.0-or-later */
/* mips_run.h: finds compiled code by address and content, runs it, and lets the interpreter do
 * the rest. Included by one C or C++ file of each console, after its bus header and its
 * interpreter, with
 *
 *   MIPS_INTERP_STEP(s)          runs one instruction (default: r3000a_step)
 *   MIPS_CODE_PTR(s, addr, len)  host pointer to len bytes of console memory, NULL if not RAM/ROM
 *   MIPS_CODE_LINE(addr)         which 16-byte line of the code map the address is in
 *   MIPS_CODE_LINES              how many lines there are
 *   MIPS_NOTE_INTERPRETED(s, pc) optional: called for every interpreted instruction
 *
 * How stale code is caught: games load overlays over each other, so an address says nothing about
 * what code is there. A compiled function carries a hash of the bytes it was made from; before its
 * first use, and again after anything wrote into its 16-byte lines, the bytes in memory are hashed
 * and compared. The store itself only looks at one byte of the code map (MIPS_CODE_WRITTEN).
 */
#ifndef RECOMPARCH_MIPS_RUN_H
#define RECOMPARCH_MIPS_RUN_H

#include <stdlib.h>
#include <string.h>

#include "mips_state.h"
#include "r3000a_cop0.h"

#ifndef MIPS_INTERP_STEP
#define MIPS_INTERP_STEP(s) r3000a_step(s)
#endif
#ifndef MIPS_NOTE_INTERPRETED
#define MIPS_NOTE_INTERPRETED(s, pc) ((void)0)
#endif

#define MIPS_MAX_PIECES 256
#define MIPS_FIND_CACHE 4096 /* a power of two */

typedef struct MipsCode
{
    const MipsPiece* piece[MIPS_MAX_PIECES];
    uint32_t base[MIPS_MAX_PIECES];
    uint32_t pieces, funcs;
    uint8_t* ok;        /* per function: 0 not looked at, 1 its bytes are in memory, 2 they aren't */
    uint8_t* line_used; /* per 16-byte line: 1 when a function that has been looked at lies there */
    struct { uint32_t pc, func; MipsFn fn; } found[MIPS_FIND_CACHE];
} MipsCode;

/* FNV-1a over 32-bit little-endian words; emit.py computes the same */
static uint32_t mips_hash_words(uint32_t h, const uint8_t* p, uint32_t len)
{
    uint32_t i;
    for (i = 0; i + 4 <= len; i += 4)
        h = (h ^ ((uint32_t)p[i] | (uint32_t)p[i + 1] << 8 | (uint32_t)p[i + 2] << 16 | (uint32_t)p[i + 3] << 24)) * 16777619u;
    return h;
}

static int mips_code_init(MipsState* s)
{
    MipsCode* c = (MipsCode*)calloc(1, sizeof *c);
    if (!c || !(c->line_used = (uint8_t*)calloc(1, MIPS_CODE_LINES))) { free(c); return 0; }
    s->code = c;
    return 1;
}
static void mips_code_free(MipsState* s)
{
    if (s->code) { free(s->code->ok); free(s->code->line_used); free(s->code); }
    s->code = NULL;
    s->code_ok = NULL;
}

/* Adds a piece. Two consoles in one process add the same pieces in the same order (a piece's
 * index is stored once per library). */
static int mips_code_add(MipsState* s, const MipsPiece* p)
{
    MipsCode* c = s->code;
    uint8_t* ok;
    if (c->pieces == MIPS_MAX_PIECES) return 0;
    if (!(ok = (uint8_t*)realloc(c->ok, c->funcs + p->func_count + 1))) return 0;
    memset(ok + c->funcs, 0, p->func_count + 1);
    s->code_ok = c->ok = ok;
    c->piece[c->pieces] = p;
    c->base[c->pieces++] = *p->base = c->funcs;
    c->funcs += p->func_count;
    return 1;
}

/* compares a function's bytes with memory and marks its lines, so a later store is noticed */
static int mips_code_verify(MipsState* s, const MipsPiece* p, uint32_t base, uint32_t func)
{
    MipsCode* c = s->code;
    const MipsFuncInfo* f = &p->funcs[func];
    uint32_t i, a, h = 2166136261u;
    for (i = f->range; i < f->range + f->count; i++)
    {
        const MipsRange* r = &p->ranges[i];
        const uint8_t* mem = (const uint8_t*)MIPS_CODE_PTR(s, r->lo, r->hi - r->lo);
        if (!mem) return 0;
        h = mips_hash_words(h, mem, r->hi - r->lo);
        for (a = r->lo & ~15u; a < r->hi; a += 16) c->line_used[MIPS_CODE_LINE(a)] = 1;
    }
    return (c->ok[base + func] = h == f->hash ? 1 : 2) == 1;
}

static MipsFn mips_code_find(MipsState* s, uint32_t pc)
{
    MipsCode* c = s->code;
    const uint32_t slot = pc >> 2 & (MIPS_FIND_CACHE - 1);
    uint32_t k;
    if (c->found[slot].pc == pc && c->found[slot].fn && c->ok[c->found[slot].func] == 1) return c->found[slot].fn;
    for (k = 0; k < c->pieces; k++)
    {
        const MipsPiece* p = c->piece[k];
        uint32_t lo = 0, hi = p->entry_count;
        while (lo < hi)
        {
            const uint32_t mid = (lo + hi) / 2;
            if (p->entries[mid].addr < pc) lo = mid + 1; else hi = mid;
        }
        if (lo < p->entry_count && p->entries[lo].addr == pc)
        {
            const uint32_t func = p->entries[lo].func, state = c->ok[c->base[k] + func];
            if (state == 1 || (state == 0 && mips_code_verify(s, p, c->base[k], func)))
            {
                c->found[slot].pc = pc;
                c->found[slot].func = c->base[k] + func;
                c->found[slot].fn = p->funcs[func].fn;
                return p->funcs[func].fn;
            }
        }
    }
    return NULL;
}

/* something wrote into a line that holds compiled code: its functions are looked at again before
 * they run, and code that is running leaves at its next block */
static void mips_code_line_written(MipsState* s, uint32_t addr)
{
    MipsCode* c = s->code;
    const uint32_t from = addr & ~15u, to = from + 16;
    uint32_t k;
    int hit = 0;
    for (k = 0; k < c->pieces; k++)
    {
        const MipsPiece* p = c->piece[k];
        uint32_t lo = 0, hi = p->range_count;
        while (lo < hi) /* the first range that ends after the line's start */
        {
            const uint32_t mid = (lo + hi) / 2;
            if (p->sorted[mid].hi <= from) lo = mid + 1; else hi = mid;
        }
        for (; lo < p->range_count && p->sorted[lo].lo < to; lo++)
        {
            hit |= c->ok[c->base[k] + p->sorted[lo].func] == 1;
            c->ok[c->base[k] + p->sorted[lo].func] = 0;
        }
    }
    c->line_used[MIPS_CODE_LINE(addr)] = 0; /* (the next look marks it again) */
    if (hit) s->limit = s->cycles;
}
/* for the console's store and DMA paths; addr is the address the code runs at */
#define MIPS_CODE_WRITTEN(s, addr) \
    do { if ((s)->code->line_used[MIPS_CODE_LINE(addr)]) mips_code_line_written(s, addr); } while (0)

/* runs until s->cycles reaches `until` (a block may end a few cycles after it) */
static void mips_run(MipsState* s, int64_t until)
{
    while (s->cycles < until)
    {
        s->limit = until; /* (a store into code pulls it in) */
        if (s->pend_reg && !s->slot)
        {
            /* compiled code left with a load on its way (one in the delay slot of `jr ra`): it can
             * land now unless the instruction here names its register */
            uint32_t w = 0;
            if (MIPS_FETCH(s, s->pc, &w) && (w >> 21 & 31) != s->pend_reg && (w >> 16 & 31) != s->pend_reg)
            {
                s->r[s->pend_reg] = s->pend_val;
                s->pend_reg = 0;
            }
        }
        if (!s->slot && !s->pend_reg)
        {
            MipsFn fn;
            if (mips_irq_due(s))
            {
#ifndef R3000A_NO_GTE
                /* an interrupt at a geometry command: the processor runs the command AND leaves
                 * EPC at it; the system's handler knows and skips it */
                uint32_t w = 0;
                if (MIPS_FETCH(s, s->pc, &w) && (w & 0xFE000000u) == 0x4A000000u && mips_cop_usable(s, 2))
                    MIPS_COP2_OP(s, w, 0);
#endif
                mips_raise(s, MIPS_EXC_INT, s->pc, 0, 0);
                continue;
            }
            if ((fn = mips_code_find(s, s->pc)) != NULL)
            {
                fn(s);
                s->npc = s->pc + 4;
                continue;
            }
        }
        MIPS_NOTE_INTERPRETED(s, s->pc);
        s->interpreted++;
        MIPS_INTERP_STEP(s);
    }
}

#endif
