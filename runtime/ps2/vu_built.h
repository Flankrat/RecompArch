// Copyright 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Modified for RecompArch: how flags and the divider's result become visible follows PCSX2's vector unit
// interpreter (pcsx2/VUops.cpp and VUflags.cpp at commit af2896354507, GPL-3.0+); building a block once for
// every state of the pipeline it is entered in is the idea of its recompiler (pcsx2/x86/microVU.h,
// microVU_Compile.inl, "microRegInfo"). Rewritten.
//
// WHAT THIS IS, IN PLAIN WORDS
// Vector unit programs can be built ahead of time (tools/ps2/vu_translate.py) instead of being read pair by
// pair while the game runs. What an instruction does is the same function of vu_ops.h either way. What is
// saved is all the asking: which register is still on its way, which flags can be seen now, is there a result
// of the divider? That depends only on the pairs before, so the translator works it out once. Where a block
// can be entered with different things on their way, it is built once for each such MOMENT.
//
// What a block does is a function, its BODY. Blocks that do the same share one, also between programs: a game sends many variants of one
// program. A program is then a table (Built), and RunBlocks goes through it.
//
// Built code and the stepper (vu.cpp) can take over from each other between any two blocks, and both give the
// same answer at every cycle. This header is what the two share.
#pragma once
#include "ee_wide.h"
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
    bool head;                   // a block's start; otherwise a place inside one
};
struct Stretch // some of the program's words, as they were when it was built
{
    uint32_t address, bytes;
    const uint32_t* words;
};
// What a block does, all but its time. `beside`: a Beside (below); pc: where the block lies. The answer: does the program go to the branch's target?
typedef bool (*Body)(Machine& __restrict m, void* beside, uint32_t pc);
struct Built // a block
{
    const Body* body;    // it may hold nullptr: the compiler couldn't do it, the stepper does
    uint32_t single;     // the same place's first pair alone: its row in Piece::singles, or NONE
    uint32_t to, behind; // moments: where it goes on, and where when the branch isn't taken. REGISTER: its first row in Piece::ways, how many more
    uint16_t last, cycles; // when its last pair runs, and when it is over
    uint8_t pairs;
    enum Kind : uint8_t { GO, EITHER, REGISTER, END } kind;
    bool hand, jumps;    // it ends with an M bit; with a branch
    static constexpr uint32_t NONE = ~0u;
};
struct Way // where a jump by a register can go on: the first of them is for everywhere else
{
    uint16_t pc;
    uint32_t moment;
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
    const Built* blocks; // as many as `entries`: a whole block, or where only the way on from inside one begins, a single pair
    const Built* singles;
    const Way* ways;
    // Runs from moment `at` on, as long as whole blocks fit before `until` (and with to_handover no longer than
    // to the next M bit). Writes back into the machine what is on its way then.
    void (*run)(Machine& m, const Piece& p, uint32_t at, int64_t until, bool to_handover);
    static constexpr uint16_t NONE = 0xFFFF;
};
struct Library
{
    const Piece* const* pieces;
    uint32_t count;
};

// Flags become visible: the four lower bits say what the last calculation did, the six upper ones what
// has happened since they were cleared.
static inline void ShowFlags(Machine& m, uint32_t mac, uint32_t status_set, uint32_t clip, uint8_t which)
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
static inline void ShowQ(Machine& m)
{
    m.q = m.q_new;
    m.status = (m.status & 0xFCF) | m.div_flags | m.div_flags << 6;
    m.q_coming = false;
}
static inline void ShowP(Machine& m)
{
    m.p = m.p_new;
    m.p_coming = false;
}

// --- for built code ---
// The numbers of a block stay widened from one instruction to the next (ee_wide.h). What only the next pairs see,
// the accumulator and flags on their way, stays out of the machine until built code is left; the flags are kept
// as whole vectors, and turned into bits only where somebody can read them.
// All of this belongs to one build alone: a program may be built with AVX2 and without it into one binary, and
// what is called Beside here doesn't look the same in both.
namespace
{
using namespace ee::wide;
struct CalcFlags // of one calculation, only the lanes it wrote
{
    Mask zero, minus, under, over;
};
template <unsigned LANES> inline __attribute__((always_inline)) CalcFlags FlagsOf(const Out& r)
{
    return {Only<LANES>(ZeroLanes(r.v)), Only<LANES>(MinusLanes(r.v)), Only<LANES>(r.under), Only<LANES>(r.over)};
}
inline __attribute__((always_inline)) uint32_t MacBits(const CalcFlags& f) { return Bits(f.zero) | Bits(f.minus) << 4 | Bits(f.under) << 8 | Bits(f.over) << 12; }
inline __attribute__((always_inline)) CalcFlags FromMac(uint32_t mac) { return {FromBits(mac & 15), FromBits(mac >> 4 & 15), FromBits(mac >> 8 & 15), FromBits(mac >> 12)}; }
inline __attribute__((always_inline)) uint32_t StatusBits(const CalcFlags& f)
{
    return (uint32_t)Any(f.zero) | (uint32_t)Any(f.minus) << 1 | (uint32_t)Any(f.under) << 2 | (uint32_t)Any(f.over) << 3;
}
inline __attribute__((always_inline)) CalcFlags Together(const CalcFlags& a, const CalcFlags& b)
{
    return {Either(a.zero, b.zero), Either(a.minus, b.minus), Either(a.under, b.under), Either(a.over, b.over)};
}
// Several calculations' flags become visible, one after the other, with nobody looking in between: `all` of them
// together count for what has happened, the last one for what is so now.
inline __attribute__((always_inline)) void ShowCalcs(Machine& m, const CalcFlags& all, const CalcFlags& last)
{
    m.status = (m.status & 0xFF0) | StatusBits(last) | StatusBits(all) << 6;
    m.mac = MacBits(last);
}
// What a run of built code has beside the machine.
struct Beside
{
    Acc acc;
    CalcFlags last;         // of the latest calculation, shown or not
    CalcFlags calc[4];      // on their way, oldest first; which parts count says the Moment
    uint32_t status_set[4], clip[4];
};
inline __attribute__((always_inline)) void Enter(const Machine& m, Beside& b)
{
    b.acc = WidenAcc(m.acc.v, m.acc_over);
    b.last = FromMac(m.mac_new);
    for (uint32_t n = 0; n < m.flags_count; n++) // (what isn't on its way nobody asks for: the moment says how many there are)
        b.calc[n] = FromMac(m.flags_coming[n].mac), b.status_set[n] = m.flags_coming[n].status_set, b.clip[n] = m.flags_coming[n].clip;
}
// Writes down what is on its way, and what was kept beside the machine.
inline void Leave(Machine& m, const Moment& t, const Late* late, const Beside& b)
{
    const ee::Float4 acc = NarrowAcc(b.acc);
    m.acc.v = acc.v, m.acc_over = acc.over;
    m.mac_new = MacBits(b.last);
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
        m.flags_coming[n] = {m.cycles + t.at[n], (t.which[n] & (SETS_MAC | SETS_STATUS)) ? MacBits(b.calc[n]) : 0, (t.which[n] & SETS_STATUS) ? b.status_set[n] : 0,
                             (t.which[n] & SETS_CLIP) ? b.clip[n] : 0, t.which[n]};
    m.q_coming = t.q != 0;
    m.q_at = m.cycles + t.q;
    m.p_coming = t.p != 0;
    m.p_at = m.cycles + t.p;
    m.old_left = t.old_left;
    if (t.old_left)
        m.old_reg = t.old_reg;
}
// How each body begins.
#define BODY(unit) [[maybe_unused]] Beside& __restrict b = *(Beside*)beside;
inline void RunBlocks(Machine& __restrict m, const Piece& p, uint32_t at, int64_t until, bool to_handover)
{
    const Built* const blocks = p.blocks;
    const Moment* const moments = p.moments;
    const uint32_t entries = p.entries;
    Beside b;
    Enter(m, b);
    while (at < entries)
    {
        const Built* row = &blocks[at];
        if (m.cycles + row->last >= until || !*row->body) // (at the end of a slice as much of the block as still fits, pair by pair)
        {
            if (row->single == Built::NONE)
                break;
            row = &p.singles[row->single];
            if (m.cycles + row->last >= until || !*row->body)
                break;
        }
        const Built& k = *row;
        const Body body = *k.body;
        const bool go = body(m, &b, moments[at].pc);
        m.cycles += k.cycles, m.pairs_built += k.pairs;
        if (k.kind == Built::END)
        {
            m.running = false, at = k.to;
            break;
        }
        if (k.jumps)
            m.branch = 0;
        if (k.kind == Built::REGISTER)
        {
            m.pc = m.target;
            const Way* const ways = p.ways + k.to;
            at = ways[0].moment;
            for (uint32_t n = 1; n <= k.behind && !(k.hand && to_handover); n++)
                if (ways[n].pc == m.pc)
                {
                    at = ways[n].moment;
                    break;
                }
        }
        else
            at = k.kind == Built::GO || go ? k.to : k.behind;
        if (k.hand && to_handover)
            break;
    }
    m.left = at, Leave(m, moments[at], p.late, b);
}
} // namespace
} // namespace vu
