/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The registers of an NEC V810 (Virtual Boy; the PC-FX has the same processor). Plain C: the
 * player's game code library includes it too.
 *
 * The processor is always handed over as a pointer, never a global: two consoles on one link
 * cable can then run in one process, and the whole processor can be copied for a save state. */
#ifndef RECOMPARCH_V810_STATE_H
#define RECOMPARCH_V810_STATE_H

#include <stdint.h>

/* The program status word. Its lowest four bits are kept apart (z, s, ov, cy). */
#define V810_FPR 0x00010u /* float: a result was rounded                    */
#define V810_FUD 0x00020u /* float: underflow                               */
#define V810_FOV 0x00040u /* float: overflow                                */
#define V810_FZD 0x00080u /* float: division by zero                        */
#define V810_FIV 0x00100u /* float: no result exists                        */
#define V810_FRO 0x00200u /* float: an operand that isn't an ordinary number */
#define V810_ID 0x01000u  /* interrupts off                                 */
#define V810_AE 0x02000u  /* stop at the address in ADTRE                   */
#define V810_EP 0x04000u  /* handling an exception                          */
#define V810_NP 0x08000u  /* handling one that came while handling one      */
#define V810_PSW_KEPT 0xFF3F0u

typedef struct V810
{
    uint32_t r[32]; /* r[0] is always 0                                              */
    uint32_t pc;    /* the next instruction                                          */
    uint8_t z, s, ov, cy;
    uint32_t psw; /* the rest of the status word; bits 16-19: lowest interrupt level let in */

    uint32_t eipc, eipsw, fepc, fepsw, ecr, adtre, chcw;

    uint8_t irq;    /* what the console asks for: 0 nothing, else the interrupt's level + 1  */
    uint8_t halted; /* HALT: waiting for an interrupt                                */
    uint8_t halt_wait; /* the console says the halt has begun (V810_HALT_STOPS in v810_ops.h) */
    uint8_t fatal;  /* a third fault inside the second: only a reset helps           */
    uint8_t code_changed; /* set to 1 by the bus when a write hits memory that compiled code was made from */
    uint8_t pipe;   /* what came before, for the time of loads and stores (v810_ops.h) */
    /* The instruction cache, for its time only (v810_fetch_time): 128 lines of 8 bytes, each with the address it
     * holds (bits 10-31) and which of its two words came in (bits 0 and 1 of cache_valid). */
    uint32_t cache_tag[128];
    uint8_t cache_valid[128];

    uint64_t cycles; /* time, in the processor's own clock                           */
    uint64_t limit;  /* run until here                                               */
    void* user;      /* the console's own                                            */
} V810;

static inline uint32_t v810_get_psw(const V810* c)
{
    return c->psw | (uint32_t)c->cy << 3 | (uint32_t)c->ov << 2 | (uint32_t)c->s << 1 | c->z;
}

static inline void v810_set_psw(V810* c, uint32_t v)
{
    c->z = v & 1;
    c->s = v >> 1 & 1;
    c->ov = v >> 2 & 1;
    c->cy = v >> 3 & 1;
    c->psw = v & V810_PSW_KEPT;
}

/* As after switching on. */
static inline void v810_reset(V810* c)
{
    int i;
    for (i = 0; i < 32; i++)
        c->r[i] = 0;
    c->pc = 0xFFFFFFF0u;
    v810_set_psw(c, V810_NP);
    c->eipc = c->eipsw = c->fepc = c->fepsw = c->adtre = c->chcw = 0;
    c->ecr = 0xFFF0u;
    c->halted = c->halt_wait = c->fatal = c->pipe = c->code_changed = 0;
    for (i = 0; i < 128; i++)
        c->cache_tag[i] = 0, c->cache_valid[i] = 0;
}

#endif
