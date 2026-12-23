/* The 68000 as BlastEm's consoles see it, with RecompArch's processor behind it.
 *
 * BlastEm - Copyright 2013-2024 Michael Pavone and contributors.
 * Derived from BlastEm's m68k.cpu and m68k_util.c (github.com/libretro/blastem, commit
 * b910633a2564a167939891c1c66b8b8de0c6f22f), GPL-3.0-or-later: the names, the fields the consoles
 * use and what the functions promise.
 * Modified for RecompArch, Dec 22 2026: BlastEm makes this file and a processor from m68k.cpu; here
 * the processor is runtime/m68k, and registers, flags and read-ahead words live there (`cpu`).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef M68K_H_
#define M68K_H_
#include <stdio.h>
#include "backend.h"
#include "m68k/m68k_state.h"
#include "sega_cpu.h"
#include "tern.h"

typedef struct m68k_options m68k_options;
typedef struct m68k_context m68k_context;
typedef m68k_context*(sync_fun)(m68k_context* context, uint32_t address);
typedef m68k_context* (*int_ack_fun)(m68k_context* context);
typedef m68k_context* (*m68k_reset_handler)(m68k_context* context);

void init_m68k_opts(m68k_options* opts, memmap_chunk* memmap, uint32_t num_chunks, uint32_t clock_divider,
                    sync_fun* sync_components, int_ack_fun int_ack);
m68k_context* init_68k_context(m68k_options* opts, m68k_reset_handler* reset_handler);
void m68k_reset(m68k_context* context);
void m68k_print_regs(m68k_context* context);
void m68k_serialize(m68k_context* context, uint32_t pc, serialize_buffer* buf);
void m68k_deserialize(deserialize_buffer* buf, void* vcontext);
void start_68k_context(m68k_context* context, uint32_t pc);
void insert_breakpoint(m68k_context* context, uint32_t address, debug_handler handler);
void remove_breakpoint(m68k_context* context, uint32_t address);
uint16_t m68k_instruction_fetch(uint32_t address, void* vcontext);
/* Memory that programs run from has changed: a bank was switched, a saved state was loaded. */
void m68k_invalidate_code_range(m68k_context* context, uint32_t start, uint32_t end);
void m68k_execute(m68k_context* context, uint32_t target_cycle);

#define NUM_MEM_AREAS 10
#define M68K_OPT_BROKEN_READ_MODIFY 1
#define INT_PENDING_SR_CHANGE 254
#define INT_PENDING_NONE 255
#define M68K_STATUS_TRACE 0x80
#define m68k_options_free free
#define m68k_handle_code_write(address, context)
#define resume_68k(context) m68k_execute(context, (context)->target_cycle)
#define m68k_add_watchpoint(context, address, size)
#define m68k_remove_watchpoint(context, address, size)

struct m68k_options
{
    cpu_options gen;
    FILE* address_log;
};

struct m68k_context
{
    m68k_options* opts; /* has to stay first: BlastEm's memory functions look for it there */
    SegaCpuBus bus;    /* cpu.user points here */
    M68k cpu;

    void* system;
    void* reset_handler;
    void* int_ack_handler;
    sync_fun* sync_components;
    uint8_t* block_state; /* per recompiled function: 0 not looked at yet, 1 fits memory, 2 doesn't */
    uint8_t* covered;     /* one bit per word of the cartridge: a function holds it */
    uint8_t in_missed;    /* the last instruction was interpreted and no function holds it */
    uint8_t jumped;       /* it was a jump or call through a register */

    uint16_t* mem_pointers[12];
    void* read16_data[256];
    void* read8_data[256];
    void* write16_data[256];
    void* write8_data[256];
    interp_read_16 read16[256];
    interp_read_8 read8[256];
    interp_write_16 write16[256];
    interp_write_8 write8[256];

    /* All in master clock ticks. `cycles` is right whenever the console's code runs. */
    uint32_t cycles, target_cycle, sync_cycle, int_cycle;
    uint32_t pc;       /* copies for the console's eyes, brought up to date before it runs */
    uint16_t prefetch; /* the last word read from the program: what is left on the bus     */
    uint8_t status;    /* the status register's upper byte                                 */

    uint8_t int_priority, int_num, int_pending, int_pending_num, int_ack;
    uint8_t trace_pending, should_return, wp_hit;
    uint32_t wp_hit_address;
    uint16_t wp_old_value, wp_hit_value;
};

#endif
