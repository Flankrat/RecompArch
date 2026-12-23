// SPDX-License-Identifier: GPL-3.0-or-later
// dc_bus.h: how SH-4 code, interpreted or recompiled, reaches the Dreamcast: the hooks
// runtime/superh/sh_state.h asks for. Main memory is read and written right here (it is nearly
// every access, and the PC has the console's byte order); everything else is a call into the machine.
#pragma once
#include <stdint.h>
#include <string.h>

struct ShCpu;

// The first thing in DcMachine (dc_machine.h), so this header needs nothing else of it. cpu->user
// points to it.
struct DcBusHead
{
    uint8_t* ram;               // 16 MB at 0C000000, seen again at every address that only differs in
                                // the bits outside 00FFFFFF of that area and in the top three
    bool time_up;               // recompiled code left because its next instructions don't fit into the slice
};
#define DC_RAM_MASK 0x00FFFFFFu
static inline int dc_is_ram(uint32_t a) { return (a & 0x1C000000u) == 0x0C000000u; }

uint32_t DcRead(ShCpu* cpu, uint32_t a, int size);
void DcWrite(ShCpu* cpu, uint32_t a, uint32_t v, int size);
void DcPref(ShCpu* cpu, uint32_t a);
void DcSleep(ShCpu* cpu);
void DcTrapa(ShCpu* cpu, uint32_t imm, uint32_t next_pc);
void DcIllegal(ShCpu* cpu, uint32_t op, uint32_t pc, int in_slot);
void DcFpuOff(ShCpu* cpu, uint32_t pc, int in_slot);
void DcSrWritten(ShCpu* cpu);

template <class T> static inline uint32_t dc_rd(ShCpu* cpu, uint32_t a);
template <class T> static inline void dc_wr(ShCpu* cpu, uint32_t a, uint32_t v);

#define SH_RD8(cpu, a) dc_rd<uint8_t>(cpu, a)
#define SH_RD16(cpu, a) dc_rd<uint16_t>(cpu, a)
#define SH_RD32(cpu, a) dc_rd<uint32_t>(cpu, a)
#define SH_WR8(cpu, a, v) dc_wr<uint8_t>(cpu, a, v)
#define SH_WR16(cpu, a, v) dc_wr<uint16_t>(cpu, a, v)
#define SH_WR32(cpu, a, v) dc_wr<uint32_t>(cpu, a, v)
#define SH_FETCH(cpu, a) dc_rd<uint16_t>(cpu, a)
#define SH_PLAIN(cpu, a) dc_is_ram(a)
#define SH_TIME_UP(cpu) dc_time_up(cpu)
static inline void dc_time_up(ShCpu* cpu);
#define SH_PREF(cpu, a) DcPref(cpu, a)
#define SH_SLEEP(cpu) DcSleep(cpu)
#define SH_TRAPA(cpu, imm, next_pc) DcTrapa(cpu, imm, next_pc)
#define SH_ILLEGAL(cpu, op, pc, in_slot) DcIllegal(cpu, op, pc, in_slot)
#define SH_FPU_OFF(cpu, pc, in_slot) DcFpuOff(cpu, pc, in_slot)
#define SH_SR_WRITTEN(cpu) DcSrWritten(cpu)
#define SH_FPSCR_WRITTEN(cpu) sh4_host_fpu_set((cpu)->fpscr)
#define SH_FPSCR_READ(cpu) sh4_host_fpu_keep(cpu)
static inline void sh4_host_fpu_set(uint32_t fpscr);
static inline void sh4_host_fpu_keep(ShCpu* cpu);

#include "superh/sh_state.h"
#include "superh/sh_fpu.h"

static inline void dc_time_up(ShCpu* cpu) { static_cast<DcBusHead*>(cpu->user)->time_up = true; }
template <class T> static inline uint32_t dc_rd(ShCpu* cpu, uint32_t a)
{
    if (__builtin_expect(dc_is_ram(a), 1))
    {
        T v;
        memcpy(&v, static_cast<DcBusHead*>(cpu->user)->ram + (a & DC_RAM_MASK), sizeof v);
        return v;
    }
    return DcRead(cpu, a, sizeof(T));
}
template <class T> static inline void dc_wr(ShCpu* cpu, uint32_t a, uint32_t v)
{
    if (__builtin_expect(dc_is_ram(a), 1))
    {
        const T x = T(v);
        memcpy(static_cast<DcBusHead*>(cpu->user)->ram + (a & DC_RAM_MASK), &x, sizeof x);
        return;
    }
    DcWrite(cpu, a, v, sizeof(T));
}
