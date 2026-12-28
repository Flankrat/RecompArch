// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What a Vita game's own library (its recompiled code, built on the player's PC by tools/build_vita_game.py) and the console family
// (vita_family.cpp) are to each other. The library has no C library and imports nothing: it gets the console's functions when it is
// opened. Both sides are built from the same headers, and VitaLayout says whether they agree on what those look like.
#include "vita/cpu/vita_code.h"
#include "vita/vita_game.h"

constexpr uint32_t kVitaLibraryAbi = 1;

// The ends of vita::code's functions (cpu/vita_code.h) in the family
struct VitaLibraryHost
{
    void (*systemFunction)(ArmCtx* c, uint32_t number);
    void (*undefined)(ArmCtx* c, uint32_t instruction, uint32_t address);       // (doesn't come back)
};

// Compiled code reads the processor's state and looks functions up in ArmCode by itself. `find` does such a look-up inside the library:
// the family asks it for a function it knows, in a list of its own making
struct VitaLayout
{
    uint32_t stateBytes, registersBytes, memoryAt, threadLocalAt, exclusiveAt, givenAwayAt, codeBytes, slotBytes, slotsAt, shiftAt, tickAt, segmentBytes, importBytes;
    const ArmCode::Slot* (*find)(const ArmCode* code, uint32_t address);
};
inline VitaLayout Vita_LayoutHere()
{
    static const vita::VitaCpu* const cpu = (const vita::VitaCpu*)64;           // (only for the distances: nothing is read)
    const auto from = [](const void* member) { return (uint32_t)((const char*)member - (const char*)cpu); };
    VitaLayout l{};
    l.stateBytes = sizeof(vita::VitaCpu), l.registersBytes = sizeof(ArmCtx);
    l.memoryAt = from(&cpu->memory), l.threadLocalAt = from(&cpu->threadLocal), l.exclusiveAt = from(&cpu->exclusive), l.givenAwayAt = from(&cpu->givenAway);
    l.codeBytes = sizeof(ArmCode), l.slotBytes = sizeof(ArmCode::Slot);
    l.slotsAt = (uint32_t)__builtin_offsetof(ArmCode, slots), l.shiftAt = (uint32_t)__builtin_offsetof(ArmCode, shift), l.tickAt = (uint32_t)__builtin_offsetof(ArmCode, tick);
    l.segmentBytes = sizeof(VitaSegment), l.importBytes = sizeof(VitaImport);
    l.find = [](const ArmCode* code, uint32_t address) { return code->Find(address); };
    return l;
}
inline bool Vita_SameLayout(const VitaLayout& a, const VitaLayout& b)
{
    return a.stateBytes == b.stateBytes && a.registersBytes == b.registersBytes && a.memoryAt == b.memoryAt && a.threadLocalAt == b.threadLocalAt &&
           a.exclusiveAt == b.exclusiveAt && a.givenAwayAt == b.givenAwayAt && a.codeBytes == b.codeBytes && a.slotBytes == b.slotBytes && a.slotsAt == b.slotsAt &&
           a.shiftAt == b.shiftAt && a.tickAt == b.tickAt && a.segmentBytes == b.segmentBytes && a.importBytes == b.importBytes;
}

struct VitaLibrary
{
    uint32_t abi;
    VitaLayout layout;
    const VitaGame* game;           // its segments carry their bytes
    const ArmModule* program;
    const char* source;             // which file it was made from: its length and its FNV-1a sum of 64 bits, "<bytes>-<16 hex digits>"
};
// The game's own files (app0:) lie beside the library, in a folder named after it: "<library>.files"

// The library's one export
using VitaLibraryGetFn = const VitaLibrary* (*)(uint32_t abi, const VitaLibraryHost* host);
#define VITA_LIBRARY_GET_NAME "recomp_vita_game"
