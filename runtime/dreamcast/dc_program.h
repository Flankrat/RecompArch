// SPDX-License-Identifier: GPL-3.0-or-later
// dc_program.h: a program recompiled by tools/dreamcast/program.py, as the files it writes hand it over.
// Plain C, and nothing of the machine but dc_bus.h.
//
// The files are linked into the program (dc_program, dc_program_parts: tests), or they become a library of
// their own that the program loads (DC_GAME_LIBRARY; dc_code.h). Such a library has one function,
//   const DcGame* recomp_dc_game(uint32_t abi, const DcHostCalls* host)
// which answers NULL when the program is of another version than the one it was built for.
#pragma once
#include "dreamcast/dc_bus.h"

typedef struct DcProgramPart { const ShCode* code; unsigned count; } DcProgramPart;

// Goes up whenever something changes that a game's code and the program must agree on: DcGame, DcHostCalls,
// DcBusHead, ShCpu, ShCode, or what the code may expect of them
#define DC_GAME_ABI 1u
typedef struct DcGame
{
    uint32_t abi, cpu_size;             // DC_GAME_ABI, sizeof(ShCpu)
    const DcProgramPart* const* parts;
    unsigned part_count;
} DcGame;
typedef const DcGame* (*DcGameFn)(uint32_t abi, const DcHostCalls* host);

#ifdef DC_GAME_LIBRARY
const DcGame* dc_game(uint32_t abi, const DcHostCalls* host);       // in program.c
#else
extern const DcProgramPart* const dc_program[];     // in program.cpp, beside the parts
extern const unsigned dc_program_parts;
#endif
