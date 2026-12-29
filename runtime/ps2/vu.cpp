// Copyright 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Modified for RecompArch: see vu.h.
#include "vu.h"

#include <algorithm>

#include "vu_built.h"

namespace vu
{
namespace
{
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

bool IsBuilt(const Piece& p, uint32_t pc)
{
    const uint32_t pair = pc / 8 - p.first_pair;
    for (uint32_t n = pair < p.pairs ? p.entry_at[pair] : (uint32_t)Piece::NONE; n < p.entries && p.moments[n].pc == pc; n++)
        if (p.moments[n].head)
            return true;
    return false;
}
// A jump by a register has come to m.pc, and nothing is built there.
void Jumped(Machine& m)
{
    const uint32_t pair = (m.pc & m.code_mask) / 8;
    if (!m.jumped || (m.told[pair / 64] >> pair % 64 & 1))
        return;
    m.told[pair / 64] |= 1ull << pair % 64;
    m.jumped(m, m.start, pair * 8);
}
void Pair(Machine& m)
{
    m.was_built = false;
    m.pc &= m.code_mask;
    uint32_t word[2]; // lower, upper
    __builtin_memcpy(word, m.code + m.pc, 8);
    const uint32_t lo = word[0], up = word[1];
    m.pc += 8;
    m.cycles++;
    m.pairs_stepped++;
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
        {
            m.cycles = std::max({m.cycles, m.vi_ready[IS(lo)], l->run == op_ibeq || l->run == op_ibne ? m.vi_ready[IT(lo)] : 0});
            m.by_register = l->run == op_jr || l->run == op_jalr;
        }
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
        else if (m.by_register && (!m.piece || !IsBuilt(*m.piece, m.pc & m.code_mask)))
            Jumped(m);
    }
    if (m.ending && m.ending-- == 1)
    {
        ShowEverything(m);
        m.running = false;
        if (m.branch) // a branch in the last pair still decides where the counter ends
            m.pc = m.target, m.branch = 0;
    }
    m.pc &= m.code_mask;
}

// --- programs that were built ahead ---
bool SameCode(const Machine& m, const Piece& p)
{
    for (uint32_t n = 0; n < p.code_count; n++)
        if (__builtin_memcmp(m.code + p.code[n].address, p.code[n].words, p.code[n].bytes))
            return false;
    return true;
}
const Piece* Find(Machine& m, uint32_t start)
{
    for (uint32_t n = 0; n < m.found_count; n++)
        if (m.found[n].start == start)
            return m.found[n].piece;
    const uint8_t unit = m.code_mask != 0xFFF;
    const Piece* found = nullptr;
    for (uint32_t n = 0; m.library && n < m.library->count && !found; n++)
        if (const Piece* p = m.library->pieces[n]; p->unit == unit && p->start == start && SameCode(m, *p))
            found = p;
    constexpr uint32_t ROOM = sizeof m.found / sizeof m.found[0];
    m.found[m.found_next] = {start, found};
    m.found_next = (m.found_next + 1) % ROOM;
    m.found_count = std::min(m.found_count + 1, ROOM);
    if (!found && m.unbuilt)
        m.unbuilt(m, start);
    return found;
}
// Is exactly this on its way, and nothing else?
bool Matches(const Machine& m, const Piece& p, const Moment& t)
{
    if (m.flags_count != t.flags || m.q_coming != (t.q != 0) || m.p_coming != (t.p != 0) || (m.q_coming && m.q_at - m.cycles != t.q) ||
        (m.p_coming && m.p_at - m.cycles != t.p))
        return false;
    if (m.old_left > 1 ? m.old_left != t.old_left || m.old_reg != t.old_reg : t.old_left != 0) // (1: over before the next pair)
        return false;
    for (uint32_t n = 0; n < t.flags; n++)
        if (const Machine::Flags& f = m.flags_coming[(m.flags_first + n) & 3]; f.at - m.cycles != t.at[n] || f.which != t.which[n])
            return false;
    uint32_t late = 0;
    for (const auto& reg : m.vf_ready)
        for (const int64_t at : reg)
            late += at > m.cycles + 1;
    for (const int64_t at : m.vi_ready)
        late += at > m.cycles + 1;
    if (late != t.lanes)
        return false;
    for (uint32_t n = t.late; n < t.late + t.late_count; n++)
    {
        const Late& l = p.late[n];
        if (l.reg >= 32 && m.vi_ready[l.reg - 32] != m.cycles + l.cycles)
            return false;
        for (int lane = 0; lane < 4 && l.reg < 32; lane++)
            if ((l.lanes >> (3 - lane) & 1) && m.vf_ready[l.reg][lane] != m.cycles + l.cycles)
                return false;
    }
    return true;
}
// Built code from here on, if there is some for this moment. False: it did nothing, the stepper has to.
bool RunBuilt(Machine& m, int64_t until, bool to_handover)
{
    const Piece& p = *m.piece;
    if (m.branch || m.ending)
        return false;
    uint32_t n = m.left;
    if (!m.was_built || n >= p.entries) // (otherwise nothing has happened since it was left just there)
    {
        const uint32_t pc = m.pc & m.code_mask, pair = pc / 8 - p.first_pair;
        n = pair < p.pairs ? p.entry_at[pair] : (uint32_t)Piece::NONE;
        while (n < p.entries && p.moments[n].pc == pc && !Matches(m, p, p.moments[n]))
            n++;
        if (n >= p.entries || p.moments[n].pc != pc)
        {
            if (m.was_built) // (built code comes to such a place by a register, or because nobody could build it: noting that one once does no harm)
                Jumped(m);
            return false;
        }
    }
    std::rotate(m.flags_coming, m.flags_coming + m.flags_first, m.flags_coming + 4);
    m.flags_first = 0;
    const int64_t before = m.cycles;
    p.run(m, p, n, until, to_handover);
    return m.was_built = m.cycles != before;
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
    m.problem_told = false;
    if (m.start != m.pc)
        m.start = m.pc, __builtin_memset(m.told, 0, sizeof m.told);
    m.piece = m.library || m.unbuilt ? Find(m, m.pc) : nullptr;
    m.was_built = m.by_register = false;
    m.branch = 0;
    m.again = false;
    m.ending = 0;
    m.running = true;
}
void StartAt(Machine& m, uint32_t address, int64_t now)
{
    Start(m, address);
    m.main_ahead = now - m.cycles;
}
void CatchUp(Machine& m, int64_t now)
{
    if (m.running && now - m.main_ahead > m.cycles)
        Run(m, now - m.main_ahead - m.cycles);
}
void Upload(Machine& m, uint32_t address, const void* data, uint32_t size)
{
    const uint8_t* from = (const uint8_t*)data;
    while (size)
    {
        const uint32_t at = address & m.code_mask, now = std::min(size, m.code_mask + 1 - at);
        if (__builtin_memcmp(m.code + at, from, now))
        {
            __builtin_memcpy(m.code + at, from, now);
            m.piece = nullptr; // (the rest of a program that runs is stepped)
            m.found_count = m.found_next = 0;
            __builtin_memset(m.told, 0, sizeof m.told);
        }
        address += now, from += now, size -= now;
    }
}
void Run(Machine& m, int64_t cycles, bool to_handover)
{
    const int64_t until = m.cycles + cycles;
    m.handover = false;
    while (m.running && m.cycles < until && !(to_handover && m.handover))
        if (!m.piece || !RunBuilt(m, until, to_handover))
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
