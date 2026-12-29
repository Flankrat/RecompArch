/* SPDX-License-Identifier: GPL-3.0-or-later
 * Runs translated N64 code, and interprets what isn't translated.
 *
 *   n64_run(&cpu, pieces, count, n)    n instructions, exactly: when fewer are left than the next block has, its first
 *                                      ones are interpreted. Fewer only after n64_stop.
 *   n64_stop(&cpu)                     from io_read, io_write or cop0_write, as often as you like: n64_run returns after the
 *                                      instruction at work (one in a delay slot: after the jump), translated or interpreted.
 *                                      From cop0_read: after this block
 *   n64_now(&cpu)                      how many instructions n64_run has done so far, all calls together
 *   n64_step(&cpu)                     one instruction, interpreted
 *
 * Between two blocks everything is in N64Cpu and nothing on the host's stack, so a program can be left at any block
 * and continued later, and a game's thread switch is only another address (requirement 6). An address doesn't say
 * which code is there (requirement 7): before a function is entered, the bytes in memory are compared with those it
 * was made from, by a checksum. The answer is kept until the program clears the instruction cache or changes the TLB;
 * a console that loads code itself, or sets Status bit ERL itself, can say so with n64_code_changed. Translated code is for kernel mode, where the
 * games run; user and supervisor mode are interpreted, and so is code at an address that isn't a sign-extended 32-bit one
 * (64-bit addressing; loads and stores there are translated like any other).
 *
 * Time isn't in here, because how long an instruction takes is the console's affair. A console adds the timer so: Count is
 * the value last written plus the time since then, worked out from n64_now in cop0_read. It runs n64_run just as far as
 * Count needs to reach Compare, and then sets Cause bit 15 (cop0[C0_CAUSE] |= 0x8000); the next n64_run takes the interrupt.
 * When the program writes Count or Compare, cop0_write calls n64_stop, and the console works out anew how far to run.
 * Writing Compare has cleared bit 15 by then. tools/tests/test_n64_emit.py has such a console (class Timer).
 * Any other device that asks for an interrupt while it is read or written sets its bit in Cause and calls n64_stop:
 * translated code looks for interrupts only where it is entered.
 * So a program runs instruction for instruction the same, translated or not: a device sees the same time, an interrupt comes
 * at the same place. */
#ifndef N64_VR4300_RUN_H
#define N64_VR4300_RUN_H
#include "vr4300_ops.h"

typedef void (*N64Code)(N64Cpu*);
typedef struct { uint32_t lo, hi; } N64Range;                                   /* bytes a function was made from */
typedef struct { N64Code code; uint32_t start; uint32_t first_range, ranges; uint64_t sum; } N64Function;
typedef struct { uint32_t address, function; } N64Entry;                        /* where a function can be entered */
typedef struct {
    const char* name;
    const N64Function* functions; const N64Range* ranges; const N64Entry* entries;      /* entries by address */
    uint32_t function_count, entry_count;
    uint8_t* state;                                                             /* per function: 0 not looked, 1 there, 2 not */
} N64Piece;

int n64_step(N64Cpu* c);                                                        /* made by n64_emit.py; 1: an exception */

/* At a block's start in translated code: stop here, or count its instructions. */
#define N64_BLOCK(c, pc_, n) do { if (N64_UNLIKELY((c)->budget < (n))) { (c)->pc = SX(pc_); (c)->budget = -(c)->budget - 1; return; } \
    (c)->budget -= (n); } while (0)
/* An instruction that can raise an exception; left: those of the block after it, already counted. */
#define N64_TRY(c, call, pc_, slot, left) do { if (N64_UNLIKELY(call)) { (c)->budget += (left); n64_raise(c, SX(pc_), slot); return; } } while (0)

/* After an instruction in which the console may have called n64_stop: leave before the next one, if it has. */
#define N64_STOPPED(c, next, left) do { if (N64_UNLIKELY((c)->stop)) { (c)->pc = SX(next); (c)->budget += (left); return; } } while (0)

/* Inside translated code: a jump whose delay slot can't be translated. Both are interpreted; both have been counted. */
#define N64_STEP_JUMP(c, pc_) do { (c)->pc = SX(pc_); if (n64_step(c) || !(c)->in_branch) (c)->budget += 1; else n64_step(c); return; } while (0)

/* (what is left goes to `held`, so that the next block finds nothing. Called again, it adds what has come back since) */
static inline void n64_stop(N64Cpu* c) { c->held = (c->stop ? c->held : 0) + c->budget; c->budget = 0; c->stop = 1; }
static inline void n64_code_changed(N64Cpu* c) { c->code_changed = 1; }
/* Not counting the instruction at work. Exact in all four: translated code counts a block at its beginning, and says in `ahead`
 * how much of it is still to come. */
static inline int64_t n64_now(const N64Cpu* c)
{
    return c->ran + (c->asked ? c->asked - c->budget - (c->stop ? c->held : 0) - c->ahead - 1 : 0);
}

static uint64_t n64_checksum(N64Cpu* c, const N64Range* r, uint32_t count)
{
    uint64_t h = 0xCBF29CE484222325ull, v;
    for (; count--; r++)
        for (uint32_t a = r->lo; a < r->hi; a += 4) {
            uint32_t p, x_code = c->x_code;
            uint64_t hi = c->cop0[C0_ENTRYHI], context = c->cop0[C0_CONTEXT], longer = c->cop0[C0_XCONTEXT];
            if (n64_address(c, SX(a), 0, &p) || n64_phys_read(c, p, 4, &v)) {
                c->cop0[C0_ENTRYHI] = hi; c->cop0[C0_CONTEXT] = context;
                c->cop0[C0_XCONTEXT] = longer; c->x_code = x_code;                  /* (only a look) */
                return 0;
            }
            h = (h ^ v) * 0x100000001B3ull;
        }
    return h;
}

static N64Code n64_find(N64Cpu* c, const N64Piece* const* pieces, int count)
{
    uint32_t at = (uint32_t)c->pc;
    if (c->pc != SX(at)) return 0;
    for (int n = 0; n < count; n++) {
        const N64Piece* p = pieces[n];
        uint32_t lo = 0, hi = p->entry_count;
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2;
            if (p->entries[mid].address < at) lo = mid + 1; else hi = mid;
        }
        if (lo == p->entry_count || p->entries[lo].address != at) continue;
        const uint32_t k = p->entries[lo].function;
        const N64Function* f = &p->functions[k];
        if (!p->state[k]) p->state[k] = n64_checksum(c, p->ranges + f->first_range, f->ranges) == f->sum ? 1 : 2;
        if (p->state[k] == 1) return f->code;
    }
    return 0;
}

/* Returns how many instructions were really run: n, or after n64_stop fewer, but at least 1. */
static __attribute__((unused)) int64_t n64_run(N64Cpu* c, const N64Piece* const* pieces, int count, int64_t n)
{
    int64_t left = n;
    c->stop = 0;
    c->asked = n;
    c->ahead = 0;
    while (left > 0 && !c->stop) {
        if (c->code_changed) {
            for (int k = 0; k < count; k++) memset(pieces[k]->state, 0, pieces[k]->function_count);
            c->code_changed = 0;
        }
        n64_interrupt(c);
        c->budget = left - 1;                                           /* (for n64_now and n64_stop in the calls below) */
        N64Code code = c->in_branch || n64_mode(c) ? 0 : n64_find(c, pieces, count);
        if (!code || c->stop) {                                         /* (stopped by io_read while the bytes were compared) */
            n64_step(c);
            c->interpreted++;
            left--;
            continue;
        }
        c->budget = left;
        code(c);
        left = c->budget < 0 ? -c->budget - 1 : c->budget;
        if (c->stop) { left += c->held; break; }
        if (c->budget >= 0) continue;
        for (; left > 0 && !c->stop; left--) {                          /* the next block is longer than what is left */
            n64_interrupt(c);
            c->budget = left - 1;
            n64_step(c);
            c->interpreted++;
        }
    }
    c->ran += n - left;
    c->asked = 0;
    return n - left;
}
#endif
