/* SPDX-License-Identifier: GPL-3.0-or-later */
/* RecompArch's VR4300 (vr4300_run.h) for the console's C++ files: that header is C and holds whole functions, so one C file
 * (n64_play.c) includes it and offers these. */
#ifndef RECOMPARCH_N64_PLAY_H
#define RECOMPARCH_N64_PLAY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct N64Cpu;
struct N64Game;

/* What the console has to do for the processor */
typedef struct N64Console
{
    int (*read)(uint32_t address, int size, uint64_t* value);      /* physical addresses; 0: nothing is there */
    int (*write)(uint32_t address, int size, uint64_t value);
    uint64_t (*timer_read)(unsigned cop0);                          /* Count (9) or Random (1), as it is now */
    void (*cop0_written)(unsigned cop0, uint64_t value);
} N64Console;

/* The processor's registers in plain form, to start it or to look at it */
typedef struct N64Registers
{
    uint64_t pc, hi, lo, r[32], f[32], cop0[32], tlb[32][4];        /* tlb: PageMask, EntryHi, EntryLo0, EntryLo1 */
    uint32_t fcr31, ll;
} N64Registers;

/* game 0: everything is interpreted */
struct N64Cpu* n64_play_new(const N64Console* console, const struct N64Game* game, const N64Registers* at);
void n64_play_free(struct N64Cpu* c);
/* Runs n instructions, fewer after n64_play_stop; how many it were */
int64_t n64_play(struct N64Cpu* c, int64_t n);
void n64_play_stop(struct N64Cpu* c);                               /* from inside N64Console's functions */
int64_t n64_play_done(const struct N64Cpu* c);                      /* instructions since the start, also asked from inside */
uint64_t n64_play_interpreted(const struct N64Cpu* c);              /* how many of them had no compiled code */
void n64_play_interrupts(struct N64Cpu* c, uint32_t lines);         /* Cause bits 10 to 15: what asks for an interrupt */
void n64_play_loaded(struct N64Cpu* c, uint32_t from, uint32_t to); /* [from, to) of memory (physical) holds something new */
int n64_play_has_code(struct N64Cpu* c, uint32_t* address);         /* whether what comes next is compiled; its address */
/* The last exception came from an address of the 64-bit kind (kernel addresses that aren't a sign-extended 32-bit one), which this
 * processor doesn't have yet: the program can't go on here (n64_console.h) */
int n64_play_too_wide(const struct N64Cpu* c);
void n64_play_registers(const struct N64Cpu* c, N64Registers* out);

#ifdef __cplusplus
}
#endif
#endif
