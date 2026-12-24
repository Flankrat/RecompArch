// SPDX-License-Identifier: GPL-3.0-or-later
// The part of a Vita game's library that is the same for every game (vita_library.h): tools/build_vita_game.py compiles it with the
// game's code. No C library here: the few functions of one that compilers call by themselves are below, and the headers of one that
// shared files include are in freestanding/.
#include "vita/vita_library.h"

#include "cpu/game_dll_stack_probe.h"   // (__chkstk: functions with frames over a page call it)

extern const VitaGame vita_game;        // game.cpp and table.cpp, from tools/vita/recompile.py
extern const ArmModule vita_program;
extern const char g_vitaSource[];       // source.cpp, which the build script writes

namespace
{
VitaLibraryHost s_host;
}

namespace vita::code
{
void SystemFunction(ArmCtx* c, uint32_t number) { s_host.systemFunction(c, number); }
void Undefined(ArmCtx* c, uint32_t instruction, uint32_t address)
{
    s_host.undefined(c, instruction, address);
    __builtin_unreachable();
}
}   // namespace vita::code

#ifdef _WIN32
#define VITA_EXPORT extern "C" __declspec(dllexport)
#else
#define VITA_EXPORT extern "C" __attribute__((visibility("default")))
#endif
VITA_EXPORT const VitaLibrary* recomp_vita_game(uint32_t abi, const VitaLibraryHost* host)
{
    if (abi != kVitaLibraryAbi || !host) return nullptr;
    static VitaLibrary library;
    s_host = *host;
    library.abi = kVitaLibraryAbi;
    library.layout = Vita_LayoutHere();
    library.game = &vita_game;
    library.program = &vita_program;
    library.source = g_vitaSource;
    return &library;
}

extern "C"
{
#ifdef _WIN32
int _fltused = 0;       // (the C library's, when floating point is used)
#endif
// (volatile: or the compiler sees a memcpy in memcpy and calls it)
void* memcpy(void* to, const void* from, size_t n)
{
    for (size_t i = 0; i < n; i++) static_cast<volatile char*>(to)[i] = static_cast<const char*>(from)[i];
    return to;
}
void* memmove(void* to, const void* from, size_t n)
{
    if ((uintptr_t)to - (uintptr_t)from >= n) return memcpy(to, from, n);
    for (size_t i = n; i-- > 0;) static_cast<volatile char*>(to)[i] = static_cast<const char*>(from)[i];
    return to;
}
void* memset(void* to, int value, size_t n)
{
    for (size_t i = 0; i < n; i++) static_cast<volatile char*>(to)[i] = (char)value;
    return to;
}
}
