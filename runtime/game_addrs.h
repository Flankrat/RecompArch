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
#define PPC_OVERRIDE(name) static_assert(GA::name != GA::Count); PPC_FUNC(ovr_##name); \
    static const PPCOverrideReg s_ovrReg_##name("ovr_" #name, ovr_##name); PPC_FUNC(ovr_##name)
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
