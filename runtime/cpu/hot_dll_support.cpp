// SPDX-License-Identifier: GPL-3.0-or-later
// A piece of the game's code compiled while it plays (PPC_HOT_DLL; tools/hot_entry.py makes it,
// runtime/cpu/hot_code.cpp loads it): what such a small library needs besides its one
// function. Like game_dll_support.cpp for the game's library, but it shares the game's
// library's variables (through the pointers the program hands it) instead of having its own,
// and the runtime's overrides it calls are filled in by name from the same table.
// Compiled into those pieces only.
#if !defined(PPC_GAME_DLL) || !defined(PPC_HOT_DLL)
#error "built into a piece compiled while the game plays only (tools/hot_entry.py)"
#endif
#define PPC_ACCESS_HERE   // (its functions for accesses that aren't plain memory are in this file)
#include "ppc_context.h"
#include "game_dll_stack_probe.h"   // (__chkstk: functions with frames over a page call it)

#ifdef _WIN32
#define PPC_EXPORT extern "C" __declspec(dllexport)
#else
#define PPC_EXPORT extern "C" __attribute__((visibility("default")))
#endif

extern "C" {
// the program's functions and where the game's library keeps the shared variables
PPCHostApi g_ppcHost = {};
PPCGuestVars g_ppcGuest = {};
// the runtime's overrides this piece calls, by name (tools/hot_entry.py writes the table)
extern const PPCHostOverride g_ppcHostOverrides[];
// the piece's function (tools/hot_entry.py)
extern const PPCFunc g_ppcHotFunc;
// a piece of code the game loaded its own way (hot_entry.py --image): its function's start and
// end and the hash of its bytes as compiled (low, high); all 0 for any other piece
extern const uint32_t g_ppcHotCode[4];
#ifdef _WIN32
int _fltused = 0;   // (the C library's, when floating point is used)
#endif
}

// The compiler may call these by itself; built with -fno-builtin so they stay loops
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

// The program calls this once after loading the piece: its functions, the game library's
// variables. The piece's function, or null with why (a program of another version, an
// override the program lacks).
// (cpu/game_dll.cpp GameDll_LoadPiece: what hot_code.cpp checks the code in memory against)
PPC_EXPORT const uint32_t* RecompHot_Code() { return g_ppcHotCode; }

PPC_EXPORT PPCFunc RecompHot_Init(const PPCHostApi* host, const PPCGuestVars* vars, const char** error)
{
    *error = nullptr;
    if (!host || host->version != PPC_HOST_API_VERSION || host->size != sizeof(PPCHostApi))
    {
        *error = "built for another version of the program";
        return nullptr;
    }
    g_ppcHost = *host;
    g_ppcGuest = *vars;
    for (const PPCHostOverride* o = g_ppcHostOverrides; o->name; o++)
        if (!(*o->slot = host->override_(o->name)))
        {
            *error = "the program lacks a function this code calls";
            return nullptr;
        }
    return g_ppcHotFunc;
}
