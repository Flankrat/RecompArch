// SPDX-License-Identifier: GPL-3.0-or-later
// The part of a 3DS game's library that is the same for every game (n3ds_library.h): tools/build_n3ds_game.py
// compiles it with the game's code. No C library here: the few functions of one that compilers call by
// themselves are below, and the headers of one that shared files include are in freestanding/.
#include "n3ds/n3ds_library.h"
#include "n3ds/cpu/n3ds_code.h"

#include "cpu/game_dll_stack_probe.h"   // (__chkstk: functions with frames over a page call it)

extern const ArmModule n3ds_main;       // the recompiler's table.cpp
extern const char g_n3dsSource[];       // source.cpp, which the build script writes

namespace
{
N3dsHost s_host;
}

namespace n3ds::code
{
uint32_t LoadSlow(ArmCtx* c, uint32_t address, uint32_t bytes) { return s_host.load(c, address, bytes); }
void StoreSlow(ArmCtx* c, uint32_t address, uint32_t bytes, uint32_t value) { s_host.store(c, address, bytes, value); }
void SystemCall(ArmCtx* c, uint32_t number) { s_host.systemCall(c, number); }
void VfpVector(ArmCtx* c, uint32_t instruction) { s_host.vfpVector(c, instruction); }
void Undefined(ArmCtx* c, uint32_t instruction, uint32_t address)
{
    s_host.undefined(c, instruction, address);
    __builtin_unreachable();
}
}   // namespace n3ds::code

#ifdef _WIN32
#define N3DS_EXPORT extern "C" __declspec(dllexport)
#else
#define N3DS_EXPORT extern "C" __attribute__((visibility("default")))
#endif
N3DS_EXPORT const N3dsLibrary* recomp_n3ds_game(uint32_t abi, const N3dsHost* host)
{
    if (abi != kN3dsLibraryAbi || !host) return nullptr;
    static N3dsLibrary library;
    s_host = *host;
    library.abi = kN3dsLibraryAbi;
    library.program = &n3ds_main;
    library.layout = N3ds_LayoutHere();
    library.source = g_n3dsSource;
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
