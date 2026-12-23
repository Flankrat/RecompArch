// Copyright 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The three ways into the PlayStation 2's graphics chip (its "GIF" unit), and who may use the door when.
//
// WHAT THIS IS, IN PLAIN WORDS
// Way 1 is vector unit 1 (XGKICK), way 2 orders inside the data unit's stream (DIRECT), way 3 the main processor's own
// transfers. The chip takes one packet at a time: whoever has begun one is let finish it, then way 1 goes before 2 and
// 2 before 3. Way 3 can be closed between two packets ("masked"), and its pictures can be made to let others in between.
//
// Modified for RecompArch: follows PCSX2 (pcsx2/Gif_Unit.h and Gif.h at commit af2896354507, GPL-3.0+); written new.
// Not there: the time a list of vector unit 1 takes to go out. It is copied at the XGKICK, as PCSX2 does by default.
#pragma once
#include "gs.h"

namespace gif
{
struct Unit
{
    gs::Machine* chip;
    uint32_t way;     // whose packet is open: 1 to 3, or 0
    bool interrupted; // it lies inside a picture of way 3, which goes on afterwards
    bool closed_by_mode, closed_by_vif, takes_turns, stopped; // GIF_MODE M3R, MSKPATH3, GIF_MODE IMT, GIF_CTRL PSE
    std::vector<uint8_t> kicked; // lists of vector unit 1 that have to wait
    uint64_t lost;               // lists without an end, and those of a program that never stops kicking
    int64_t now, changed;        // the time of what is being done; when somebody waiting last had a reason to look again
};
void Reset(Unit& u, gs::Machine* chip);
// May `way` send now? `whole`: it doesn't go in between a picture of way 3 (DIRECTHL).
bool MayGo(const Unit& u, uint32_t way, bool whole = false);
// Whole groups of 16 bytes; how many bytes were taken. Fewer when another way comes first, or the chip has to wait.
size_t Send(Unit& u, uint32_t way, const uint8_t* data, size_t size, bool whole = false);
// XGKICK: the list at `address` of vector unit 1's memory (16 KB, which repeats).
void Kick(Unit& u, const uint8_t* memory, uint32_t address);
void GoOn(Unit& u, int64_t now); // what held the chip up is over: way 1 has nobody else who would send its lists again
bool Busy(const Unit& u, bool way3_too); // is a packet open or waiting
} // namespace gif
