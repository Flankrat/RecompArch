// SPDX-License-Identifier: GPL-3.0-or-later
// Written by recomparch_nds_test --write-view (tools/nds_test/view_test.cpp) on windows: melonDS's objects as a game's
// library sees them (runtime/nds/nds_code.h, NDS_VIEW_FIELDS). Not to be changed by hand.
#pragma once
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winvalid-offsetof"
#define NDS_VIEW_LAYOUT 0x44952357522b813eull
struct NdsCode;
namespace melonDS
{
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;
struct NDS;

struct ARM
{
    unsigned char gap0_[12];
    s32 Cycles;
    u8 Halted;
    u8 IRQ;
    unsigned char gap1_[2];
    u32 CodeRegion;
    s32 CodeCycles;
    unsigned char gap2_[4];
    s32 DataCycles;
    u32 R[16];
    u32 CPSR;
    unsigned char gap3_[84];
    u32 NextInstr[2];
    unsigned char gap4_[20];
    melonDS::NDS& NDS;
};
static_assert(sizeof(ARM) == 224);
static_assert(offsetof(ARM, Cycles) == 12);
static_assert(offsetof(ARM, Halted) == 16);
static_assert(offsetof(ARM, IRQ) == 17);
static_assert(offsetof(ARM, CodeRegion) == 20);
static_assert(offsetof(ARM, CodeCycles) == 24);
static_assert(offsetof(ARM, DataCycles) == 32);
static_assert(offsetof(ARM, R) == 36);
static_assert(offsetof(ARM, CPSR) == 100);
static_assert(offsetof(ARM, NextInstr) == 188);
static_assert(offsetof(ARM, NDS) == 216);

struct ARMv4
{
    unsigned char gap0_[12];
    s32 Cycles;
    u8 Halted;
    u8 IRQ;
    unsigned char gap1_[2];
    u32 CodeRegion;
    s32 CodeCycles;
    unsigned char gap2_[4];
    s32 DataCycles;
    u32 R[16];
    u32 CPSR;
    unsigned char gap3_[84];
    u32 NextInstr[2];
    unsigned char gap4_[20];
    melonDS::NDS& NDS;
};
static_assert(sizeof(ARMv4) == 224);
static_assert(offsetof(ARMv4, Cycles) == 12);
static_assert(offsetof(ARMv4, Halted) == 16);
static_assert(offsetof(ARMv4, IRQ) == 17);
static_assert(offsetof(ARMv4, CodeRegion) == 20);
static_assert(offsetof(ARMv4, CodeCycles) == 24);
static_assert(offsetof(ARMv4, DataCycles) == 32);
static_assert(offsetof(ARMv4, R) == 36);
static_assert(offsetof(ARMv4, CPSR) == 100);
static_assert(offsetof(ARMv4, NextInstr) == 188);
static_assert(offsetof(ARMv4, NDS) == 216);

struct ARMv5
{
    unsigned char gap0_[12];
    s32 Cycles;
    u8 Halted;
    u8 IRQ;
    unsigned char gap1_[2];
    u32 CodeRegion;
    s32 CodeCycles;
    unsigned char gap2_[4];
    s32 DataCycles;
    u32 R[16];
    u32 CPSR;
    unsigned char gap3_[84];
    u32 NextInstr[2];
    unsigned char gap4_[20];
    melonDS::NDS& NDS;
    unsigned char gap5_[20];
    u32 ITCMSize;
    unsigned char gap6_[8];
    s32 RegionCodeCycles;
    unsigned char gap7_[2139268];
    u8* PU_Map;
    u8 MemTimings[0x100000][4];
    unsigned char gap8_[16];
};
static_assert(sizeof(ARMv5) == 6333856);
static_assert(offsetof(ARMv5, Cycles) == 12);
static_assert(offsetof(ARMv5, Halted) == 16);
static_assert(offsetof(ARMv5, IRQ) == 17);
static_assert(offsetof(ARMv5, CodeRegion) == 20);
static_assert(offsetof(ARMv5, CodeCycles) == 24);
static_assert(offsetof(ARMv5, DataCycles) == 32);
static_assert(offsetof(ARMv5, R) == 36);
static_assert(offsetof(ARMv5, CPSR) == 100);
static_assert(offsetof(ARMv5, NextInstr) == 188);
static_assert(offsetof(ARMv5, NDS) == 216);
static_assert(offsetof(ARMv5, ITCMSize) == 244);
static_assert(offsetof(ARMv5, RegionCodeCycles) == 256);
static_assert(offsetof(ARMv5, PU_Map) == 2139528);
static_assert(offsetof(ARMv5, MemTimings) == 2139536);

struct ARMJIT
{
    unsigned char gap0_[17678336];
    ::NdsCode* Code;
};
static_assert(sizeof(ARMJIT) == 17678344);
static_assert(offsetof(ARMJIT, Code) == 17678336);

struct NDS
{
    unsigned char gap0_[3146952];
    u8 ARM7MemTimings[0x20000][4];
    unsigned char gap1_[524304];
    u64 ARM9Timestamp;
    u64 ARM9Target;
    u64 ARM7Timestamp;
    u64 ARM7Target;
    unsigned char gap2_[20704];
    ARMJIT JIT;
    unsigned char gap3_[10576320];
};
static_assert(sizeof(NDS) == 32470944);
static_assert(offsetof(NDS, ARM7MemTimings) == 3146952);
static_assert(offsetof(NDS, ARM9Timestamp) == 4195544);
static_assert(offsetof(NDS, ARM9Target) == 4195552);
static_assert(offsetof(NDS, ARM7Timestamp) == 4195560);
static_assert(offsetof(NDS, ARM7Target) == 4195568);
static_assert(offsetof(NDS, JIT) == 4216280);
}   // namespace melonDS

struct NdsCode
{
    unsigned char gap0_[48];
    NdsCodeCounts counts;
    bool changed;
    unsigned char gap1_[7];
};
static_assert(sizeof(NdsCode) == 88);
static_assert(offsetof(NdsCode, counts) == 48);
static_assert(offsetof(NdsCode, changed) == 80);
#pragma clang diagnostic pop
