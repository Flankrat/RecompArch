// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch.
//
// The PlayStation 2's film decoder (IPU).
//
// WHAT THIS IS, IN PLAIN WORDS
// A film on a PlayStation 2 disc is an MPEG-2 stream, as on a DVD. A chip of its own does the part of the work that is hard for a processor: it
// takes the packed data bit by bit, looks the codes up in the tables of the MPEG standard, and turns them into squares of 16 x 16 dots. The program
// tells it order by order what comes next ("decode a square", "what are the next 32 bits?"). One transfer brings it the packed data, another carries
// the squares away.
//
// An order works in small steps. A step that finds too little data changes nothing and is tried again when more has come: so nothing has to be
// remembered in the middle of a code, and an order can wait as long as the program likes.
//
// Modified for RecompArch: what the orders and registers do follows Play! (Source/ee/IPU.cpp, commit fcca0c4a, BSD-2-Clause, Copyright (c)
// 2006-2026 Jean-Philip Desjardins, data/licenses/play.txt) and PCSX2 (pcsx2/IPU/IPU.cpp, IPU_MultiISA.cpp, IPUdma.cpp, IPUdither.cpp, yuv2rgb.cpp,
// commit af2896354507, GPL-3.0+ and GPL-2.0+); written new. The code tables are those of the MPEG-2 standard (ISO/IEC 13818-2, annex B).
#pragma once
#include <array>
#include <cstdint>
#include <vector>

namespace ipu
{
struct Unit
{
    // What came in and isn't used up yet: groups of 16 bytes; the next bit is number `bit` (0 to 127) of the first one.
    std::vector<uint8_t> in;
    uint32_t bit = 0;
    bool touched = false;  // an order has looked at the data (then up to two groups count as "inside" in IPU_BP)
    uint32_t looked_at = 0; // groups that the step that waits now has read through
    // What goes out: the program and the transfer see the first eight groups.
    std::vector<uint8_t> out;
    size_t out_at = 0;

    uint32_t settings = 0; // IPU_CTRL, bits 16 to 26
    uint32_t coded = 0;    // which of the six blocks the last square had
    bool wrong = false, start_code = false, busy = false; // ECD, SCD, BUSY
    uint32_t order = 0, last = ~0u, answer = 0; // the order that runs, the kind of the last one, what VDEC and FDEC found
    // Where the order that runs is.
    int stage = 0, block = 0;
    uint32_t count = 0, scale = 0;
    bool fields = false; // the square's lines are sorted by half pictures
    bool waits = false;  // the last step found too little data, or no room
    std::array<int32_t, 3> before{};     // the last block's average brightness and colours: only the difference is in the data
    std::array<int16_t, 6 * 64> square{}; // four blocks of brightness, two of colour
    std::vector<uint8_t> gathered;       // CSC, PACK, SETIQ, SETVQ
    std::array<uint8_t, 64> weights[2]{}; // the matrices: for squares that stand alone, and for differences
    std::array<uint16_t, 16> colours{};  // SETVQ
    uint32_t dark[2]{};                  // SETTH: what is darker is seen through, or half through
};
void Reset(Unit& u); // the bit RST: the matrices and colours stay
uint32_t Room(const Unit& u); // how many groups of 16 bytes it takes now
void Put(Unit& u, const void* groups, uint32_t count);
uint32_t Ready(const Unit& u); // how many groups can be taken out
uint32_t Take(Unit& u, void* groups, uint32_t most);
bool Order(Unit& u, uint32_t v); // true: that was all
void Set(Unit& u, uint32_t v); // IPU_CTRL (without RST)
uint64_t Read(const Unit& u, uint32_t which); // 0 IPU_CMD, 1 IPU_CTRL, 2 IPU_BP, 3 IPU_TOP
// One step of the order that runs. `more`: a transfer is bringing data. How many cycles of the processor it took; 0: it waits (u.waits), or was
// through at once. When the order is through, u.busy is false.
int64_t Step(Unit& u, bool more);
} // namespace ipu
