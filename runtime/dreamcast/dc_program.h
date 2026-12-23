// SPDX-License-Identifier: GPL-3.0-or-later
// dc_program.h: a program recompiled by tools/dreamcast/program.py, as the files it writes hand it over.
#pragma once
#include "dreamcast/dc_machine.h"

struct DcProgramPart { const ShCode* code; unsigned count; };
extern const DcProgramPart* const dc_program[];     // in program.cpp, beside the parts
extern const unsigned dc_program_parts;

inline void DcAddProgram(DcMachine& m)
{
    for (unsigned i = 0; i < dc_program_parts; i++) m.AddCode(dc_program[i]->code, dc_program[i]->count);
}
