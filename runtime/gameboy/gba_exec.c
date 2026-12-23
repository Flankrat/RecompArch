/* SPDX-License-Identifier: GPL-3.0-or-later */
/* gba_exec.c: see gba_exec.h.
 *
 * Written against mGBA's internal headers; what follows its interpreter step by step (order of
 * the pipeline's reads, when costs are booked) follows src/arm/arm.c, isa-arm.c and isa-thumb.c of
 * mGBA 0b40863f, Copyright (c) 2013-2026 Jeffrey Pfau, MPL-2.0. interpret() is adapted from its ARMStep and
 * ThumbStep (arm.c), modified for RecompArch: that function stays available under the MPL-2.0 as well
 * (https://mozilla.org/MPL/2.0/). */
#include "gba_exec.h"

#include <mgba/internal/arm/arm.h>
#include <mgba/internal/arm/isa-arm.h>
#include <mgba/internal/arm/isa-inlines.h>
#include <mgba/internal/arm/isa-thumb.h>
#include <mgba/internal/gba/gba.h>
#include <mgba-util/crc32.h>

#include <stddef.h>
#include <stdlib.h>

/* Compiled code uses mGBA's processor in place: it must look as gba_abi.h says */
#define SAME(ours, theirs) _Static_assert(offsetof(GbaCpu, ours) == offsetof(struct ARMCore, theirs), #theirs)
SAME(r, gprs);
SAME(cpsr, cpsr);
SAME(spsr, spsr);
SAME(cycles, cycles);
SAME(next_event, nextEvent);
#define SAME_WAIT(ours, theirs) \
    _Static_assert(offsetof(GbaWaits, ours) == offsetof(struct ARMMemory, theirs) - offsetof(struct ARMMemory, activeSeqCycles32), #theirs)
SAME_WAIT(seq32, activeSeqCycles32);
SAME_WAIT(seq16, activeSeqCycles16);
SAME_WAIT(nonseq32, activeNonseqCycles32);
SAME_WAIT(nonseq16, activeNonseqCycles16);
_Static_assert(LSM_B == 1 && LSM_D == 2, "how a block moves");

struct GbaExec
{
    GbaCtx c;               /* first: GbaCtx* and GbaExec* are the same address */
    struct ARMCore* cpu;
    struct GBA* gba;
    const GbaGame* game;
    RetroCode* code;        /* where compiled code is, and what was missed */
    bool last_missed;
    GbaStats stats;
};

static inline struct ARMCore* cpu_of(GbaCtx* c) { return ((GbaExec*)c)->cpu; }

/* The two instructions the processor has read ahead when the next one to run is at `at` */
static inline void read_ahead(struct ARMCore* cpu, uint32_t at)
{
    if (cpu->executionMode == MODE_THUMB)
    {
        LOAD_16(cpu->prefetch[0], at & cpu->memory.activeMask, cpu->memory.activeRegion);
        LOAD_16(cpu->prefetch[1], (at + WORD_SIZE_THUMB) & cpu->memory.activeMask, cpu->memory.activeRegion);
    }
    else
    {
        LOAD_32(cpu->prefetch[0], at & cpu->memory.activeMask, cpu->memory.activeRegion);
        LOAD_32(cpu->prefetch[1], (at + WORD_SIZE_ARM) & cpu->memory.activeMask, cpu->memory.activeRegion);
    }
}

/* Before a memory access from compiled code: what mGBA's memory code may look at. PC always (how far the
 * cartridge was read ahead, who started a DMA); the instructions read ahead only where the answer can
 * depend on them: reading where nothing is, or registers that can't be read, gives what was last on the bus */
static inline struct ARMCore* look(GbaCtx* c, uint32_t pc, uint32_t address)
{
    struct ARMCore* cpu = cpu_of(c);
    cpu->gprs[ARM_PC] = (int32_t)pc;
    const uint32_t region = address >> BASE_OFFSET;
    if (UNLIKELY(region < GBA_REGION_EWRAM || region == GBA_REGION_IO || region > GBA_REGION_ROM2_EX))
        read_ahead(cpu, pc - (cpu->executionMode == MODE_THUMB ? WORD_SIZE_THUMB : WORD_SIZE_ARM));
    return cpu;
}

static uint32_t host_ld32(GbaCtx* c, uint32_t pc, uint32_t address, int32_t* t)
{
    struct ARMCore* cpu = look(c, pc, address);
    return cpu->memory.load32(cpu, address, t);
}
static uint32_t host_ld16(GbaCtx* c, uint32_t pc, uint32_t address, int32_t* t)
{
    struct ARMCore* cpu = look(c, pc, address);
    return cpu->memory.load16(cpu, address, t);
}
static uint32_t host_ld8(GbaCtx* c, uint32_t pc, uint32_t address, int32_t* t)
{
    struct ARMCore* cpu = look(c, pc, address);
    return cpu->memory.load8(cpu, address, t);
}
static void host_st32(GbaCtx* c, uint32_t pc, uint32_t address, uint32_t value, int32_t* t)
{
    struct ARMCore* cpu = look(c, pc, address);
    cpu->memory.store32(cpu, address, (int32_t)value, t);
}
static void host_st16(GbaCtx* c, uint32_t pc, uint32_t address, uint32_t value, int32_t* t)
{
    struct ARMCore* cpu = look(c, pc, address);
    cpu->memory.store16(cpu, address, (int16_t)value, t);
}
static void host_st8(GbaCtx* c, uint32_t pc, uint32_t address, uint32_t value, int32_t* t)
{
    struct ARMCore* cpu = look(c, pc, address);
    cpu->memory.store8(cpu, address, (int8_t)value, t);
}
static uint32_t host_ldm(GbaCtx* c, uint32_t pc, uint32_t address, uint32_t list, uint32_t kind, int32_t* t)
{
    struct ARMCore* cpu = look(c, pc, address);
    return cpu->memory.loadMultiple(cpu, address, (int)list, (enum LSMDirection)kind, t);
}
static uint32_t host_stm(GbaCtx* c, uint32_t pc, uint32_t address, uint32_t list, uint32_t kind, int32_t* t)
{
    struct ARMCore* cpu = look(c, pc, address);
    return cpu->memory.storeMultiple(cpu, address, (int)list, (enum LSMDirection)kind, t);
}
static int32_t host_stall(GbaCtx* c, uint32_t pc, int32_t wait)
{
    struct ARMCore* cpu = cpu_of(c);
    cpu->gprs[ARM_PC] = (int32_t)pc;
    return cpu->memory.stall(cpu, wait);
}
static int32_t write_pc(struct ARMCore* cpu)
{
    return cpu->executionMode == MODE_THUMB ? ThumbWritePC(cpu) : ARMWritePC(cpu);
}
static int32_t host_jump(GbaCtx* c, uint32_t to)
{
    struct ARMCore* cpu = cpu_of(c);
    cpu->gprs[ARM_PC] = (int32_t)to;
    return write_pc(cpu);
}
static int32_t host_jump_x(GbaCtx* c, uint32_t to)
{
    struct ARMCore* cpu = cpu_of(c);
    _ARMSetMode(cpu, (enum ExecutionMode)(to & 1));
    cpu->gprs[ARM_PC] = (int32_t)(to & ~1u);
    return write_pc(cpu);
}
static void host_leave(GbaCtx* c, uint32_t at)
{
    struct ARMCore* cpu = cpu_of(c);
    read_ahead(cpu, at);
    cpu->gprs[ARM_PC] = (int32_t)(at + (cpu->executionMode == MODE_THUMB ? WORD_SIZE_THUMB : WORD_SIZE_ARM));
}

/* One instruction by mGBA's interpreter: what its ARMStep and ThumbStep do */
static void interpret(struct ARMCore* cpu)
{
    const uint32_t opcode = cpu->prefetch[0];
    cpu->prefetch[0] = cpu->prefetch[1];
    if (cpu->executionMode == MODE_THUMB)
    {
        cpu->gprs[ARM_PC] += WORD_SIZE_THUMB;
        LOAD_16(cpu->prefetch[1], cpu->gprs[ARM_PC] & cpu->memory.activeMask, cpu->memory.activeRegion);
        _thumbTable[opcode >> 6](cpu, (uint16_t)opcode);
        return;
    }
    cpu->gprs[ARM_PC] += WORD_SIZE_ARM;
    LOAD_32(cpu->prefetch[1], cpu->gprs[ARM_PC] & cpu->memory.activeMask, cpu->memory.activeRegion);
    /* (condition 15 is "never" on this processor, as in mGBA's own loop; the helper used here, ARMTestCondition, says "always") */
    if (opcode >> 28 == 0xF || !ARMTestCondition(cpu, opcode >> 28))
    {
        cpu->cycles += 1 + (int32_t)cpu->memory.activeSeqCycles32;
        return;
    }
    /* MULS and MLAS leave C as it was, as compiled code does. ARM calls C meaningless there; mGBA leaves the
     * carry of the last shift anywhere before, which compiled code would have to keep up all the time for nobody.
     * What matters is that a game does the same whether its code was compiled or not. */
    const unsigned carry = cpu->cpsr.c;
    _armTable[((opcode >> 16) & 0xFF0) | ((opcode >> 4) & 0x00F)](cpu, opcode);
    if (UNLIKELY((opcode & 0x0FD000F0) == 0x00100090)) cpu->cpsr.c = carry;
}
static void host_step(GbaCtx* c, uint32_t at)
{
    host_leave(c, at);
    c->count--;
    ((GbaExec*)c)->stats.handed++;
    interpret(cpu_of(c));
}

static const GbaHost s_hostTable = { host_ld32, host_ld16, host_ld8,   host_st32, host_st16,   host_st8,   host_ldm,
                                host_stm,  host_stall, host_jump, host_jump_x, host_leave, host_step };

GbaExec* GbaExec_Create(struct GBA* gba, const GbaGame* game, const char** why)
{
    const char* dummy;
    if (!why) why = &dummy;
    *why = NULL;
    if (game)
    {
        if (game->abi != GBA_ABI) *why = "the code was made by another version: build the game again";
        else if (!gba->memory.rom || game->rom_size > gba->memory.romSize || doCrc32(gba->memory.rom, game->rom_size) != game->rom_crc32)
            *why = "the code was made from another ROM";
        if (*why) return NULL;
    }
    GbaExec* x = (GbaExec*)calloc(1, sizeof *x);
    if (!x) return NULL;
    x->cpu = gba->cpu;
    x->gba = gba;
    x->game = game;
    x->c.cpu = (GbaCpu*)gba->cpu;
    x->c.waits = (const GbaWaits*)&gba->cpu->memory.activeSeqCycles32;
    x->c.h = &s_hostTable;
    x->code = game ? retro_code_new("arm7", game->funcs, game->func_count, NULL, 0) : retro_code_new("arm7", NULL, 0, NULL, 0);
    if (!x->code)
    {
        free(x);
        *why = "out of memory";
        return NULL;
    }
    return x;
}

void GbaExec_Destroy(GbaExec* x)
{
    if (!x) return;
    retro_code_free(x->code);
    free(x);
}

/* Compiled code for the instruction that is next. The code's addresses are those of the cartridge's first
 * place in memory (08000000); the same ROM shows up twice more with other waiting times, and code
 * running there goes to the interpreter. What the processor has read ahead must be what the ROM
 * holds: right after a mode change by MSR it isn't. */
static inline RetroEntry find(const GbaExec* x, uint32_t at, bool thumb)
{
    const struct ARMCore* cpu = x->cpu;
    RetroEntry none = { NULL, 0, NULL };
    if (!x->game || at - GBA_BASE_ROM0 >= x->game->rom_size || at & (thumb ? 1u : 3u) || cpu->memory.activeRegion != x->gba->memory.rom)
        return none;
    uint32_t first, second;
    if (thumb)
    {
        LOAD_16(first, at & cpu->memory.activeMask, cpu->memory.activeRegion);
        LOAD_16(second, (at + WORD_SIZE_THUMB) & cpu->memory.activeMask, cpu->memory.activeRegion);
    }
    else
    {
        LOAD_32(first, at & cpu->memory.activeMask, cpu->memory.activeRegion);
        LOAD_32(second, (at + WORD_SIZE_ARM) & cpu->memory.activeMask, cpu->memory.activeRegion);
    }
    if (first != cpu->prefetch[0] || second != cpu->prefetch[1]) return none;
    return retro_code_find(x->code, at - GBA_BASE_ROM0, thumb);
}

uint32_t GbaExec_RunSome(GbaExec* x)
{
    struct ARMCore* cpu = x->cpu;
    if (cpu->cycles >= cpu->nextEvent) return 0;
    const bool thumb = cpu->executionMode == MODE_THUMB;
    const uint32_t at = (uint32_t)cpu->gprs[ARM_PC] - (thumb ? WORD_SIZE_THUMB : WORD_SIZE_ARM);
    const RetroEntry found = find(x, at, thumb);
    if (found.func)
    {
        const uint64_t before = x->c.count + x->stats.handed;
        x->c.alone = 1;
        x->stats.entered++;
        x->last_missed = false;
        ((GbaFn)found.func->fn)(&x->c, found.index);
        return (uint32_t)(x->c.count + x->stats.handed - before);
    }
    const uint32_t region = at >> BASE_OFFSET;
    const bool missed = region >= GBA_REGION_ROM0 && region <= GBA_REGION_ROM2_EX;
    if (missed)
    {
        x->stats.interp_rom++;
        if (!x->last_missed && x->game && at - GBA_BASE_ROM0 < x->game->rom_size) retro_code_miss(x->code, at - GBA_BASE_ROM0, thumb);
    }
    else if (region == GBA_REGION_BIOS) x->stats.interp_bios++;
    else x->stats.interp_ram++;
    x->last_missed = missed;
    interpret(cpu);
    return 1;
}

void GbaExec_Events(GbaExec* x) { x->cpu->irqh.processEvents(x->cpu); }

void GbaExec_RunLoop(GbaExec* x)
{
    while (GbaExec_RunSome(x)) {}
    GbaExec_Events(x);
}

const GbaStats* GbaExec_Stats(GbaExec* x)
{
    x->stats.compiled = x->c.count;
    return &x->stats;
}

RetroCode* GbaExec_Code(GbaExec* x) { return x->code; }
