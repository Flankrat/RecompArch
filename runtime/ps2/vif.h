// Copyright 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The PlayStation 2's two data units (VIF), one in front of each vector unit.
//
// WHAT THIS IS, IN PLAIN WORDS
// A transfer feeds a data unit with a stream of words: orders, and what belongs to them. It uploads programs (MPG), spreads
// packed numbers over a vector unit's memory (UNPACK), starts programs (MSCAL, MSCNT), waits for them (FLUSH...), and unit 1
// passes packets on to the graphics chip (DIRECT). So a game can hand over a whole scene and do something else meanwhile.
// What the transfer has brought and the unit hasn't got to yet lies in a small store (8 or 16 groups of four words).
//
// Modified for RecompArch: what the orders do follows PCSX2 (pcsx2/Vif_Codes.cpp, Vif_Unpack.cpp, Vif_Transfer.cpp, Vif.cpp and
// Vif1_Dma.cpp at commit af2896354507, GPL-3.0+); written new. Checked against results recorded on a real PlayStation 2 (ps2autotests dma/vif).
#pragma once
#include "gif.h"
#include "vu.h"

namespace vif
{
enum Stat : uint32_t
{
    VEW = 1 << 2, VGW = 1 << 3, MRK = 1 << 6, DBF = 1 << 7, VSS = 1 << 8, VFS = 1 << 9, VIS = 1 << 10, INT = 1 << 11, ER1 = 1 << 13, FDR = 1 << 23
};
enum class Wait : uint8_t { NOTHING, PROGRAM, LISTS, ALL_LISTS, TURN };
struct Unit
{
    uint32_t number;
    vu::Machine* vu;
    gif::Unit* gif; // unit 1 only
    // Its registers. What `stat` holds are only the bits that stay until they are cleared; ReadStat has all of them.
    uint32_t stat, err, mark, cycle, mode, num, mask, code, itops, base, ofst, tops, itop, top, row[4], col[4];
    // The store.
    uint32_t store[128], first, count;
    // The order that is being carried out: the words it still needs, what it waits for, where its data goes.
    bool inside, tells;
    Wait wait;
    uint32_t left, address;
    std::vector<uint32_t> data; // of an UNPACK, until all of it is there
    uint32_t part[4], part_count;
    bool interrupt; // it wants the main processor's attention (the caller takes this back)
    int64_t at;     // its clock, in the main processor's time
    uint32_t half;
    uint64_t left_out; // orders that aren't any
};
void Reset(Unit& u, uint32_t number, vu::Machine* vu, gif::Unit* gif);
constexpr uint32_t Room(const Unit& u) { return (u.number ? 64 : 32) - u.count; } // words
void Put(Unit& u, const uint32_t* words, uint32_t count);                          // no more than there is room for
bool Ready(const Unit& u); // could it do something now?
void Work(Unit& u);        // does so, for about 64 words
uint32_t ReadRegister(const Unit& u, uint32_t offset); // from the start of its registers (0x10003800 or 0x10003C00)
void WriteRegister(Unit& u, uint32_t offset, uint32_t v);
} // namespace vif
