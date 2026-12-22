/* SPDX-License-Identifier: GPL-3.0-or-later */
/* gb_exec.c: see gb_exec.h.
 *
 * This file includes SameBoy's Core/sm83_cpu.c (Expat licence, Copyright (c) Lior Halphon) in
 * place of compiling it on its own: the compiled code must reach the hardware through exactly the
 * same steps as SameBoy's interpreter (cycle_read, cycle_write...), which are private to that
 * file. So SameBoy stays unpatched and there is one version of the timing rules, not two.
 *
 * How the timing stays exact: SameBoy remembers the clock ticks of the last memory access and
 * lets the hardware catch up just before the next one. The functions below do the same for the
 * compiled code, one machine cycle at a time. What the recompiler saves is reading and decoding
 * the instructions; what it doesn't change is when anything happens. */
#include "sm83_cpu.c"

#include "gb_exec.h"
#include <stdlib.h>
#include <string.h>

struct GbrExec
{
    GbrCtx c;               /* first: GbrCtx* and GbrExec* are the same address */
    GB_gameboy_t* gb;
    const GbrGame* game;
    uint32_t* where;        /* per ROM byte: function << 12 | label, + 1; 0: not compiled there  */
    uint8_t* missed;        /* one bit per ROM byte: the interpreter entered uncompiled code here */
    uint32_t rom0_bank, rom_bank;   /* the banks mapped when the running function was entered      */
    uint64_t left;          /* instructions still allowed in this GbrExec_Run */
    int picture;
    bool last_compiled, last_missed;
    GbrStats stats;
    void (*on_instruction)(void* user, int compiled);
    void* user;
};

#define LABEL_BITS 12

/* What GB_run and GB_cpu_run do when an instruction has ended (Core/gb.c, Core/sm83_cpu.c) */
static inline void finish_instruction(GB_gameboy_t* gb)
{
    flush_pending_cycles(gb);
    if (!(gb->io_registers[GB_IO_IF] & 0x10) && (gb->io_registers[GB_IO_JOYP] & 0x30) != 0x30) gb->joyp_accessed = true;
}

/* Whether the next instruction needs more than fetching and running it: then SameBoy's
 * interpreter takes it. The conditions are those GB_cpu_run looks at before an instruction, plus
 * DMA (the processor reads the DMA's bytes instead of its code) and the start-up program. */
static inline bool needs_interpreter(const GB_gameboy_t* gb)
{
    return gb->halted | gb->stopped | gb->ime_toggle | gb->halt_bug | gb->just_halted |
           (gb->dma_current_dest != 0xA1) | !gb->boot_rom_finished |
           (gb->ime && (gb->interrupt_enable & gb->io_registers[GB_IO_IF] & 0x1F));
}

/* cycle_read for a ROM byte whose value is known: the same steps without the look-up (Core/memory.c
 * GB_read_memory: the byte also stays on the cartridge's data bus for a while) */
static inline void fetch_known(GB_gameboy_t* gb, uint16_t pc, uint8_t value)
{
    if (gb->pending_cycles) GB_advance_cycles(gb, gb->pending_cycles);
    gb->address_bus = pc;
    if (unlikely(gb->returned_open_bus)) gb->returned_open_bus = false;
    else
    {
        gb->data_bus = value;
        gb->data_bus_decay_countdown = gb->data_bus_decay;
    }
    gb->pending_cycles = 4;
    gb->pc = (uint16_t)(pc + 1);
}

static int host_next(GbrCtx* c, uint16_t pc, uint8_t op)
{
    GbrExec* x = (GbrExec*)c;
    GB_gameboy_t* gb = x->gb;
    finish_instruction(gb);
    gb->pc = pc;
    if (x->last_compiled && x->on_instruction) x->on_instruction(x->user, 1);
    x->last_compiled = false;
    if (unlikely(gb->vblank_just_occured)) return 1;
    if (unlikely(needs_interpreter(gb))) return 1;
    if (unlikely(gb->mbc_rom_bank != x->rom_bank || gb->mbc_rom0_bank != x->rom0_bank)) return 1;
    if (unlikely(x->left == 0)) return 1;
    x->left--;
    x->stats.compiled++;
    x->last_compiled = true;
    if ((gb->interrupt_enable & 0x10) && gb->ime) GB_timing_sync(gb);
    fetch_known(gb, pc, op);
    if (unlikely(gb->hdma_on)) GB_hdma_run(gb);
    return 0;
}

/* The operand bytes: SameBoy has them read by the running instruction, after a colour Game Boy's
 * picture DMA may have moved the clock on, never after a sprite DMA started (that takes a write) */
static void host_imm(GbrCtx* c, uint16_t pc, uint8_t value) { fetch_known(((GbrExec*)c)->gb, pc, value); }
static uint8_t host_rd(GbrCtx* c, uint16_t addr) { return cycle_read(((GbrExec*)c)->gb, addr); }
static void host_wr(GbrCtx* c, uint16_t addr, uint8_t value) { cycle_write(((GbrExec*)c)->gb, addr, value); }
static void host_idle(GbrCtx* c) { cycle_no_access(((GbrExec*)c)->gb); }
static void host_oam(GbrCtx* c, uint16_t addr)
{
    GB_gameboy_t* gb = ((GbrExec*)c)->gb;
    if (gb->pending_cycles) GB_advance_cycles(gb, gb->pending_cycles);
    gb->address_bus = addr;
    GB_trigger_oam_bug(gb, addr);
    gb->pending_cycles = 4;
}
static void host_ei(GbrCtx* c) { ei(((GbrExec*)c)->gb, 0xFB); }

static const GbrHost s_host = { host_next, host_imm, host_rd, host_wr, host_idle, host_oam, host_ei };

static uint32_t crc32_of(const uint8_t* p, size_t n)
{
    uint32_t crc = 0xFFFFFFFFu;
    while (n--)
    {
        crc ^= *p++;
        for (int i = 0; i < 8; i++) crc = crc >> 1 ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

GbrExec* GbrExec_Create(GB_gameboy_t* gb, const GbrGame* game, const char** why)
{
    const char* dummy;
    if (!why) why = &dummy;
    *why = NULL;
    if (game)
    {
        if (game->abi != GBR_ABI) *why = "the code was made by another version: build the game again";
        else if (game->rom_size > gb->rom_size || crc32_of(gb->rom, game->rom_size) != game->rom_crc32)
            *why = "the code was made from another ROM";
        if (*why) return NULL;
    }
    GbrExec* x = calloc(1, sizeof *x);
    if (!x) return NULL;
    x->c.r = gb->registers;
    x->c.ime = &gb->ime;
    x->c.h = &s_host;
    x->gb = gb;
    x->game = game;
    x->missed = calloc(gb->rom_size / 8 + 1, 1);
    if (game)
    {
        x->where = calloc(gb->rom_size, sizeof *x->where);
        if (x->where)
            for (uint32_t f = 0; f < game->func_count; f++)
                for (uint32_t i = 0; i < game->funcs[f].count && i < 1u << LABEL_BITS; i++)
                    x->where[game->funcs[f].rom[i]] = (f << LABEL_BITS | i) + 1;
    }
    if (!x->missed || (game && !x->where))
    {
        GbrExec_Destroy(x);
        *why = "out of memory";
        return NULL;
    }
    return x;
}

void GbrExec_Destroy(GbrExec* x)
{
    if (!x) return;
    free(x->where);
    free(x->missed);
    free(x);
}

/* The ROM offset the processor would read at pc now, or -1. Code made for bank n's place at
 * 4000-7FFF doesn't fit the same bank mapped at 0000 (some multi-game cartridges do that) or bank
 * 0 mapped at 4000: the addresses in it would be wrong. */
static int64_t rom_offset(const GB_gameboy_t* gb, uint16_t pc)
{
    if (pc >= 0x8000) return -1;
    const uint32_t bank = pc < 0x4000 ? gb->mbc_rom0_bank : gb->mbc_rom_bank;
    const uint32_t off = (bank * 0x4000 + (pc & 0x3FFF)) & (gb->rom_size - 1);
    return (off < 0x4000) == (pc < 0x4000) ? (int64_t)off : -2;
}

int GbrExec_Run(GbrExec* x, uint64_t max_instructions)
{
    GB_gameboy_t* gb = x->gb;
    x->left = max_instructions ? max_instructions : UINT64_MAX;
    gb->vblank_just_occured = false;
    gb->cycles_since_run = 0;
    GB_set_running_thread(gb);
    while (x->left && !gb->vblank_just_occured)
    {
        const int64_t off = rom_offset(gb, gb->pc);
        const bool event = needs_interpreter(gb) || gb->sgb || gb->cheat_enabled || gb->read_memory_callback;
        if (!event && off >= 0 && x->where && x->where[off])
        {
            const uint32_t w = x->where[off] - 1;
            x->rom_bank = gb->mbc_rom_bank;
            x->rom0_bank = gb->mbc_rom0_bank;
            x->stats.entered++;
            x->last_missed = false;
            x->game->funcs[w >> LABEL_BITS].fn(&x->c, w & ((1u << LABEL_BITS) - 1));
            /* left between two instructions, or by a jump out of the function: either way the last
             * instruction is finished here if host_next hasn't done it */
            finish_instruction(gb);
            if (x->last_compiled)
            {
                x->last_compiled = false;
                if (x->on_instruction) x->on_instruction(x->user, 1);
            }
            continue;
        }
        const bool missed = !event && off >= 0;
        if (missed && !x->last_missed) x->missed[off >> 3] |= (uint8_t)(1u << (off & 7));
        x->last_missed = missed;
        if (gb->halted || gb->stopped) x->stats.waiting++;
        else if (event) x->stats.interp_event++;
        else if (missed) x->stats.interp_rom++;
        else x->stats.interp_ram++;
        x->left--;
        GB_cpu_run(gb);
        finish_instruction(gb);
        if (x->on_instruction) x->on_instruction(x->user, 0);
    }
    GB_clear_running_thread(gb);
    x->picture = gb->vblank_just_occured;
    if (x->picture) GB_update_faux_analog(gb);
    return x->picture;
}

const GbrStats* GbrExec_Stats(const GbrExec* x) { return &x->stats; }

void GbrExec_Missed(const GbrExec* x, void (*fn)(void* user, uint32_t bank, uint16_t addr), void* user)
{
    for (uint32_t off = 0; off < x->gb->rom_size; off++)
        if (x->missed[off >> 3] >> (off & 7) & 1)
            fn(user, off >> 14, (uint16_t)(off < 0x4000 ? off : 0x4000 + (off & 0x3FFF)));
}

void GbrExec_OnInstruction(GbrExec* x, void (*fn)(void* user, int compiled), void* user)
{
    x->on_instruction = fn;
    x->user = user;
}
