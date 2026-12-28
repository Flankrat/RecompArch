// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What happens when a game calls a function of the console that we don't have (cafe_missing.cpp)
#include "cafe_base.h"

namespace cafe
{
void PrepareMissing(const CafeImport* names, uint32 count);      // the game's imports, before it starts
void MissingImport(PPCContext& cpu, uint8_t* base, uint32 number);
void TellMissing();                                              // after its end: the player, if there were any
}
