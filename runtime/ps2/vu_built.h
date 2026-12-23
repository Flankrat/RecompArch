// Copyright 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Modified for RecompArch: how flags and the divider's result become visible follows PCSX2's vector unit
// interpreter (pcsx2/VUops.cpp and VUflags.cpp at commit af2896354507, GPL-3.0+); building a block once for
// every state of the pipeline it is entered in is the idea of its recompiler (pcsx2/x86/microVU.cpp,
// microVU_Compile.inl, "microRegInfo"). Rewritten.
//
// WHAT THIS IS, IN PLAIN WORDS
// Vector unit programs can be built ahead of time (tools/ps2/vu_translate.py) instead of being read pair by
// pair while the game runs. What an instruction does is the same function of vu_ops.h either way. What is
// saved is all the asking: which register is still on its way, which flags can be seen now, is there a result
// of the divider? That depends only on the pairs before, so the translator works it out once. Where a block
// can be entered with different things on their way, it is built once for each such MOMENT.
//
// Built code and the stepper (vu.cpp) can take over from each other between any two blocks, and both give the
// same answer at every cycle. This header is what the two share.
#pragma once
#include "vu.h"

namespace vu
{
constexpr int64_t CALC_CYCLES = 4; // until the result of a calculation, move or load, or its flags, can be used

// A register that isn't ready: 0 to 31 a vector register and which of its lanes (x in bit 3), 32 to 47 a
// whole-number register. Counted in cycles from the moment on, 2 to 4; one that is ready for the next pair
// isn't listed.
struct Late
{
    uint8_t reg, lanes, cycles;
};
// A place in a program, between two pairs, and everything that is on its way there.
struct Moment
{
    static constexpr uint16_t ANYWHERE = 0xFFFF;
    uint16_t pc;                 // in bytes; ANYWHERE: where a register jump went (already in Machine::pc)
    uint32_t late, late_count;   // its rows of Piece::late
    uint8_t lanes;               // how many lanes and whole-number registers these rows name together
    uint8_t flags, at[4], which[4]; // flags on their way, oldest first
    uint8_t q, p;                // cycles until the result shows, 0: none on its way
    uint8_t old_reg, old_left;   // the register of which the next branch still sees the old value
};
struct Stretch // some of the program's words, as they were when it was built
{
    uint32_t address, bytes;
    const uint32_t* words;
};
// Everything that can be reached from one start address, built.
struct Piece
{
    uint8_t unit;
    uint32_t start;
    const Stretch* code;
    uint32_t code_count;
    const Moment* moments; // the first `entries` of them can be entered, in the order of their pc
    uint32_t entries;
    const uint16_t* entry_at; // for each pair from first_pair on: its first moment, or NONE
    uint32_t first_pair, pairs;
    const Late* late;
    // Runs from moment `at` on, as long as whole blocks fit before `until` (and with to_handover no longer than
    // to the next M bit). Writes back into the machine what is on its way then.
    void (*run)(Machine& m, uint32_t at, int64_t until, bool to_handover);
    static constexpr uint16_t NONE = 0xFFFF;
};
struct Library
{
    const Piece* const* pieces;
    uint32_t count;
};

// Flags become visible: the four lower bits say what the last calculation did, the six upper ones what
// has happened since they were cleared.
inline void ShowFlags(Machine& m, uint32_t mac, uint32_t status_set, uint32_t clip, uint8_t which)
{
    if (which & SETS_CLIP)
        m.clip = clip;
    if (which & (SETS_MAC | SETS_STATUS))
    {
        const uint32_t now = ((mac & 0xF) != 0) | ((mac & 0xF0) != 0) << 1 | ((mac & 0xF00) != 0) << 2 | ((mac & 0xF000) != 0) << 3;
        // (a calculation beside FSSET doesn't get into the upper bits)
        m.status = (which & SETS_STATUS) ? (m.status & 0x30) | status_set | now : (m.status & 0xFF0) | now | now << 6;
        m.mac = mac;
    }
}
inline void ShowQ(Machine& m)
{
    m.q = m.q_new;
    m.status = (m.status & 0xFCF) | m.div_flags | m.div_flags << 6;
    m.q_coming = false;
}
inline void ShowP(Machine& m)
{
    m.p = m.p_new;
    m.p_coming = false;
}

// --- for built code ---
struct NewFlags // of one pair, until they are shown
{
    uint32_t mac, status_set, clip;
};
inline NewFlags Take(const Machine& m) { return {m.mac_new, m.status_set, m.clip_new}; }
inline NewFlags Coming(const Machine& m, uint32_t n) { return {m.flags_coming[n].mac, m.flags_coming[n].status_set, m.flags_coming[n].clip}; }
inline void Keep(Machine& m, uint32_t n, const NewFlags& f)
{
    m.flags_coming[n].mac = f.mac;
    m.flags_coming[n].status_set = f.status_set;
    m.flags_coming[n].clip = f.clip;
}
// Writes down what is on its way (the flags' values are in flags_coming[0] and on already).
inline void Leave(Machine& m, const Moment& t, const Late* late)
{
    if (t.pc != Moment::ANYWHERE)
        m.pc = t.pc;
    for (uint32_t n = t.late; n < t.late + t.late_count; n++)
    {
        const int64_t at = m.cycles + late[n].cycles;
        if (late[n].reg >= 32)
            m.vi_ready[late[n].reg - 32] = at;
        else
            for (int lane = 0; lane < 4; lane++)
                if (late[n].lanes >> (3 - lane) & 1)
                    m.vf_ready[late[n].reg][lane] = at;
    }
    m.flags_first = 0;
    m.flags_count = t.flags;
    for (uint32_t n = 0; n < t.flags; n++)
        m.flags_coming[n].at = m.cycles + t.at[n], m.flags_coming[n].which = t.which[n];
    m.q_coming = t.q != 0;
    m.q_at = m.cycles + t.q;
    m.p_coming = t.p != 0;
    m.p_at = m.cycles + t.p;
    m.old_left = t.old_left;
    if (t.old_left)
        m.old_reg = t.old_reg;
}
} // namespace vu
