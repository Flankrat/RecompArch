/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "n64_play.h"
#include "n64_library.h"

#include <stdlib.h>

typedef struct Player
{
    N64Cpu c;                             /* first: a Player is reached by its N64Cpu */
    N64Console console;
    const N64Piece* const* pieces;
    int count;
    uint32_t lo, hi;                      /* the memory that holds compiled code, as physical addresses */
} Player;

/* All of memory is the console's: its words lie there in the PC's byte order, which N64Cpu's own `ram` can't be */
static int read_(N64Cpu* c, uint32_t a, int size, uint64_t* v) { return ((Player*)c)->console.read(a, size, v); }
static int write_(N64Cpu* c, uint32_t a, int size, uint64_t v) { return ((Player*)c)->console.write(a, size, v); }
static void cop0_read_(N64Cpu* c, unsigned n) { c->cop0[n] = ((Player*)c)->console.timer_read(n); }
static void cop0_write_(N64Cpu* c, unsigned n) { ((Player*)c)->console.cop0_written(n, c->cop0[n]); }

N64Cpu* n64_play_new(const N64Console* console, const N64Game* game, const N64Registers* at)
{
    Player* p = (Player*)calloc(1, sizeof(Player));
    if (!p) return 0;
    N64Cpu* c = &p->c;
    p->console = *console;
    p->pieces = game ? game->pieces : 0;
    p->count = game ? (int)game->count : 0;
    p->lo = ~0u;
    for (int n = 0; n < p->count; n++)
    {
        const N64Piece* piece = p->pieces[n];
        for (uint32_t k = 0; k < piece->function_count; k++)
            for (uint32_t r = 0; r < piece->functions[k].ranges; r++)
            {
                const N64Range* range = &piece->ranges[piece->functions[k].first_range + r];
                /* (code at an address the TLB maps can lie anywhere) */
                const int mapped = range->lo >> 30 != 2;
                const uint32_t lo = mapped ? 0 : range->lo & 0x1FFFFFFF, hi = mapped ? 0x1FFFFFFF : range->hi & 0x1FFFFFFF;
                if (lo < p->lo) p->lo = lo;
                if (hi > p->hi) p->hi = hi;
            }
    }
    c->io_read = read_;
    c->io_write = write_;
    c->cop0_read = cop0_read_;
    c->cop0_write = cop0_write_;
    c->pc = at->pc;
    c->hi = at->hi;
    c->lo = at->lo;
    memcpy(c->r, at->r, sizeof c->r);
    memcpy(c->f, at->f, sizeof c->f);
    memcpy(c->cop0, at->cop0, sizeof c->cop0);
    memcpy(c->tlb, at->tlb, sizeof c->tlb);
    c->fcr31 = at->fcr31;
    c->ll = at->ll;
    c->code_changed = 1;                  /* (a library may have been used before: forget what it had found) */
    return c;
}
void n64_play_free(N64Cpu* c) { free(c); }
int64_t n64_play(N64Cpu* c, int64_t n) { return n64_run(c, ((Player*)c)->pieces, ((Player*)c)->count, n); }
void n64_play_stop(N64Cpu* c) { n64_stop(c); }
int64_t n64_play_done(const N64Cpu* c) { return n64_now(c); }
uint64_t n64_play_interpreted(const N64Cpu* c) { return c->interpreted; }
void n64_play_interrupts(N64Cpu* c, uint32_t lines) { c->cop0[C0_CAUSE] = (c->cop0[C0_CAUSE] & ~0xFC00ull) | (lines & 0xFC00); }
void n64_play_loaded(N64Cpu* c, uint32_t from, uint32_t to)
{
    if (from < ((Player*)c)->hi && to > ((Player*)c)->lo) n64_code_changed(c);
}
int n64_play_has_code(N64Cpu* c, uint32_t* address)
{
    *address = (uint32_t)c->pc;
    return c->in_branch || n64_mode(c) ? 1 : n64_find(c, ((Player*)c)->pieces, ((Player*)c)->count) != 0;
}
int n64_play_too_wide(const N64Cpu* c)
{
    const uint64_t bad = c->cop0[C0_BADVADDR];
    const uint32_t code = c->last & 0xFF;
    return c->raised && (code == X_ADEL || code == X_ADES) && bad >> 62 == 2 && bad != SX(bad);
}
void n64_play_registers(const N64Cpu* c, N64Registers* out)
{
    out->pc = c->pc;
    out->hi = c->hi;
    out->lo = c->lo;
    memcpy(out->r, c->r, sizeof c->r);
    memcpy(out->f, c->f, sizeof c->f);
    memcpy(out->cop0, c->cop0, sizeof c->cop0);
    memcpy(out->tlb, c->tlb, sizeof c->tlb);
    out->fcr31 = c->fcr31;
    out->ll = c->ll;
}
