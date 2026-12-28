// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What a 3DS game's own library (its recompiled code, built on the player's PC by tools/build_n3ds_game.py)
// and the console family (n3ds_family.cpp) are to each other. The library has no C library and imports
// nothing: it gets the console's functions when it is opened. Both sides are built from the same headers,
// and N3dsLayout says whether they agree on what those look like.
#include "arm/arm_functions.h"
#include "cpu/arm11_state.h"

constexpr uint32_t kN3dsLibraryAbi = 1;

// The ends of n3ds::code's functions (cpu/n3ds_code.h) in the family
struct N3dsHost
{
    uint32_t (*load)(ArmCtx* c, uint32_t address, uint32_t bytes);
    void (*store)(ArmCtx* c, uint32_t address, uint32_t bytes, uint32_t value);
    void (*systemCall)(ArmCtx* c, uint32_t number);
    void (*vfpVector)(ArmCtx* c, uint32_t instruction);
    void (*undefined)(ArmCtx* c, uint32_t instruction, uint32_t address);   // (doesn't come back)
};

// Generated code reads the processor's state and looks functions up in ArmCode by itself. `find` does such a
// look-up inside the library: the family asks it for a function it knows, in a list of its own making.
struct N3dsLayout
{
    uint32_t stateBytes, codeBytes, slotBytes, slotsAt, shiftAt, tickAt;
    const ArmCode::Slot* (*find)(const ArmCode* code, uint32_t address);
};
inline N3dsLayout N3ds_LayoutHere()
{
    N3dsLayout l{};
    l.stateBytes = sizeof(n3ds::Arm11State);
    l.codeBytes = sizeof(ArmCode);
    l.slotBytes = sizeof(ArmCode::Slot);
    l.slotsAt = (uint32_t)__builtin_offsetof(ArmCode, slots);
    l.shiftAt = (uint32_t)__builtin_offsetof(ArmCode, shift);
    l.tickAt = (uint32_t)__builtin_offsetof(ArmCode, tick);
    l.find = [](const ArmCode* code, uint32_t address) { return code->Find(address); };
    return l;
}
inline bool N3ds_SameLayout(const N3dsLayout& a, const N3dsLayout& b)
{
    return a.stateBytes == b.stateBytes && a.codeBytes == b.codeBytes && a.slotBytes == b.slotBytes && a.slotsAt == b.slotsAt &&
           a.shiftAt == b.shiftAt && a.tickAt == b.tickAt;
}

struct N3dsLibrary
{
    uint32_t abi;
    const ArmModule* program;
    N3dsLayout layout;
    const char* source;     // which program it was made from: SHA-256, in hex, over its code, read-only data and data
};

// The library's one export
using N3dsLibraryGetFn = const N3dsLibrary* (*)(uint32_t abi, const N3dsHost* host);
#define N3DS_LIBRARY_GET_NAME "recomp_n3ds_game"
