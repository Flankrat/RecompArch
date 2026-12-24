// SPDX-License-Identifier: GPL-3.0-or-later
// dc_bus.h: how SH-4 code, interpreted or recompiled, reaches the Dreamcast: the hooks
// runtime/superh/sh_state.h asks for. Main memory is read and written right here (it is nearly
// every access, and the PC has the console's byte order); everything else is a call into the machine.
//
// This is all of the machine a game's code sees: plain C, no header of a C or C++ library, because the
// player's PC compiles that code with nothing but clang (tools/build_rom_code.py). Two ways in:
//   - inside the program (dc_machine.cpp's interpreter, tests that link a game's code in): plain calls
//   - DC_GAME_LIBRARY defined (a game's own library): through DcHostCalls, a table the program hands over
//     when it loads the library (dc_program.h)
// Both do the same, so the same code gives the same run either way.
#pragma once
#include <stdint.h>
#include <string.h>

typedef struct ShCpu ShCpu;

// The first thing in DcMachine (dc_machine.h), so this header needs nothing else of it. cpu->user
// points to it.
typedef struct DcBusHead
{
    uint8_t* ram;               // 16 MB at 0C000000, seen again at every address that only differs in
                                // the bits outside 00FFFFFF of that area and in the top three
    uint8_t time_up;            // 1: recompiled code left because its next instructions don't fit into the slice
} DcBusHead;
#define DC_RAM_MASK 0x00FFFFFFu
static inline int dc_is_ram(uint32_t a) { return (a & 0x1C000000u) == 0x0C000000u; }

typedef struct DcHostCalls
{
    uint32_t size;              // of this struct
    uint32_t cpu_size;          // of ShCpu
    uint32_t (*read)(ShCpu* cpu, uint32_t a, int size);
    void (*write)(ShCpu* cpu, uint32_t a, uint32_t v, int size);
    void (*pref)(ShCpu* cpu, uint32_t a);
    void (*sleep)(ShCpu* cpu);
    void (*trapa)(ShCpu* cpu, uint32_t imm, uint32_t next_pc);
    void (*illegal)(ShCpu* cpu, uint32_t op, uint32_t pc, int in_slot);
    void (*fpu_off)(ShCpu* cpu, uint32_t pc, int in_slot);
    void (*sr_written)(ShCpu* cpu);
    float (*fma)(float x, float y, float add);      // x * y + add, rounded once: the program's own, so that a PC
                                                    // whose library does it otherwise does so for both
} DcHostCalls;

#ifdef DC_GAME_LIBRARY
#ifndef _WIN32
__attribute__((visibility("hidden")))
#endif
extern const DcHostCalls* dc_host;
#define DC_HOST(call, function) dc_host->call
#define fmaf(x, y, add) dc_host->fma(x, y, add)     // (sh_fpu.h's FMAC)
#else
uint32_t DcRead(ShCpu* cpu, uint32_t a, int size);
void DcWrite(ShCpu* cpu, uint32_t a, uint32_t v, int size);
void DcPref(ShCpu* cpu, uint32_t a);
void DcSleep(ShCpu* cpu);
void DcTrapa(ShCpu* cpu, uint32_t imm, uint32_t next_pc);
void DcIllegal(ShCpu* cpu, uint32_t op, uint32_t pc, int in_slot);
void DcFpuOff(ShCpu* cpu, uint32_t pc, int in_slot);
void DcSrWritten(ShCpu* cpu);
#define DC_HOST(call, function) function
#endif

static inline uint32_t dc_rd8(ShCpu* cpu, uint32_t a);
static inline uint32_t dc_rd16(ShCpu* cpu, uint32_t a);
static inline uint32_t dc_rd32(ShCpu* cpu, uint32_t a);
static inline void dc_wr8(ShCpu* cpu, uint32_t a, uint32_t v);
static inline void dc_wr16(ShCpu* cpu, uint32_t a, uint32_t v);
static inline void dc_wr32(ShCpu* cpu, uint32_t a, uint32_t v);

#define SH_RD8(cpu, a) dc_rd8(cpu, a)
#define SH_RD16(cpu, a) dc_rd16(cpu, a)
#define SH_RD32(cpu, a) dc_rd32(cpu, a)
#define SH_WR8(cpu, a, v) dc_wr8(cpu, a, v)
#define SH_WR16(cpu, a, v) dc_wr16(cpu, a, v)
#define SH_WR32(cpu, a, v) dc_wr32(cpu, a, v)
#define SH_FETCH(cpu, a) dc_rd16(cpu, a)
#define SH_PLAIN(cpu, a) dc_is_ram(a)
#define SH_TIME_UP(cpu) dc_time_up(cpu)
static inline void dc_time_up(ShCpu* cpu);
#define SH_PREF(cpu, a) DC_HOST(pref, DcPref)(cpu, a)
#define SH_SLEEP(cpu) DC_HOST(sleep, DcSleep)(cpu)
#define SH_TRAPA(cpu, imm, next_pc) DC_HOST(trapa, DcTrapa)(cpu, imm, next_pc)
#define SH_ILLEGAL(cpu, op, pc, in_slot) DC_HOST(illegal, DcIllegal)(cpu, op, pc, in_slot)
#define SH_FPU_OFF(cpu, pc, in_slot) DC_HOST(fpu_off, DcFpuOff)(cpu, pc, in_slot)
#define SH_SR_WRITTEN(cpu) DC_HOST(sr_written, DcSrWritten)(cpu)
#define SH_FPSCR_WRITTEN(cpu) sh4_host_fpu_set((cpu)->fpscr)
#define SH_FPSCR_READ(cpu) sh4_host_fpu_keep(cpu)
static inline void sh4_host_fpu_set(uint32_t fpscr);
static inline void sh4_host_fpu_keep(ShCpu* cpu);

#include "superh/sh_state.h"
#include "superh/sh_fpu.h"

static inline DcBusHead* dc_head(ShCpu* cpu) { return (DcBusHead*)cpu->user; }
static inline void dc_time_up(ShCpu* cpu) { dc_head(cpu)->time_up = 1; }
#define DC_ACCESS(bits) \
    static inline uint32_t dc_rd##bits(ShCpu* cpu, uint32_t a) \
    { \
        uint##bits##_t v; \
        if (SH_UNLIKELY(!dc_is_ram(a))) return DC_HOST(read, DcRead)(cpu, a, bits / 8); \
        memcpy(&v, dc_head(cpu)->ram + (a & DC_RAM_MASK), sizeof v); \
        return v; \
    } \
    static inline void dc_wr##bits(ShCpu* cpu, uint32_t a, uint32_t v) \
    { \
        const uint##bits##_t x = (uint##bits##_t)v; \
        if (SH_UNLIKELY(!dc_is_ram(a))) { DC_HOST(write, DcWrite)(cpu, a, v, bits / 8); return; } \
        memcpy(dc_head(cpu)->ram + (a & DC_RAM_MASK), &x, sizeof x); \
    }
DC_ACCESS(8)
DC_ACCESS(16)
DC_ACCESS(32)
#undef DC_ACCESS
