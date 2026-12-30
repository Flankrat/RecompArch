// Copyright 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Modified for RecompArch: how long results take and what waits for what follows PCSX2's vector unit
// interpreter (pcsx2/VUops.cpp, VU0microInterp.cpp and VU0.cpp at commit af2896354507, GPL-3.0+),
// rewritten. Checked against results recorded on a real PlayStation 2 (ps2autotests).
//
// Runs programs of the two vector units pair by pair, with the console's timing: a program can read a
// flag or the divider's result before the new one is there, and many count on the old value. This is
// the fallback and the reference for vector unit code that is built ahead (vu_built.h).
#pragma once
#include "vu_ops.h"

namespace ee
{
struct State;
}

namespace vu
{
enum class Pipe : uint8_t { NOTHING, FMAC, FDIV, EFU, IALU, BRANCH, KICK };
enum class Lanes : uint8_t { NONE, DEST, BC, FSF, FTF, XYZ, XY, XZ, ALL, W, TURNED };
enum class Writes : uint8_t { NONE, FD, FT };
enum : uint8_t { SETS_MAC = 1, SETS_STATUS = 2, SETS_CLIP = 4 };
struct OpInfo
{
    const char* name = nullptr;
    void (*run)(Unit&, uint32_t) = nullptr;
    Pipe pipe{};
    Lanes fs{}, ft{};
    Writes writes{};
    uint8_t flags = 0, cycles = 0;
};
// The instruction a word is, or nullptr. A special word is an upper instruction, a lower one with main
// code 0x40, or a coprocessor instruction of the main processor.
const OpInfo* FindSpecial(uint32_t word);
const OpInfo* FindUpper(uint32_t word);
const OpInfo* FindLower(uint32_t word);

struct Piece;   // a program built ahead of time, and a set of them (vu_built.h)
struct Library;

// One unit with its clock and everything that is on its way.
struct Machine : Unit
{
    int64_t cycles;
    bool running;
    int ending;          // pairs until the program ends (after the end bit: 2)
    bool handover;       // a pair with the M bit ran: the main processor may go on
    int64_t longest;     // a program still running after so many cycles has no end (RunToEnd)
    int64_t main_ahead;  // by how much the main processor's clock is ahead of `cycles` (while a program runs)
    uint32_t cmsar0, cmsar1, fbrst;
    const char* problem; // why it had to be stopped: no instruction, or a program without an end. Until the next Start
    bool problem_told;   // the main processor was told (ee_vu.cpp): once is enough
    int64_t vf_ready[32][4]; // when a waiting instruction may use the lane
    int64_t vi_ready[16];    // only loads take time, and only branches wait
    struct Flags
    {
        int64_t at;
        uint32_t mac, status_set, clip;
        uint8_t which;
    } flags_coming[4];
    uint32_t flags_first, flags_count;
    bool q_coming, p_coming;
    int64_t q_at, p_at;

    // Programs built ahead of time. Whoever writes the program memory does it with Upload, so that a built
    // program never runs in place of another one.
    const Library* library;    // or nullptr: everything is stepped
    const Piece* piece;        // what the program that runs was built as, or nullptr
    struct Found
    {
        uint32_t start;
        const Piece* piece;
    } found[8];                // looked up since the last change of the program memory
    uint32_t found_count, found_next;
    // Told when a program starts that isn't built, once for each change of the program memory: so a build can
    // learn what a game starts. Or nullptr.
    void (*unbuilt)(Machine& m, uint32_t start);
    // Told when a program jumps to an address from a register and nothing is built there (`start`: where the program began), once for each
    // such place while the same program runs: from the code alone nobody can see where such a jump goes. Or nullptr.
    void (*jumped)(Machine& m, uint32_t start, uint32_t to);
    uint32_t start;            // of the program that runs
    bool by_register, was_built; // the branch on its way is such a jump; the pair before was built code's
    uint32_t left;             // when that is so: at which of its moments it was left
    uint64_t told[32];         // the places it has told, a bit for each pair
    int64_t pairs_built, pairs_stepped;
};
void Reset(Machine& m, int unit, uint8_t* mem, uint8_t* code); // unit 0 or 1
void Start(Machine& m, uint32_t address);                      // in bytes
// The same at a time of the main processor's clock, and what a unit does until such a time. Whoever looks at a unit calls
// CatchUp first; how often that happens makes no difference to the result.
void StartAt(Machine& m, uint32_t address, int64_t now);
void CatchUp(Machine& m, int64_t now);
// Writes `size` bytes into the program memory; an address past its end goes on at its beginning.
void Upload(Machine& m, uint32_t address, const void* data, uint32_t size);
// Runs until the program ends, about `cycles` have passed, or (to_handover) a pair has the M bit.
void Run(Machine& m, int64_t cycles, bool to_handover = false);
// The same without a time, for a main processor that waits. A program that is still running after `longest`
// cycles never ends: the console would hang. Here the unit is stopped, `problem` says so and the answer is
// false, so that it costs a few seconds once and not at every instruction that waits.
bool RunToEnd(Machine& m, bool to_handover = false);
// The same, for the main processor's coprocessor instructions: one runs, all its results are there.
bool RunMacro(Machine& m, uint32_t word);
} // namespace vu
