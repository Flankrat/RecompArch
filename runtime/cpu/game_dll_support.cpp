// SPDX-License-Identifier: GPL-3.0-or-later
// The game's code as its own library (PPC_GAME_DLL): what the library needs besides the
// recompiled code. It is built on the player's PC with only the bundled clang and lld
// (tools/build_game_dll.py), with no C library: the variables the recompiled code shares
// with the runtime, the table of the program's functions it is handed, the few functions the
// compiler itself may call (memcpy, memset, memmove), and RecompGame_Init, which the program
// calls when it loads the library (runtime/cpu/game_dll.cpp).
// Compiled into each game's library only (CMakeLists.txt leaves it out of the program).
#ifndef PPC_GAME_DLL
#error "built into a game's library only (tools/build_game_dll.py), with PPC_GAME_DLL"
#endif
#define PPC_ACCESS_HERE   // (its functions for accesses that aren't plain memory are in this file)
#include "ppc_context.h"
#include "game_dll_stack_probe.h"   // (__chkstk: functions with frames over a page call it)

#ifdef _WIN32
#define PPC_EXPORT extern "C" __declspec(dllexport)
#else
#define PPC_EXPORT extern "C" __attribute__((visibility("default")))
#endif

// the variables the recompiled code shares with the runtime (ppc_context.h PPC_GUEST_VARS):
// the library's own, so the code reaches them directly; the program gets their addresses
extern "C" {
volatile uint32_t g_ppcIrqPending = 0;
uint32_t g_tasProbe[16] = {};
volatile uint8_t g_ppcOptions[PPC_MAX_OPTIONS] = {};
uint32_t g_ppcRelease = 0;
uint32_t g_ppcDelta[PPC_MAX_DELTAS] = {};
uint32_t g_ppcModDelta[PPC_MAX_MOD_DELTAS] = {};
uint32_t g_cfgFrameRate = 30;
uint32_t g_ppcPipeN = 0;
uint8_t g_ppcPipeBuf[PPC_PIPE_STAGE + 8] = {};
// the program's functions (copied in by RecompGame_Init)
PPCHostApi g_ppcHost = {};
// the runtime's overrides the code calls and the game's releases (tools/recomp.py,
// ppc_regions.cpp)
extern const PPCHostOverride g_ppcHostOverrides[];
extern const PPCRegionCode* const g_ppcGameCodes[];
// what it was made from (tools/build_game_dll.py writes it, tools/code_stamp.py)
extern const char g_ppcCodeStamp[];
#ifdef _WIN32
// the C library would define this when floating point is used (MSVC's convention)
int _fltused = 0;
#endif
#ifdef RECOMP_CALL_COUNTS
// calls to every main.dol function (built with tools/build_game_dll.py --call-counts)
uint32_t g_callCounts[PPC_CALL_COUNTS] = {};
#endif
#ifdef RECOMP_DIFF_CHECK
// the functions the runtime compares with the interpreter (--diff-check; runtime/cpu/diff_check.cpp)
uint32_t g_ppcDiffLo = 0, g_ppcDiffLen = 0;
uint32_t g_ppcDiffBusy = 0;
PPCFunc g_ppcDiffCheck = nullptr;
#endif
}

// The compiler may call these by itself (a copy or clear of a size it doesn't inline).
// Built with -fno-builtin, so these loops stay loops instead of calling themselves.
// (ppc_context.h maps the names to the compiler's builtins; these are the real functions)
#undef memcpy
#undef memmove
#undef memset
extern "C" void* memcpy(void* d, const void* s, size_t n)
{
    unsigned char* o = (unsigned char*)d;
    const unsigned char* i = (const unsigned char*)s;
    while (n--) *o++ = *i++;
    return d;
}
extern "C" void* memmove(void* d, const void* s, size_t n)
{
    unsigned char* o = (unsigned char*)d;
    const unsigned char* i = (const unsigned char*)s;
    if (o < i)
        while (n--) *o++ = *i++;
    else
        while (n--) o[n] = i[n];
    return d;
}
extern "C" void* memset(void* d, int v, size_t n)
{
    unsigned char* o = (unsigned char*)d;
    while (n--) *o++ = (unsigned char)v;
    return d;
}

// The program calls this once, right after loading the library: it hands over its functions
// (copied, so the code calls them through the library's own table) and gets the releases.
PPC_EXPORT const PPCGameModule* RecompGame_Init(const PPCHostApi* host)
{
    static PPCGameModule m;
    m.version = PPC_GAME_MODULE_VERSION;
    m.size = sizeof(PPCGameModule);
    m.codes = g_ppcGameCodes;
#define PPC_GUEST_ADDR(t, n, c) m.vars.n = (t*)&n;
    PPC_GUEST_VARS(PPC_GUEST_ADDR)
#undef PPC_GUEST_ADDR
#ifdef RECOMP_CALL_COUNTS
    m.callCounts = g_callCounts;
#else
    m.callCounts = nullptr;
#endif
    m.codeStamp = g_ppcCodeStamp;
    m.error = nullptr;
    // a program and a library built from different runtime versions don't fit together
    if (!host || host->version != PPC_HOST_API_VERSION || host->size != sizeof(PPCHostApi))
    {
        m.error = "the game's code was built for another version of the program (rebuild it)";
        return &m;
    }
    g_ppcHost = *host;
    // the runtime's overrides the code calls, by name
    for (const PPCHostOverride* o = g_ppcHostOverrides; o->name; o++)
        if (!(*o->slot = host->override_(o->name)))
        {
            m.error = "the program lacks a function the game's code calls (rebuild the game's code)";
            return &m;
        }
#ifdef RECOMP_DIFF_CHECK
    // the runtime's check and the range it watches (RECOMP_DIFF: start in r3, length in r4), by
    // name like the overrides
    g_ppcDiffCheck = host->override_("ovr__RecompDiffCheck");
    if (PPCFunc target = host->override_("ovr__RecompDiffTarget"))
    {
        PPCContext c{};
        target(c, nullptr);
        g_ppcDiffLo = c.r[3];
        g_ppcDiffLen = c.r[4];
    }
#endif
    return &m;
}
