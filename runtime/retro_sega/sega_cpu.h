/* SPDX-License-Identifier: GPL-3.0-or-later */
/* RecompArch's 68000 and Z80 inside BlastEm's Sega consoles: what recompiled game code needs.
 *
 * BlastEm keeps every console's time in master clock ticks; a processor's own clock is a fraction
 * of that (68000: 1/7, Z80: 1/15). Our processors count their own clock. `offset` joins the two:
 *     master ticks = cpu->cycles * divider + offset      (32 bits, as BlastEm counts)
 * Whatever the console adds or takes away (memory refresh, waiting for a bus, BlastEm setting its
 * clocks back every few minutes) goes into `offset`; cpu->cycles only ever counts instructions.
 *
 * Plain C or C++; nothing of BlastEm's is needed to compile game code. */
#ifndef RECOMPARCH_SEGA_CPU_H
#define RECOMPARCH_SEGA_CPU_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Part of m68k_context and z80_context; cpu->user points to it. */
typedef struct SegaCpuBus
{
    uint32_t offset;     /* see above                                                    */
    uint32_t deadline;   /* cpu->limit was worked out for this many master ticks         */
    uint32_t fetched;    /* 68000: where recompiled code last read a program word        */
    uint32_t sr_written; /* 68000: the program wrote the status register                 */
    uint64_t compiled;   /* instructions recompiled code has carried out                 */
} SegaCpuBus;
#define SEGA_COUNT_COMPILED(c) ((void)((SegaCpuBus*)(c)->user)->compiled++)

struct M68k;
struct Z80;
struct M68kBlock;
struct Z80Block;

/* The functions compiled code calls. A game's library can't link to the program, so there they come
 * through a table the program hands over (sega_game.h); inside the program they are called directly. */
#define SEGA_CALLS(X)                                                                                        \
    X(uint32_t, m68k_rd16, (struct M68k * c, uint32_t a), (c, a))                                            \
    X(uint32_t, m68k_rd8, (struct M68k * c, uint32_t a), (c, a))                                             \
    X(void, m68k_wr16, (struct M68k * c, uint32_t a, uint32_t v), (c, a, v))                                 \
    X(void, m68k_wr8, (struct M68k * c, uint32_t a, uint32_t v), (c, a, v))                                  \
    X(uint32_t, m68k_tas, (struct M68k * c, uint32_t a), (c, a))                                             \
    X(uint32_t, m68k_iack, (struct M68k * c, uint32_t level), (c, level))                                    \
    X(void, m68k_reset_line, (struct M68k * c), (c))                                                         \
    X(void, m68k_sr_written, (struct M68k * c), (c))                                                         \
    X(uint32_t, z80_peek, (struct Z80 * c, uint32_t a), (c, a))                                              \
    X(uint32_t, z80_rd, (struct Z80 * c, uint32_t a), (c, a))                                                \
    X(void, z80_wr, (struct Z80 * c, uint32_t a, uint32_t v), (c, a, v))                                     \
    X(uint32_t, z80_in, (struct Z80 * c, uint32_t port), (c, port))                                          \
    X(void, z80_out, (struct Z80 * c, uint32_t port, uint32_t v), (c, port, v))                              \
    X(uint32_t, z80_vector, (struct Z80 * c), (c))

typedef struct SegaHost
{
#define X(type, name, params, args) type(*name) params;
    SEGA_CALLS(X)
#undef X
} SegaHost;
/* The program's, filled in (sega_console.c) */
extern const SegaHost sega_host_table;

#ifdef SEGA_GAME_LIBRARY
#ifndef _WIN32
__attribute__((visibility("hidden")))
#endif
extern const SegaHost* sega_host;
#define X(type, name, params, args)                                                                          \
    static inline type sega_##name params { return sega_host->name args; }
#else
#define X(type, name, params, args) type sega_##name params;
#endif
SEGA_CALLS(X)
#undef X

/* Recompiled code. Call before the console is made. Every processor of that kind in the console
 * may use every function: one is only entered while memory holds the bytes it was made from. The
 * lists stay the caller's and have to live as long as the console. */
void sega_m68k_use_blocks(const struct M68kBlock* blocks, uint32_t count);
void sega_z80_use_blocks(const struct Z80Block* blocks, uint32_t count);

/* How much ran where, for tests and for the program's statistics. */
typedef struct SegaCpuCounts
{
    uint64_t m68k_blocks, m68k_interpreted; /* functions entered; instructions interpreted */
    uint64_t z80_blocks, z80_interpreted;
    /* Of the interpreted ones, those no function holds. The others were interpreted because an
     * interrupt or the end of a turn had left a function between two places it can be entered at. */
    uint64_t m68k_missed_rom, m68k_missed_ram, z80_missed;
} SegaCpuCounts;
extern SegaCpuCounts sega_cpu_counts;
/* Instructions compiled code carried out in the console that is open */
uint64_t sega_m68k_compiled(void);
uint64_t sega_z80_compiled(void);

/* Tells where the interpreter entered code that no function holds: 68000 code in the cartridge, or
 * Z80 code in the sound memory. The same place comes again and again. NULL: nobody asks. */
typedef void (*SegaMissedFn)(void* user, int z80, uint32_t address);
void sega_cpu_on_missed(SegaMissedFn fn, void* user);
extern SegaMissedFn sega_missed_fn;
extern void* sega_missed_user;

#ifdef __cplusplus
}
#endif
#endif
