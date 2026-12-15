// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// Game addresses by name: the union of every game's names (generated/game_addr_names.inc,
// from recipes/<console>/<game>/game_addrs.txt), with the values of the installed release. A name the
// game being played doesn't have is 0 (runtime/region.cpp).
#include "cpu/ppc_context.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <type_traits>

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
// PPC_OVERRIDE_MODE says what the file keeps (defined before this header is included; default SHARED):
// - SHARED: one body for the whole run, its state kept for the whole run.
// - PER_PROGRAM (the native layers, runtime/*/native_*.cpp): what the file found about the game's
//   code (the words it checked, the addresses it read from them) is about the program in main.dol's
//   place, so it is forgotten when another program takes that place and looked up again in the new
//   one: the file's own state in an ON_PROGRAM_SWITCH hook, a body's statics with PROGRAM_STATICS.
//   A disc with several programs (the Zelda Collector's Edition / multi pack menu starting Ocarina
//   of Time, Call of Duty 2: Big Red One's 14 level programs: runtime/cpu/cpu.cpp CheckMainReplaced)
//   otherwise calls the first program's functions from the second one's natives. Both modes make
//   one body: any number of programs runs natively, main.dol's own included when it comes back.
//   (Until Dec 15 2026 the body was a template per program, 4 copies of every native, and a fifth
//   program ran the game's own code.)
#ifndef PPC_OVERRIDE_MODE
#define PPC_OVERRIDE_MODE SHARED
#endif
#define PPC_OVERRIDE(name) PPC_OVR_SEL(PPC_OVERRIDE_MODE)(name)
#define PPC_OVR_SEL(mode) PPC_OVR_SEL2(mode)
#define PPC_OVR_SEL2(mode) PPC_OVR_##mode
// (orig_NAME: the game's own code for it, which the program hands a library instead of the
// override when RECOMP_NO_NATIVE names it: runtime/cpu/game_dll.cpp FindOverride)
#define PPC_OVR_SHARED(name) static_assert(GA::name != GA::Count); PPC_FUNC(ovr_##name); \
    static void orig_##name(PPCContext& __restrict ctx, uint8_t* __restrict base) { PPC_ORIGINAL(name); } \
    static const PPCOverrideReg s_ovrReg_##name("ovr_" #name, ovr_##name, orig_##name); PPC_FUNC(ovr_##name)
#define PPC_OVR_PER_PROGRAM(name) PPC_OVR_SHARED(name)

// The program in main.dol's place: 0 main.dol's own, 1.. the release's other recompiled programs
// in the order the build lists them (runtime/cpu/cpu.cpp; Region_Executables)
extern int g_programSlot;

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

// A PPC_OVERRIDE body's statics about the program's code, put back to the values they started
// with when another program takes main.dol's place (ProgramStatic::ResetAll, from
// runtime/cpu/cpu.cpp CheckMainReplaced), so the body checks the new program's code again:
//     static int state = -1;
//     static uint32_t timingVar = 0;
//     PROGRAM_STATICS(state, timingVar);
// Each variable is noted the first time the body runs (its first values are copied then, so the
// line goes right after their declarations). Small plain variables only (flags, addresses, counts).
struct ProgramStatic
{
    void* var;
    size_t size;
    unsigned char first[8];   // the variable's first value
    ProgramStatic* next;      // the one noted before
    static inline std::atomic<ProgramStatic*> s_last{ nullptr };
    template <class T> ProgramStatic(T& v) : var(&v), size(sizeof(T))   // (implicit: PROGRAM_STATICS's list)
    {
        static_assert(std::is_trivially_copyable_v<T> && sizeof(T) <= sizeof(first), "PROGRAM_STATICS: a small plain variable");
        std::memcpy(first, &v, sizeof(T));
        next = s_last.load();
        while (!s_last.compare_exchange_weak(next, this)) {}   // (bodies can first run on different threads)
    }
    ProgramStatic(const ProgramStatic&) = delete;
    static void ResetAll()
    {
        for (ProgramStatic* s = s_last.load(); s; s = s->next) std::memcpy(s->var, s->first, s->size);
    }
};
#define PROGRAM_STATICS_CAT(a, b) PROGRAM_STATICS_CAT2(a, b)
#define PROGRAM_STATICS_CAT2(a, b) a##b
#define PROGRAM_STATICS(...) static ProgramStatic PROGRAM_STATICS_CAT(s_programStatics_, __LINE__)[] = { __VA_ARGS__ }

struct PPCOverrideReg
{
    const char* name;                // "ovr_OSReport"
    PPCFunc fn;
    const PPCOverrideReg* next;      // the one registered before
    PPCFunc orig = nullptr;          // the game's own code for it (PPC_ORIGINAL), if it has one
    static inline const PPCOverrideReg* s_last = nullptr;
    PPCOverrideReg(const char* n, PPCFunc f, PPCFunc o = nullptr) : name(n), fn(f), next(s_last), orig(o) { s_last = this; }
};
// Calls the recompiled original of an overridden function (inside a PPC_OVERRIDE body)
#define PPC_ORIGINAL(name) g_ppcOriginals[(uint32_t)GA::name](ctx, base)
