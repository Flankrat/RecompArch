// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// ppc_espresso.h: what the Wii U's processor (Espresso) adds to ppc_context.h
//
// Espresso is three cores of the GameCube/Wii's processor family in one chip: the instructions,
// the floating point and the paired singles are the same, so its recompiled code uses
// ppc_context.h like theirs. What differs is that three threads of a game really run at the same
// time, and that a game runs above an operating system. Hence this file, which only Wii U
// code includes (tools/cafe_recomp.py); GameCube/Wii code doesn't change by a byte. (Any change
// to ppc_context.h itself would make every player build every game again: tools/code_stamp.py.)
#include "ppc_context.h"

// One core's state while it runs a guest thread. The recompiled functions get a PPCContext, as
// on GameCube/Wii; the Wii U's runtime always passes the one inside an EspressoContext.
struct EspressoContext
{
    PPCContext ppc;            // must stay first (espresso() below)
    int32_t cycles_left;       // instructions until the scheduler is asked again (ESPRESSO_SPEND)
    uint32_t core;             // 0, 1 or 2 (the UPIR register)
    uint32_t reserved_value;   // what lwarx read, as it lies in memory
    uint32_t target;           // where a jump to an address without a function goes (ESPRESSO_TAIL_INDIRECT)
};
static_assert(__builtin_offsetof(EspressoContext, ppc) == 0, "espresso() counts on it");

PPC_FORCEINLINE EspressoContext& espresso(PPCContext& ctx)
{
    return reinterpret_cast<EspressoContext&>(ctx);
}

// ------------------------------------------------------------------ lwarx / stwcx.
// The PowerPC's way to change a word that other cores change too: lwarx reads it and "reserves" it,
// stwcx. writes only if nobody else wrote it in between, and says whether it did (CR0 EQ). On
// GameCube/Wii one thread runs at a time, so remembering the address is enough. Here the word itself
// has to be compared and swapped in one step. Like Cemu (PPCInterpreterLoadStore.hpp,
// cf79c586) the reservation is "the word still holds the value read"; a thread switch ends it
// (the scheduler clears ctx.reserve).
PPC_FORCEINLINE uint32_t espresso_lwarx(PPCContext& ctx, uint8_t* base, uint32_t ea)
{
    const uint32_t raw = __atomic_load_n((uint32_t*)(base + ea), __ATOMIC_RELAXED);
    ctx.reserve = 1;
    ctx.reserve_addr = ea;
    espresso(ctx).reserved_value = raw;
    return ppc_bswap32(raw);
}
PPC_FORCEINLINE void espresso_stwcx(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t value)
{
    bool stored = false;
    if (ctx.reserve && ctx.reserve_addr == ea)
    {
        uint32_t expected = espresso(ctx).reserved_value;
        stored = __atomic_compare_exchange_n((uint32_t*)(base + ea), &expected, ppc_bswap32(value), false,
                                             __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    }
    ctx.reserve = 0;   // (any stwcx. ends the reservation, whether it stored or not)
    ctx.cr[0] = 0;
    ctx.cr[1] = 0;
    ctx.cr[2] = stored;
    ctx.cr[3] = ctx.xer_so;
}

// ------------------------------------------------------------------ order between cores
// sync, lwsync, eieio and isync say in which order other cores may see this one's loads and stores.
// On one core they do nothing; here each holds back both the PC's processor and the compiler, which
// may otherwise move plain memory accesses past each other.
// The fence alone doesn't hold back the compiler: base is a __restrict pointer, so as long as a function
// hands it to nobody, a compiler may conclude that no other core can change the memory behind it, and
// use a value it read before the fence (clang 23 does, clang 18 did not). ESPRESSO_OTHERS hands base
// to an empty asm that may change all memory.
#define ESPRESSO_OTHERS() __asm__ volatile("" : : "r"(base) : "memory")
#define ESPRESSO_FENCE(order) do { ESPRESSO_OTHERS(); __atomic_thread_fence(order); ESPRESSO_OTHERS(); } while (0)
#define ESPRESSO_SYNC() ESPRESSO_FENCE(__ATOMIC_SEQ_CST)     // everything before, then everything after
#define ESPRESSO_LWSYNC() ESPRESSO_FENCE(__ATOMIC_ACQ_REL)   // the same, but a store may still pass a later load
#define ESPRESSO_ISYNC() ESPRESSO_FENCE(__ATOMIC_ACQUIRE)    // after taking a lock: what follows stays after it

// ------------------------------------------------------------------ stop points
// At every jump backwards: n instructions done; when a thread's share is used up, the runtime's
// ppc_check_irq (here: the scheduler) may let another thread run. ESPRESSO_OTHERS makes the
// compiler read memory again on every turn: a loop that waits for another core to change
// a word would otherwise be allowed to look only once.
#define ESPRESSO_SPEND(n)                                                                  \
    do {                                                                                   \
        ESPRESSO_OTHERS();                                                                 \
        if ((espresso(ctx).cycles_left -= (n)) < 0) [[unlikely]] ppc_check_irq(ctx, base); \
    } while (0)

// The same for a loop that can only wait for another core or the system (tools/cafe_recomp.py, only_waits: it reads and
// compares, and every turn is like the one before). On the console it goes round thousands of times; nobody can see how often,
// so each turn takes 500 cycles more here (0.4 us: what it waits for is noticed that much later at most). One such loop in
// The Wonderful 101 was nearly all of what that game's threads did.
#define ESPRESSO_WAIT(n) ESPRESSO_SPEND((n) + 500)

// A function's last jump into another one. On the console it uses no stack; [[clang::musttail]] makes
// sure of that here too, in every build: two functions of a loop that jump to each other would
// otherwise nest until the stack is full. _INDIRECT: through a register, or to an address where no
// function was found (the runtime answers with one that looks at target).
#define ESPRESSO_TAIL(function) [[clang::musttail]] return function(ctx, base)
#define ESPRESSO_TAIL_INDIRECT(address)                               \
    do {                                                              \
        ESPRESSO_SPEND(1);                                            \
        const uint32_t target_ = (address);                           \
        espresso(ctx).target = target_;                               \
        ESPRESSO_TAIL(ppc_lookup(target_));                           \
    } while (0)

// After every call. A function returns to where LR points, and that is right after the call unless
// the program jumped out of functions that were still open: longjmp, a C++ exception on its way to the
// handler, a hand-written jump. All of them load LR and r1 and "return". Every open function then sees
// here that it isn't the one to go on, and returns too, until the one whose stack r1 points into: the
// runtime runs the rest of that one (ppc_lr_jump: from LR until it returns; it gets entry_sp, what r1
// was when the function began). So no such function has to be recognised, and the PC's stack is
// given back on the way. (r1 tells them apart, so all must be on one stack: a program that puts a stack of
// its own under itself by hand, instead of asking the system for a coroutine, falls out of all of them.)
#define ESPRESSO_CAME_BACK(here)                                  \
    do {                                                          \
        if (ctx.lr != (here)) [[unlikely]]                        \
        {                                                         \
            if (ctx.r[1] < entry_sp) ppc_lr_jump(ctx, base, entry_sp); \
            return;                                               \
        }                                                         \
    } while (0)

// ------------------------------------------------------------------ memory
// A Wii U game has no hardware registers in its address space (it asks the system for everything), so
// its loads and stores skip the test GameCube/Wii code makes for them: integers through ppc_context.h's
// ld32n and friends, the rest here.
PPC_FORCEINLINE uint64_t espresso_ld64(uint8_t* base, uint32_t ea)
{
    uint64_t raw;
    memcpy(&raw, base + ea, 8);
    return ppc_bswap64(raw);
}
PPC_FORCEINLINE void espresso_st64(uint8_t* base, uint32_t ea, uint64_t v)
{
    const uint64_t raw = ppc_bswap64(v);
    memcpy(base + ea, &raw, 8);
}
PPC_FORCEINLINE float espresso_ldf32(uint8_t* base, uint32_t ea)
{
    return __builtin_bit_cast(float, ld32n(base, ea));
}
PPC_FORCEINLINE void espresso_stf32(uint8_t* base, uint32_t ea, float f)
{
    st32n(base, ea, __builtin_bit_cast(uint32_t, f));
}
PPC_FORCEINLINE void espresso_dcbz(uint8_t* base, uint32_t ea)
{
    memset(base + (ea & ~31u), 0, 32);
}

// ------------------------------------------------------------------ the console's own libraries
// The runtime's functions the game imports by name (coreinit's OSReport...): the generated tables
// (cafe_tables.cpp) name them, the runtime fills in the pointers when it loads the game's code.
struct CafeImport
{
    const char* library;
    const char* name;
    uint32_t address;          // its stub, for calls through a pointer
};
extern "C" PPCFunc g_cafeImports[];
// a function of the game: its address and its recompiled code
extern "C" const PPCFuncMapping g_cafeFunctions[];
extern "C" const uint32_t g_cafeFunctionCount;
extern "C" const CafeImport g_cafeImportNames[];
extern "C" const uint32_t g_cafeImportCount;
// The same handed out by a game's code when it is a library of its own (tools/build_cafe_game.py): its
// function CafeGame_Tables, asked after RecompGame_Init (game_dll_support.cpp)
#define CAFE_GAME_TABLES_VERSION 1
struct CafeGameTables
{
    uint32_t version, size;
    const PPCFuncMapping* functions;
    uint32_t functionCount, importCount;
    const CafeImport* importNames;
    PPCFunc* imports;
    void (**missing)(PPCContext&, uint8_t*, uint32_t);
};
