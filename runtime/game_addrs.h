// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// Game addresses by name: the union of every game's names (generated/game_addr_names.inc,
// from recipes/<console>/<game>/game_addrs.txt), with the values of the installed release. A name the
// game being played doesn't have is 0 (runtime/region.cpp).
#include "cpu/ppc_context.h"

#include <cstdint>

enum class GA : uint32_t
{
#define GAME_ADDR_NAME(name) name,
#include "game_addr_names.inc"
#undef GAME_ADDR_NAME
    Count
};

extern const uint32_t* g_gameAddrs;     // set by Region_Select
extern const PPCFunc* g_ppcOriginals;

inline uint32_t GameAddr(GA a) { return g_gameAddrs[(uint32_t)a]; }

// Replaces the game function NAME (a func entry of a recipes/<console>/<game>/game_addrs.txt) in every
// release of every game that has it: the recompiled code calls ovr_NAME instead. tools/build_generated.py finds these.
// Each also puts itself in a list by name: when the game's code is a library of its own
// (runtime/cpu/game_dll.cpp), the program hands it the overrides it calls by name.
//
// PPC_OVERRIDE_MODE picks how (defined before this header is included; default SHARED):
// - SHARED: one body for the whole run.
// - PER_PROGRAM (the native layers, runtime/*/native_*.cpp): the body is a template on the
//   program in main.dol's place (g_programSlot), so the statics it keeps about the game's code
//   (the words it checked, the addresses it read from them) are kept per program. A disc with
//   several programs (the Zelda Collector's Edition / multi pack menu starting Ocarina of Time:
//   runtime/cpu/cpu.cpp CheckMainReplaced) otherwise calls the first program's functions from
//   the second one's natives. A program past kProgramSlots runs the game's own code.
#ifndef PPC_OVERRIDE_MODE
#define PPC_OVERRIDE_MODE SHARED
#endif
#define PPC_OVERRIDE(name) PPC_OVR_SEL(PPC_OVERRIDE_MODE)(name)
#define PPC_OVR_SEL(mode) PPC_OVR_SEL2(mode)
#define PPC_OVR_SEL2(mode) PPC_OVR_##mode
#define PPC_OVR_SHARED(name) static_assert(GA::name != GA::Count); PPC_FUNC(ovr_##name); \
    static const PPCOverrideReg s_ovrReg_##name("ovr_" #name, ovr_##name); PPC_FUNC(ovr_##name)
#define PPC_OVR_PER_PROGRAM(name) static_assert(GA::name != GA::Count); \
    template <int kProgram> static void ovrbody_##name(PPCContext& __restrict ctx, uint8_t* __restrict base); \
    PPC_FUNC(ovr_##name) \
    { \
        switch (g_programSlot) \
        { \
        case 0: ovrbody_##name<0>(ctx, base); return; \
        case 1: ovrbody_##name<1>(ctx, base); return; \
        case 2: ovrbody_##name<2>(ctx, base); return; \
        case 3: ovrbody_##name<3>(ctx, base); return; \
        default: g_ppcOriginals[(uint32_t)GA::name](ctx, base); return; \
        } \
    } \
    static const PPCOverrideReg s_ovrReg_##name("ovr_" #name, ovr_##name); \
    template <int kProgram> static void ovrbody_##name(PPCContext& __restrict ctx, uint8_t* __restrict base)

// The program in main.dol's place: 0 main.dol's own, 1.. the release's other recompiled programs
// in the order the build lists them (runtime/cpu/cpu.cpp; Region_Executables)
extern int g_programSlot;
constexpr int kProgramSlots = 4;   // (the cases of PPC_OVR_PER_PROGRAM)

// Runs when another program takes main.dol's place, after its addresses are in use: a native
// file's state outside its PPC_OVERRIDE bodies about the old program's code (a function it
// checked, the address of a variable) is forgotten there, so it is looked up again in the new one
struct ProgramSwitchHook
{
    void (*fn)();
    const ProgramSwitchHook* next;
    static inline const ProgramSwitchHook* s_last = nullptr;
    explicit ProgramSwitchHook(void (*f)()) : fn(f), next(s_last) { s_last = this; }
};
#define ON_PROGRAM_SWITCH(tag) static void tag(); \
    static const ProgramSwitchHook s_programSwitch_##tag(tag); static void tag()

struct PPCOverrideReg
{
    const char* name;                // "ovr_OSReport"
    PPCFunc fn;
    const PPCOverrideReg* next;      // the one registered before
    static inline const PPCOverrideReg* s_last = nullptr;
    PPCOverrideReg(const char* n, PPCFunc f) : name(n), fn(f), next(s_last) { s_last = this; }
};
// Calls the recompiled original of an overridden function (inside a PPC_OVERRIDE body)
#define PPC_ORIGINAL(name) g_ppcOriginals[(uint32_t)GA::name](ctx, base)
