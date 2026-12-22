/* SPDX-License-Identifier: GPL-3.0-or-later */
/* mips_code.h: finds compiled code by address and content. For every processor and any dispatcher:
 * mips_run.h is one, a console may bring its own. It uses the state's `code` and `code_ok`, and
 *
 *   MIPS_CODE_PTR(s, addr, len)  host pointer to len bytes of console memory, NULL if not RAM/ROM
 *   MIPS_CODE_LINE(addr)         which 16-byte line of the code map the address is in
 *   MIPS_CODE_LINES              how many lines there are
 *   MIPS_CODE_STOP(s)            optional: makes running compiled code leave at its next block
 *                                (default: its time slice is over)
 *
 * How stale code is caught: games load overlays over each other, so an address says nothing about
 * what code is there. A compiled function carries a hash of the bytes it was made from; before its
 * first use, and again after anything wrote into its 16-byte lines, the bytes in memory are hashed
 * and compared. The store itself only looks at one byte of the code map (MIPS_CODE_WRITTEN).
 * A store that changes instructions of the block it is in is noticed at the next time check: the rest of
 * the block runs as it was, as on a processor whose instruction cache still holds it.
 */
#ifndef RECOMPARCH_MIPS_CODE_H
#define RECOMPARCH_MIPS_CODE_H

#include <stdlib.h>
#include <string.h>

#include "mips_state.h"

#ifndef MIPS_CODE_STOP
#define MIPS_CODE_STOP(s) ((void)((s)->limit = (s)->cycles))
#endif

#define MIPS_MAX_PIECES 256
#define MIPS_FIND_CACHE 4096 /* a power of two */

typedef struct MipsCode
{
    const MipsPiece* piece[MIPS_MAX_PIECES];
    uint32_t base[MIPS_MAX_PIECES];
    uint32_t move[MIPS_MAX_PIECES]; /* how far a piece lies from the address it was built for */
    uint32_t pieces, funcs;
    uint8_t* ok;        /* per function: 0 not looked at, 1 its bytes are in memory, 2 they aren't */
    uint8_t* line_used; /* per 16-byte line: 1 when a function that has been looked at lies there */
    struct { uint32_t pc, func; MipsFn fn; } found[MIPS_FIND_CACHE];
} MipsCode;

/* FNV-1a over 32-bit little-endian words; emit.py computes the same */
static inline uint32_t mips_hash_words(uint32_t h, const uint8_t* p, uint32_t len)
{
    uint32_t i;
    for (i = 0; i + 4 <= len; i += 4)
        h = (h ^ ((uint32_t)p[i] | (uint32_t)p[i + 1] << 8 | (uint32_t)p[i + 2] << 16 | (uint32_t)p[i + 3] << 24)) * 16777619u;
    return h;
}

static inline int mips_code_init(MipsState* s)
{
    MipsCode* c = (MipsCode*)calloc(1, sizeof *c);
    if (!c || !(c->line_used = (uint8_t*)calloc(1, MIPS_CODE_LINES))) { free(c); return 0; }
    s->code = c;
    s->code_move = c->move;
    return 1;
}
static inline void mips_code_free(MipsState* s)
{
    if (s->code) { free(s->code->ok); free(s->code->line_used); free(s->code); }
    s->code = NULL;
    s->code_ok = NULL;
    s->code_move = NULL;
}

/* Adds a piece. Two consoles in one process add the same pieces in the same order (a piece's
 * index is stored once per library). */
static inline int mips_code_add(MipsState* s, const MipsPiece* p)
{
    MipsCode* c = s->code;
    uint8_t* ok;
    if (c->pieces == MIPS_MAX_PIECES) return 0;
    if (!(ok = (uint8_t*)realloc(c->ok, c->funcs + p->func_count + 1))) return 0;
    memset(ok + c->funcs, 0, p->func_count + 1);
    s->code_ok = c->ok = ok;
    c->piece[c->pieces] = p;
    *p->number = c->pieces;
    c->base[c->pieces++] = *p->base = c->funcs;
    c->funcs += p->func_count;
    return 1;
}
/* Says where the console loaded a piece that moves (`distance` from where it was built for); adds it
 * if it isn't there yet. The same piece can't be in two places at once. */
static inline int mips_code_add_at(MipsState* s, const MipsPiece* p, uint32_t distance)
{
    MipsCode* c = s->code;
    uint32_t k = 0;
    while (k < c->pieces && c->piece[k] != p) k++;
    if (k == c->pieces && !mips_code_add(s, p)) return 0;
    if (c->move[k] == distance) return 1;
    c->move[k] = distance;
    memset(c->ok + c->base[k], 0, p->func_count);
    memset(c->found, 0, sizeof c->found); /* (it remembers functions by their old addresses) */
    MIPS_CODE_STOP(s);
    return 1;
}

/* mips_hash_words for a piece that moves: a field the console's loader filled in counts as 0, but
 * must hold what the loader writes there (*same = 0: it doesn't, somebody changed the code) */
static inline uint32_t mips_hash_moved(const MipsPiece* p, uint32_t move, uint32_t h, const uint8_t* code_bytes, uint32_t lo, uint32_t hi, int* same)
{
    uint32_t a, n = 0, end = p->reloc_count;
    while (n < end)
    {
        const uint32_t mid = (n + end) / 2;
        if (p->relocs[mid].addr < lo) n = mid + 1; else end = mid;
    }
    for (a = lo; a < hi; a += 4, code_bytes += 4)
    {
        uint8_t word[4];
        memcpy(word, code_bytes, 4);
        if (n < p->reloc_count && p->relocs[n].addr == a)
        {
            const uint32_t to = p->relocs[n].target + move;
            const char kind = p->relocs[n++].kind;
            const uint32_t mask = kind == 'w' ? 0xFFFFFFFFu : kind == 'j' ? 0x3FFFFFFu : 0xFFFFu;
            const uint32_t want = (kind == 'h' ? (to + 0x8000u) >> 16 : kind == 'j' ? to >> 2 : to) & mask;
            const unsigned flip = p->big_endian ? 3u : 0u;
            uint32_t w = 0;
            unsigned i;
            for (i = 0; i < 4; i++) w |= (uint32_t)word[i ^ flip] << 8 * i;
            if ((w & mask) != want) *same = 0;
            w &= ~mask;
            for (i = 0; i < 4; i++) word[i ^ flip] = (uint8_t)(w >> 8 * i);
        }
        h = mips_hash_words(h, word, 4);
    }
    return h;
}

/* compares a function's bytes with memory and marks its lines, so a later store is noticed */
static inline int mips_code_verify(MipsState* s, uint32_t piece, uint32_t func)
{
    MipsCode* c = s->code;
    const MipsPiece* p = c->piece[piece];
    const uint32_t move = c->move[piece];
    const MipsFuncInfo* f = &p->funcs[func];
    uint32_t i, a, h = 2166136261u;
    int same = 1;
    for (i = f->range; i < f->range + f->count; i++)
    {
        const MipsRange* r = &p->ranges[i];
        const uint32_t lo = r->lo + move, hi = r->hi + move;
        const uint8_t* code_bytes = (const uint8_t*)MIPS_CODE_PTR(s, lo, hi - lo);
        if (!code_bytes) return 0;
        h = p->reloc_count ? mips_hash_moved(p, move, h, code_bytes, r->lo, r->hi, &same) : mips_hash_words(h, code_bytes, hi - lo);
        for (a = lo & ~15u; a < hi; a += 16) c->line_used[MIPS_CODE_LINE(a)] = 1;
    }
    return (c->ok[c->base[piece] + func] = same && h == f->hash ? 1 : 2) == 1;
}

static inline MipsFn mips_code_find(MipsState* s, uint32_t pc)
{
    MipsCode* c = s->code;
    const uint32_t slot = pc >> 2 & (MIPS_FIND_CACHE - 1);
    uint32_t k;
    if (c->found[slot].pc == pc && c->found[slot].fn && c->ok[c->found[slot].func] == 1) return c->found[slot].fn;
    for (k = 0; k < c->pieces; k++)
    {
        const MipsPiece* p = c->piece[k];
        const uint32_t built = pc - c->move[k];
        uint32_t lo = 0, hi = p->entry_count;
        while (lo < hi)
        {
            const uint32_t mid = (lo + hi) / 2;
            if (p->entries[mid].addr < built) lo = mid + 1; else hi = mid;
        }
        if (lo < p->entry_count && p->entries[lo].addr == built)
        {
            const uint32_t func = p->entries[lo].func, state = c->ok[c->base[k] + func];
            if (state == 1 || (state == 0 && mips_code_verify(s, k, func)))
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
static inline void mips_code_line_written(MipsState* s, uint32_t addr)
{
    MipsCode* c = s->code;
    uint32_t k;
    int hit = 0;
    for (k = 0; k < c->pieces; k++)
    {
        const MipsPiece* p = c->piece[k];
        const uint32_t from = (addr & ~15u) - c->move[k], to = from + 16;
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
    if (hit) MIPS_CODE_STOP(s);
}
/* for the console's store and DMA paths; addr is the address the code runs at */
#define MIPS_CODE_WRITTEN(s, addr) \
    do { if ((s)->code->line_used[MIPS_CODE_LINE(addr)]) mips_code_line_written(s, addr); } while (0)

#endif
