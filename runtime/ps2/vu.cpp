// Copyright 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Modified for RecompArch: see vu.h.
#include "vu.h"

#include <algorithm>

namespace vu
{
namespace
{
constexpr int64_t CALC_CYCLES = 4; // until the result of a calculation, move or load, or its flags, can be used

struct Tables
{
    OpInfo special[0xC0], lower[0x40];
    Tables()
    {
#define VU_SPECIAL(n, name, pipe, fs, ft, writes, flags, cycles) \
    special[n] = {#name, op_##name, Pipe::pipe, Lanes::fs, Lanes::ft, Writes::writes, flags, cycles};
#define VU_LOWER(n, name, pipe, fs, ft, writes, flags, cycles) \
    lower[n] = {#name, op_##name, Pipe::pipe, Lanes::fs, Lanes::ft, Writes::writes, flags, cycles};
#include "vu_isa.inc"
#undef VU_SPECIAL
#undef VU_LOWER
    }
};
const Tables& Table()
{
    static const Tables t;
    return t;
}
uint32_t SpecialNumber(uint32_t word)
{
    const uint32_t f = word & 63;
    return f < 0x3C ? f : 0x40 + ((word & 3) | (word >> 4 & 0x7C));
}
const OpInfo* Known(const OpInfo& o) { return o.run ? &o : nullptr; }

// The lanes of a register an instruction reads, x in bit 3.
uint32_t LaneMask(Lanes l, uint32_t word)
{
    const uint32_t dest = word >> 21 & 15;
    switch (l)
    {
    case Lanes::NONE: return 0;
    case Lanes::DEST: return dest;
    case Lanes::BC: return 8u >> (word & 3);
    case Lanes::FSF: return 8u >> FSF(word);
    case Lanes::FTF: return 8u >> FTF(word);
    case Lanes::XYZ: return 14;
    case Lanes::XY: return 12;
    case Lanes::XZ: return 10;
    case Lanes::ALL: return 15;
    case Lanes::W: return 1;
    case Lanes::TURNED: return (dest >> 1 | dest << 3) & 15;
    }
    return 0;
}
void WaitFor(Machine& m, uint32_t reg, uint32_t mask)
{
    if (reg)
        for (int n = 0; n < 4; n++)
            if (mask >> (3 - n) & 1)
                m.cycles = std::max(m.cycles, m.vf_ready[reg][n]);
}
void Wait(Machine& m, const OpInfo& o, uint32_t word)
{
    WaitFor(m, FS(word), LaneMask(o.fs, word));
    WaitFor(m, FT(word), LaneMask(o.ft, word));
}
uint32_t Written(const OpInfo& o, uint32_t word)
{
    return o.writes == Writes::FD ? FD(word) : o.writes == Writes::FT ? FT(word) : 0;
}

// Flags become visible: the four lower bits say what the last calculation did, the six upper ones what
// has happened since they were cleared.
void ShowFlags(Machine& m, uint32_t mac, uint32_t status_set, uint32_t clip, uint8_t which)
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
void ShowQ(Machine& m)
{
    m.q = m.q_new;
    m.status = (m.status & 0xFCF) | m.div_flags | m.div_flags << 6;
    m.q_coming = false;
}
void ShowP(Machine& m)
{
    m.p = m.p_new;
    m.p_coming = false;
}
void ShowWhatIsReady(Machine& m)
{
    while (m.flags_count && m.flags_coming[m.flags_first].at <= m.cycles)
    {
        const Machine::Flags& f = m.flags_coming[m.flags_first];
        ShowFlags(m, f.mac, f.status_set, f.clip, f.which);
        m.flags_first = (m.flags_first + 1) & 3;
        m.flags_count--;
    }
    if (m.q_coming && m.q_at <= m.cycles)
        ShowQ(m);
    if (m.p_coming && m.p_at <= m.cycles)
        ShowP(m);
}
void ShowEverything(Machine& m)
{
    for (; m.flags_count; m.flags_count--, m.flags_first = (m.flags_first + 1) & 3)
    {
        const Machine::Flags& f = m.flags_coming[m.flags_first];
        m.cycles = std::max(m.cycles, f.at);
        ShowFlags(m, f.mac, f.status_set, f.clip, f.which);
    }
    if (m.q_coming)
        m.cycles = std::max(m.cycles, m.q_at), ShowQ(m);
    if (m.p_coming)
        m.cycles = std::max(m.cycles, m.p_at), ShowP(m);
    m.old_left = 0;
}

void Pair(Machine& m)
{
    m.pc &= m.code_mask;
    uint32_t word[2]; // lower, upper
    __builtin_memcpy(word, m.code + m.pc, 8);
    const uint32_t lo = word[0], up = word[1];
    m.pc += 8;
    m.cycles++;
    const int64_t began = m.cycles - 1;
    if (up & 0x40000000)
        m.ending = 2;
    if (up & 0x20000000)
        m.handover = true;
    const OpInfo* const u = FindUpper(up);
    const bool number = up & 0x80000000; // the lower word is a number for register I
    const OpInfo* const l = number ? nullptr : FindLower(lo);
    if (!u || (!number && !l))
    {
        m.problem = !u ? "an upper word is no instruction" : "a lower word is no instruction";
        m.pc -= 8;
        m.running = false;
        return;
    }
    Wait(m, *u, up);
    if (l)
    {
        Wait(m, *l, lo);
        if (l->pipe == Pipe::FDIV && m.q_coming)
            m.cycles = std::max(m.cycles, m.q_at);
        if (l->pipe == Pipe::EFU && m.p_coming) // (freed one cycle before its result would show)
            m.cycles = std::max(m.cycles, --m.p_at);
        if (l->pipe == Pipe::BRANCH)
            m.cycles = std::max({m.cycles, m.vi_ready[IS(lo)], l->run == op_ibeq || l->run == op_ibne ? m.vi_ready[IT(lo)] : 0});
    }
    ShowWhatIsReady(m);
    if (m.old_left > 0)
        m.old_left -= (int32_t)std::min<int64_t>(m.cycles - began, m.old_left);

    // Both read their registers before either writes; when both write the same one, the upper one's counts.
    const uint32_t into = Written(*u, up);
    uint32_t loses = 0;
    if (l && into && Written(*l, lo) == into)
        loses = into;
    const Vec before = m.vf[into];
    u->run(m, up);
    if (number)
        m.i = lo;
    else if (!loses && !(u->flags & l->flags & SETS_CLIP)) // (CLIP beside FCSET: CLIP counts too)
    {
        const Vec result = m.vf[into];
        const bool reads = into && ((l->fs != Lanes::NONE && FS(lo) == into) || (l->ft != Lanes::NONE && FT(lo) == into));
        if (reads)
            m.vf[into] = before;
        l->run(m, lo);
        if (reads)
            m.vf[into] = result;
    }

    const uint8_t flags = u->flags | (l ? l->flags : 0);
    if (flags)
        m.flags_coming[(m.flags_first + m.flags_count++) & 3] = {m.cycles + CALC_CYCLES, m.mac_new, m.status_set, m.clip_new, flags};
    const auto written = [&m](uint32_t reg, uint32_t w) {
        for (int n = 0; n < 4; n++)
            if (reg && Lane(w, n))
                m.vf_ready[reg][n] = m.cycles + CALC_CYCLES;
    };
    written(into, up);
    if (l)
    {
        if (!loses)
            written(Written(*l, lo), lo);
        if (l->pipe == Pipe::FDIV && l->cycles)
            m.q_coming = true, m.q_at = m.cycles + l->cycles;
        if (l->pipe == Pipe::EFU && l->cycles)
            m.p_coming = true, m.p_at = m.cycles + l->cycles;
        if (l->pipe == Pipe::IALU && l->cycles)
            m.vi_ready[IT(lo)] = m.cycles + l->cycles;
    }

    if (m.branch && m.branch-- == 1)
    {
        m.pc = m.target;
        if (m.again)
            m.branch = 1, m.target = m.next_target, m.again = false;
    }
    if (m.ending && m.ending-- == 1)
    {
        ShowEverything(m);
        m.running = false;
        if (m.branch) // a branch in the last pair still decides where the counter ends
            m.pc = m.target, m.branch = 0;
    }
}
} // namespace

const OpInfo* FindSpecial(uint32_t word) { return Known(Table().special[SpecialNumber(word)]); }
const OpInfo* FindUpper(uint32_t word)
{
    const uint32_t n = SpecialNumber(word);
    return n < 0x30 || (n >= 0x40 && n < 0x70) ? Known(Table().special[n]) : nullptr;
}
const OpInfo* FindLower(uint32_t word)
{
    const uint32_t main = word >> 25, n = SpecialNumber(word);
    if (main < 0x40)
        return Known(Table().lower[main]);
    return main == 0x40 && (n >= 0x70 || (n >= 0x30 && n < 0x40)) ? Known(Table().special[n]) : nullptr;
}

void Reset(Machine& m, int unit, uint8_t* mem, uint8_t* code)
{
    m = {};
    m.vf[0].w[3] = 0x3F800000;
    m.r = 0x3F800000;
    m.longest = 50'000'000; // a sixth of a second on the console
    m.mem = mem;
    m.code = code;
    m.mem_mask = m.code_mask = unit ? 0x3FFF : 0xFFF;
}
void Start(Machine& m, uint32_t address)
{
    m.pc = address & m.code_mask & ~7u; // (a pair is eight bytes)
    m.problem = nullptr;
    m.branch = 0;
    m.again = false;
    m.ending = 0;
    m.running = true;
}
void Run(Machine& m, int64_t cycles, bool to_handover)
{
    const int64_t until = m.cycles + cycles;
    m.handover = false;
    while (m.running && m.cycles < until && !(to_handover && m.handover))
        Pair(m);
}
bool RunToEnd(Machine& m, bool to_handover)
{
    Run(m, m.longest, to_handover);
    if (m.running && !(to_handover && m.handover))
        m.problem = "its program never ends", m.running = false;
    return !m.problem;
}
bool RunMacro(Machine& m, uint32_t word)
{
    const OpInfo* o = FindSpecial(word);
    if (!o || o->pipe == Pipe::EFU || o->pipe == Pipe::KICK) // (VU0 has neither)
        return false;
    o->run(m, word);
    if (o->flags)
        ShowFlags(m, m.mac_new, m.status_set, m.clip_new, o->flags);
    if (o->pipe == Pipe::FDIV && o->cycles)
        ShowQ(m);
    m.old_left = 0;
    return true;
}
} // namespace vu
