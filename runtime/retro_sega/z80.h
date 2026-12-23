/* The Z80 as BlastEm's consoles see it, with RecompArch's processor behind it.
 *
 * BlastEm - Copyright 2013-2024 Michael Pavone and contributors.
 * Derived from BlastEm's z80.cpu and z80_util.c (github.com/libretro/blastem, commit
 * b910633a2564a167939891c1c66b8b8de0c6f22f), GPL-3.0-or-later: the names, the fields the consoles
 * use and what the functions promise.
 * Modified for RecompArch, Dec 22 2026: BlastEm makes this file and a processor from z80.cpu; here
 * the processor is runtime/z80, and the registers live there (`cpu`).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef Z80_H_
#define Z80_H_
#include <stdio.h>
#include "backend.h"
#include "sega_cpu.h"
#include "z80/z80_state.h"

typedef struct z80_options z80_options;
typedef struct z80_context z80_context;

void init_z80_opts(z80_options* options, memmap_chunk const* chunks, uint32_t num_chunks,
                   memmap_chunk const* io_chunks, uint32_t num_io_chunks, uint32_t clock_divider,
                   uint32_t io_address_mask);
z80_context* init_z80_context(z80_options* options);
void z80_run(z80_context* context, uint32_t target_cycle);
void z80_assert_reset(z80_context* context, uint32_t cycle);
void z80_clear_reset(z80_context* context, uint32_t cycle);
void z80_assert_busreq(z80_context* context, uint32_t cycle);
void z80_clear_busreq(z80_context* context, uint32_t cycle);
void z80_assert_nmi(z80_context* context, uint32_t cycle);
uint8_t z80_get_busack(z80_context* context, uint32_t cycle);
void z80_invalidate_code_range(z80_context* context, uint32_t start, uint32_t end);
void z80_adjust_cycles(z80_context* context, uint32_t deduction);
void z80_serialize(z80_context* context, serialize_buffer* buf);
void z80_deserialize(deserialize_buffer* buf, void* vcontext);
void zinsert_breakpoint(z80_context* context, uint16_t address, uint8_t* bp_handler);
void zremove_breakpoint(z80_context* context, uint16_t address);
void z80_options_free(z80_options* opts);
void z80_sync_cycle(z80_context* context, uint32_t target_cycle);
void z80_clock_divider_updated(z80_options* options);

struct z80_options
{
    cpu_options gen;
    FILE* address_log;
};

struct z80_context
{
    z80_options* opts; /* has to stay first: BlastEm's memory functions look for it there */
    SegaCpuBus bus;    /* cpu.user points here */
    Z80 cpu;

    memmap_chunk* io_map;
    void* system;
    uint8_t* fastread[64];
    uint8_t* fastwrite[64];
    uint8_t* mem_pointers[4];

    /* All in master clock ticks. An interrupt is asked for from int_cycle to int_end_cycle. */
    uint32_t cycles, sync_cycle, int_cycle, int_end_cycle, nmi_cycle;
    uint32_t io_mask, io_chunks;
    uint16_t pc; /* a copy for the console's eyes */
    uint8_t int_value, reset, busreq, busack;

    uint8_t* block_state;   /* per recompiled function: 0 not looked at yet, 1 fits memory, 2 doesn't */
    uint8_t* code_bytes;    /* per address: 1 if a function that fits was made from it */
    uint8_t in_missed;      /* the last instruction was interpreted and no function holds it */
    uint8_t* seen;          /* memory as it was when the functions were compared with it */
    uint32_t ahead;         /* a byte read before its turn (see sega_z80_peek): address, value */
    uint8_t ahead_value;
};

#endif
