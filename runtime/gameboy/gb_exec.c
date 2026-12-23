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
    RetroCode* code;        /* where compiled code is, and what was missed                        */
    const RetroPiece* piece;        /* the running code is this piece of RAM code (NULL: ROM)     */
    bool leave;             /* it wrote into itself, or mapped other RAM: back to the dispatcher  */
    uint8_t* noted;         /* per RAM address: how often code there was noted as missed          */
    uint32_t rom0_bank, rom_bank;   /* the banks mapped when the running function was entered      */
    uint64_t left;          /* instructions still allowed in this GbrExec_Run */
    int picture;
    bool last_compiled, last_missed;
    GbrStats stats;
    void (*on_instruction)(void* user, int compiled);
    void* user;
};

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

/* Code in RAM is read the ordinary way: which bus the byte comes over depends on where it is. Its
 * bytes were compared when it was entered, and it is left when it writes over itself. */
static inline void fetch(GbrExec* x, uint16_t pc, uint8_t value)
{
    if (likely(!x->piece)) fetch_known(x->gb, pc, value);
    else
    {
        cycle_read(x->gb, pc);
        x->gb->pc = (uint16_t)(pc + 1);
    }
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
    if (unlikely(x->piece ? x->leave : gb->mbc_rom_bank != x->rom_bank || gb->mbc_rom0_bank != x->rom0_bank)) return 1;
    if (unlikely(x->left == 0)) return 1;
    x->left--;
    x->stats.compiled++;
    x->last_compiled = true;
    if ((gb->interrupt_enable & 0x10) && gb->ime) GB_timing_sync(gb);
    fetch(x, pc, op);
    if (unlikely(gb->hdma_on)) GB_hdma_run(gb);
    return 0;
}

/* The operand bytes: SameBoy has them read by the running instruction, after a colour Game Boy's
 * picture DMA may have moved the clock on, never after a sprite DMA started (that takes a write) */
static void host_imm(GbrCtx* c, uint16_t pc, uint8_t value) { fetch((GbrExec*)c, pc, value); }
static uint8_t host_rd(GbrCtx* c, uint16_t addr) { return cycle_read(((GbrExec*)c)->gb, addr); }
static void host_wr(GbrCtx* c, uint16_t addr, uint8_t value)
{
    GbrExec* x = (GbrExec*)c;
    cycle_write(x->gb, addr, value);
    if (unlikely(x->piece != NULL))
        /* into its own code (work RAM shows up twice, 2000 apart), another work RAM bank, or a
         * cartridge register (it may map other cartridge RAM) */
        x->leave |= retro_piece_holds(x->piece, addr) || retro_piece_holds(x->piece, addr ^ 0x2000) ||
                    addr == 0xFF00 + GB_IO_SVBK || addr < 0x8000;
}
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
    x->noted = calloc(0x10000, 1);
    x->code = game ? retro_code_new("sm83", game->funcs, game->func_count, game->pieces, game->piece_count)
                   : retro_code_new("sm83", NULL, 0, NULL, 0);
    if (!x->noted || !x->code)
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
    retro_code_free(x->code);
    free(x->noted);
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

static uint8_t peek(void* gb, uint32_t address) { return GB_safe_read_memory(gb, (uint16_t)address); }

/* STOP, HALT and the opcodes that don't exist: the recompiler leaves them to the interpreter on purpose
 * (tools/gameboy/sm83.py HANDED_OVER), so they are never noted as missing */
static bool handed_over(uint8_t op)
{
    switch (op)
    {
    case 0x10: case 0x76: case 0xD3: case 0xDB: case 0xDD: case 0xE3: case 0xE4: case 0xEB: case 0xEC: case 0xED: case 0xF4: case 0xFC: case 0xFD:
        return true;
    default: return false;
    }
}

/* Notes RAM code the interpreter just entered, with the memory around it: from a little before
 * (loops jump back) to the end of that RAM. A few times per address: other code may follow there. */
static void note_ram(GbrExec* x, uint16_t pc)
{
    static const uint16_t areas[][2] = { { 0xA000, 0xBFFF }, { 0xC000, 0xDFFF }, { 0xFF80, 0xFFFE } };
    if (x->noted[pc] >= 4) return;
    x->noted[pc]++;
    for (unsigned a = 0; a < 3; a++)
        if (pc >= areas[a][0] && pc <= areas[a][1])
        {
            uint8_t bytes[1024];   /* (at most RETRO_MAX_SNAPSHOT) */
            const uint32_t first = pc - areas[a][0] > 64 ? pc - 64u : areas[a][0];
            uint32_t n = areas[a][1] + 1u - first;
            if (n > sizeof bytes) n = sizeof bytes;
            for (uint32_t i = 0; i < n; i++) bytes[i] = peek(x->gb, first + i);
            retro_code_miss_ram(x->code, pc, 0, first, bytes, n);
        }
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
        RetroEntry found = { 0 };
        if (!event && x->game)
            found = off >= 0 ? retro_code_find(x->code, (uint32_t)off, 0)
                  : off == -1 ? retro_code_find_ram(x->code, gb->pc, 0, peek, gb) : found;
        if (found.func)
        {
            x->piece = found.piece;
            x->leave = false;
            x->rom_bank = gb->mbc_rom_bank;
            x->rom0_bank = gb->mbc_rom0_bank;
            x->stats.entered++;
            x->last_missed = false;
            ((GbrFn)found.func->fn)(&x->c, found.index);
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
        const bool handed = !event && off != -2 && handed_over(off >= 0 ? gb->rom[off] : peek(gb, gb->pc));
        const bool missed = !event && off != -2 && !handed;
        if (missed && !x->last_missed)
        {
            if (off >= 0) retro_code_miss(x->code, (uint32_t)off, 0);
            else note_ram(x, gb->pc);
        }
        x->last_missed = missed;
        if (gb->halted || gb->stopped) x->stats.waiting++;
        else if (event || handed) x->stats.interp_event++;
        else if (off >= 0) x->stats.interp_rom++;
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

RetroCode* GbrExec_Code(GbrExec* x) { return x->code; }

void GbrExec_OnInstruction(GbrExec* x, void (*fn)(void* user, int compiled), void* user)
{
    x->on_instruction = fn;
    x->user = user;
}
