// Copyright 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Modified for RecompArch: see hardware.h.
#include "hardware.h"

#include <algorithm>
#include <bit>
#include <cstring>

namespace hw
{
namespace
{
constexpr int64_t NEVER = INT64_MAX;
constexpr uint32_t STR = 0x100, TTE = 0x40, TIE = 0x80, ASP_1 = 0x10, RAM = 32u << 20, SCRATCH = 16u << 10;
constexpr uint32_t CSR_HSINT = 4, CSR_VSINT = 8, CSR_FIELD = 0x3000, CSR_WHO = 0x551B4000; // (which chip it is, and "nothing waits")
enum Tag : uint32_t { REFE, CNT, NEXT, REF, REFS, CALL, RET, END };

// --- memory as the transfers see it ---
const uint8_t* From(const Machine& h, uint32_t address)
{
    if (address >> 31)
        return h.scratch + (address & (SCRATCH - 16));
    address &= 0x1FFFFFF0;
    return address < RAM ? h.ram + address : nullptr;
}
// The fast memory's own channels reach the vector units' memories as well.
uint8_t* VuPlace(Machine& h, uint32_t address)
{
    if (address >> 16 != 0x1100)
        return nullptr;
    vu::Machine& m = *h.vu[address >> 15 & 1];
    return (address & 0x4000) ? m.mem + (address & m.mem_mask) : m.code + (address & m.code_mask);
}
void MoveScratch(Machine& h, uint32_t scratch, uint32_t address, uint32_t groups, bool to_scratch) // groups of 16 bytes
{
    address &= 0x1FFFFFF0;
    for (uint32_t n = 0; n < groups; n++, scratch += 16, address += 16)
    {
        uint8_t *const s = h.scratch + (scratch & (SCRATCH - 16)), *const other = address < RAM ? h.ram + address : VuPlace(h, address);
        if (to_scratch)
            other ? std::memcpy(s, other, 16) : std::memset(s, 0, 16);
        else if (address >> 16 == 0x1100 && !(address & 0x4000))
            vu::Upload(*h.vu[address >> 15 & 1], address & 0x3FFF, s, 16);
        else if (other)
            std::memcpy(other, s, 16);
    }
}

// --- transfers ---
bool Runs(const Machine& h, uint32_t n) { return (h.channel[n].chcr & STR) && (h.d_ctrl & 1) && !(h.d_enable >> 16 & 1); }
void End(Machine& h, uint32_t n)
{
    h.channel[n].chcr &= ~STR;
    h.d_stat |= 1u << n;
}
uint32_t TagKind(const Channel& c) { return c.chcr >> 28 & 7; }
bool LastTag(const Channel& c) { return TagKind(c) == REFE || TagKind(c) == END || (c.chcr >> 31 && (c.chcr & TIE)); }
// Reads the next entry of the list. Where it is, or nullptr when that isn't memory.
const uint8_t* NextTag(Machine& h, uint32_t n)
{
    Channel& c = h.channel[n];
    const uint8_t* const tag = From(h, c.tadr);
    if (!tag)
    {
        h.d_stat |= 1u << 15; // "bus error"
        End(h, n);
        return nullptr;
    }
    uint32_t w[2];
    std::memcpy(w, tag, 8);
    c.chcr = (c.chcr & 0xFFFF) | (w[0] & 0xFFFF0000);
    c.qwc = w[0] & 0xFFFF;
    c.madr = w[1] & ~15u;
    c.last = LastTag(c);
    const uint32_t behind = c.tadr + 16, depth = c.chcr >> 4 & 3;
    switch (TagKind(c))
    {
    case REFE: case REF: case REFS: c.tadr = behind; break;
    case CNT: c.madr = c.tadr = behind; break; // (the list goes on behind the data: `tadr` moves along with it)
    case NEXT: c.tadr = c.madr, c.madr = behind; break;
    case CALL:
        if (depth < 2)
        {
            c.asr[depth] = behind + c.qwc * 16;
            c.chcr += ASP_1;
            c.tadr = c.madr;
        }
        else
            c.last = true;
        c.madr = behind;
        break;
    case RET:
        c.madr = behind;
        if (depth == 1 || depth == 2)
        {
            c.tadr = c.asr[depth - 1];
            c.asr[depth - 1] = 0;
            c.chcr -= ASP_1;
        }
        else
            c.last = true;
        break;
    default: c.madr = behind; // END
    }
    return tag;
}
// Brings up to `room` groups of 16 bytes into `out`; how many. With TTE the upper half of each entry goes to a data unit too:
// then `out` holds words, and an entry counts as half a group.
uint32_t Bring(Machine& h, uint32_t n, uint32_t* out, uint32_t room_words, int64_t& at)
{
    Channel& c = h.channel[n];
    uint32_t words = 0;
    for (int entries = 0; entries < 16 && Runs(h, n) && room_words - words >= 4; entries += !c.qwc) // (a list may go round without any data)
    {
        if (c.qwc)
        {
            const uint8_t* const p = From(h, c.madr);
            p ? std::memcpy(out + words, p, 16) : std::memset(out + words, 0, 16);
            words += 4, c.madr += 16, c.qwc--;
            if (TagKind(c) == CNT && (c.chcr >> 2 & 3) == 1)
                c.tadr = c.madr;
        }
        if (c.qwc)
            continue;
        if (c.last)
        {
            End(h, n);
            break;
        }
        if (room_words - words < 4)
            break; // (the next entry another time)
        const uint8_t* const tag = NextTag(h, n);
        at += 2;
        if (tag && (c.chcr & TTE) && n <= VIF1)
            std::memcpy(out + words, tag + 8, 8), words += 2;
        if (!c.qwc && c.last && Runs(h, n))
            End(h, n);
    }
    return words;
}
void MoveBack(Machine& h) // the graphics chip's pixels to the main processor
{
    if (h.back_at == h.back.size() && h.chip.hands_out)
        h.back = gs::ReadBack(h.chip), h.back_at = 0;
}
bool Backwards(const Machine& h, uint32_t n) { return n == VIF1 && !(h.channel[n].chcr & 1) && (h.vif[1].stat & vif::FDR); }

// --- who does something when ---
enum Actor { A_VIF0, A_VIF1, A_GIF, A_FROM, A_TO, A_FILM, A_FROM_FILM, A_TO_FILM, ACTORS };
// The film decoder's three are the last ones. While it rests and neither of its transfers runs nobody has to ask them; only the main processor begins any of it.
int Actors(const Machine& h) { return h.film.busy || Runs(h, FROM_IPU) || Runs(h, TO_IPU) ? ACTORS : A_FILM; }
bool CanBring(const Machine& h, uint32_t n, uint32_t room_words) { return Runs(h, n) && room_words >= 4; }
int64_t Due(Machine& h, int actor)
{
    if (actor <= A_VIF1)
    {
        vif::Unit& u = h.vif[actor];
        if (Backwards(h, (uint32_t)actor) && Runs(h, (uint32_t)actor))
            return h.back_at < h.back.size() || h.chip.hands_out ? u.at : NEVER;
        if (vif::Ready(u))
        {
            if (u.inside && u.wait != vif::Wait::NOTHING) // it has waited until just then
            {
                if (u.wait != vif::Wait::TURN)
                    u.at = std::max(u.at, u.vu->cycles + u.vu->main_ahead);
                if (u.wait != vif::Wait::PROGRAM)
                    u.at = std::max(u.at, u.gif->changed);
            }
            return u.at;
        }
        return CanBring(h, (uint32_t)actor, vif::Room(u)) ? u.at : NEVER;
    }
    if (actor == A_FILM)
        return h.film.busy && !h.film.waits ? h.film_at : NEVER;
    if (actor == A_FROM_FILM)
        return Runs(h, FROM_IPU) && ipu::Ready(h.film) ? h.channel[FROM_IPU].at : NEVER;
    if (actor == A_TO_FILM)
        return CanBring(h, TO_IPU, ipu::Room(h.film) * 4) ? h.channel[TO_IPU].at : NEVER;
    Channel& c = h.channel[actor == A_GIF ? GIF : actor == A_FROM ? FROM_SPR : TO_SPR];
    if (actor != A_GIF)
        return Runs(h, actor == A_FROM ? FROM_SPR : TO_SPR) ? c.at : NEVER;
    if (h.stored && gif::MayGo(h.gif, 3))
        return c.at = std::max(c.at, h.gif.changed);
    return CanBring(h, GIF, (sizeof h.store - h.stored) / 4) ? c.at : NEVER;
}
void MoveFast(Machine& h, uint32_t n) // to and from the fast memory
{
    Channel& c = h.channel[n];
    const uint32_t mode = c.chcr >> 2 & 3, jump = h.d_sqwc & 0xFF, stretch = h.d_sqwc >> 16 & 0xFF;
    if (c.qwc)
    {
        if (mode == 2 && stretch && !c.stretch)
            c.stretch = stretch;
        const uint32_t some = std::min({c.qwc, 16u, mode == 2 && stretch ? c.stretch : 16u});
        MoveScratch(h, c.sadr, c.madr, some, n == TO_SPR);
        c.qwc -= some, c.madr += some * 16, c.sadr = (c.sadr + some * 16) & (SCRATCH - 16), c.at += some * 2;
        if (n == TO_SPR && mode == 1 && TagKind(c) == CNT)
            c.tadr = c.madr;
        if (mode == 2 && stretch && !(c.stretch -= some))
            c.madr += jump * 16;
    }
    else if (mode != 1) // without a list, QWC written as 0 while it runs ends it (as VIF1 and GIF do), no list is read
        c.last = true;
    else if (n == TO_SPR)
    {
        const uint8_t* const tag = NextTag(h, n);
        c.at += 2;
        if (tag && (c.chcr & TTE))
            std::memcpy(h.scratch + c.sadr, tag, 16), c.sadr = (c.sadr + 16) & (SCRATCH - 16);
    }
    else // the entries lie in the fast memory, each before its data
    {
        uint32_t w[2];
        std::memcpy(w, h.scratch + c.sadr, 8);
        c.sadr = (c.sadr + 16) & (SCRATCH - 16);
        c.chcr = (c.chcr & 0xFFFF) | (w[0] & 0xFFFF0000);
        c.qwc = w[0] & 0xFFFF, c.madr = w[1] & 0x7FFFFFF0, c.at += 2;
        c.last = TagKind(c) == END || (c.chcr >> 31 && (c.chcr & TIE));
    }
    if (!c.qwc && c.last && (c.chcr & STR))
        End(h, n);
}
// The film decoder and its two transfers. Each one's step may be what another waits for, so the others don't begin before it.
void ActFilm(Machine& h, int actor)
{
    Channel &in = h.channel[TO_IPU], &out = h.channel[FROM_IPU];
    if (actor == A_FILM)
    {
        h.film_at += ipu::Step(h.film, in.chcr & STR);
        if (!h.film.busy)
            h.i_stat |= 1u << I_IPU;
        in.at = std::max(in.at, h.film_at), out.at = std::max(out.at, h.film_at);
        return;
    }
    uint8_t groups[8 * 16];
    if (actor == A_TO_FILM)
    {
        uint32_t words[8 * 4];
        const uint32_t got = Bring(h, TO_IPU, words, std::min(ipu::Room(h.film), 8u) * 4, in.at) / 4;
        std::memcpy(groups, words, got * 16);
        ipu::Put(h.film, groups, got); // (also when that was all: some orders end differently then)
        in.at += got * 2, h.film_at = std::max(h.film_at, in.at);
        return;
    }
    const uint32_t some = ipu::Take(h.film, groups, std::min(out.qwc, 8u));
    for (uint32_t n = 0; n < some; n++, out.madr += 16)
        if (const uint8_t* const to = From(h, out.madr))
            std::memcpy(const_cast<uint8_t*>(to), groups + n * 16, 16);
    out.qwc -= some, out.at += some * 2, h.film_at = std::max(h.film_at, out.at);
    if ((h.d_ctrl & 0x30) == 0x30)
        h.d_stadr = out.madr; // (how far it is, for a transfer that waits for this one)
    if (!out.qwc)
        End(h, FROM_IPU);
}
void Act(Machine& h, int actor)
{
    if (actor >= A_FILM)
        return ActFilm(h, actor);
    if (actor > A_GIF)
        return MoveFast(h, actor == A_FROM ? FROM_SPR : TO_SPR);
    uint32_t words[64];
    if (actor == A_GIF)
    {
        Channel& c = h.channel[GIF];
        const uint32_t got = Bring(h, GIF, words, (uint32_t)(sizeof h.store - h.stored) / 4, c.at) * 4;
        std::memcpy(h.store + h.stored, words, got);
        h.stored += got;
        h.gif.now = c.at;
        // In turns with others, a picture goes in groups of eight.
        const size_t sent = gif::Send(h.gif, 3, h.store, h.gif.takes_turns ? std::min(h.stored, 128u) : h.stored);
        std::memmove(h.store, h.store + sent, h.stored - sent);
        h.stored -= (uint32_t)sent;
        c.at += std::max(got, (uint32_t)sent) / 8;
        return;
    }
    vif::Unit& u = h.vif[actor];
    if (Backwards(h, VIF1) && actor == A_VIF1 && Runs(h, VIF1))
    {
        MoveBack(h);
        Channel& c = h.channel[VIF1];
        for (; c.qwc && h.back_at < h.back.size(); c.qwc--, c.madr += 16, h.back_at += 16, u.at += 2)
            if (const uint8_t* to = From(h, c.madr))
                std::memcpy(const_cast<uint8_t*>(to), &h.back[h.back_at], 16);
        if (!c.qwc)
            End(h, VIF1);
        return;
    }
    if (const uint32_t got = Bring(h, (uint32_t)actor, words, vif::Room(u), u.at))
        vif::Put(u, words, got);
    vif::Work(u);
    if (u.interrupt)
        u.interrupt = false, h.i_stat |= 1u << (I_VIF0 + actor);
}
uint32_t Csr(const Machine& h) { return h.csr | (h.chip.told & 3); }
void AskAboutChip(Machine& h, uint32_t before) // what is new in CSR, and wanted, is an interrupt
{
    if (Csr(h) & ~before & ~(h.imr >> 8) & 0x1F)
        h.i_stat |= 1u << I_GS;
}
void Kicked(vu::Unit& u, uint32_t address)
{
    auto& m = static_cast<vu::Machine&>(u);
    auto& g = *(gif::Unit*)u.kick_user;
    g.now = m.cycles + m.main_ahead;
    gif::Kick(g, u.mem, address);
}

void Start(Machine& h, uint32_t n, uint32_t v)
{
    Channel& c = h.channel[n];
    if (n == TO_IPU) // (whether more is to come makes a difference for an order that waits)
        h.film.waits = false, h.film_at = std::max(h.film_at, h.now);
    if (c.chcr & STR) // it runs: it can only be stopped
    {
        if (!(v & STR))
            c.chcr &= ~STR;
        return;
    }
    c.chcr = (v & 0xC) == 0xC ? v & ~8u : v; // (mode 3 doesn't exist; PCSX2 takes it as a list, for Final Fantasy XII)
    if (!(v & STR))
        return;
    if (n == FROM_IPU && !c.qwc) // it asks for nothing: over at once (every other one takes 0 as 65,536)
        return End(h, n);
    const bool list = (c.chcr >> 2 & 3) == 1;
    if (!list && !c.qwc)
        c.qwc = 0x10000;
    c.last = !list || (c.qwc && LastTag(c));
    c.stretch = 0;
    (n <= VIF1 ? h.vif[n].at : c.at) = std::max(n <= VIF1 ? h.vif[n].at : c.at, h.now);
    if ((h.d_ctrl & 0xC) || ((h.d_ctrl & 0x30) && (h.d_ctrl & 0xC0)))
        h.left_out++; // the ring in memory, waiting for one another
}

// --- the four timers ---
// Mode bits: 0-1 the clock (the bus clock, half the processor's; it by 16; by 256; lines), 2-5 gates (not here: counted as left out),
// 6 back to 0 at the compare value, 7 counting on, 8 interrupt at the compare value, 9 interrupt when it runs over, 10 and 11 the two flags
// (a written one clears a flag). A flag is set only while its interrupt is on (as PCSX2 does), and the interrupt comes only when the flag
// goes from 0 to 1, so a program has to clear the flag to get the next.
constexpr uint32_t T_ZERO = 0x40, T_ON = 0x80, T_AT_COMP = 0x100, T_AT_OVER = 0x200, T_COMP = 0x400, T_OVER = 0x800;
int64_t TimerTick(const Machine::Timer& t) // processor cycles per count
{
    switch (t.mode & 3)
    {
    case 0: return 2;
    case 1: return 32;
    case 2: return 512;
    default: return LINE_CYCLES;
    }
}
int64_t ToCompare(const Machine::Timer& t) { const uint32_t d = (t.comp - t.count) & 0xFFFF; return d ? d : 0x10000; }
void Flag(Machine& h, int n, uint32_t flag, uint32_t wanted)
{
    Machine::Timer& t = h.timer[n];
    if (!(t.mode & wanted))
        return;
    if (!(t.mode & flag))
        h.i_stat |= 1u << (I_TIMER0 + n);
    t.mode |= flag;
}
// Brings timer n's count up to `now`, with the flags and interrupts of the way.
void Count(Machine& h, int n, int64_t now)
{
    Machine::Timer& t = h.timer[n];
    if (!(t.mode & T_ON) || now <= t.since)
    {
        t.since = std::max(t.since, now);
        return;
    }
    const int64_t tick = TimerTick(t);
    int64_t ticks = (now - t.since) / tick;
    t.since += ticks * tick;
    while (ticks > 0)
    {
        const int64_t to_comp = ToCompare(t), step = std::min({ticks, to_comp, (int64_t)(0x10000 - t.count)});
        ticks -= step, t.count += (uint32_t)step;
        if (t.count == 0x10000)
            t.count = 0, Flag(h, n, T_OVER, T_AT_OVER);
        if (step == to_comp)
        {
            Flag(h, n, T_COMP, T_AT_COMP);
            if (t.mode & T_ZERO)
                t.count = 0;
        }
    }
}
// When timer n next asks for an interrupt (NEVER: it won't by itself).
int64_t TimerDue(const Machine& h, int n)
{
    const Machine::Timer& t = h.timer[n];
    if (!(t.mode & T_ON))
        return NEVER;
    int64_t ticks = NEVER;
    if ((t.mode & T_AT_COMP) && !(t.mode & T_COMP))
        ticks = ToCompare(t);
    if ((t.mode & T_AT_OVER) && !(t.mode & T_OVER))
        ticks = std::min<int64_t>(ticks, 0x10000 - t.count);
    return ticks == NEVER ? NEVER : t.since + ticks * TimerTick(t);
}
bool IsTimer(uint32_t address) { return address >= 0x10000000 && address < 0x10002000 && !(address & 0x7C0); }
uint32_t ReadTimer(Machine& h, uint32_t address)
{
    const int n = address >> 11 & 3;
    Count(h, n, h.now);
    const Machine::Timer& t = h.timer[n];
    switch (address & 0x30)
    {
    case 0x00: return t.count;
    case 0x10: return t.mode;
    case 0x20: return t.comp;
    default: return n < 2 ? t.hold : 0; // (T2 and T3 have no hold register)
    }
}
void WriteTimer(Machine& h, uint32_t address, uint32_t v)
{
    const int n = address >> 11 & 3;
    Count(h, n, h.now);
    Machine::Timer& t = h.timer[n];
    switch (address & 0x30)
    {
    case 0x00: t.count = v & 0xFFFF; break;
    case 0x10:
    {
        const uint32_t was = t.mode;
        t.mode = (v & 0x3FF) | (was & ~v & (T_COMP | T_OVER));
        if ((t.mode ^ was) & 3 || !(was & T_ON)) // another clock, or it starts: counting begins now
            t.since = h.now;
        if (t.mode & 4)
            h.left_out++; // gates (counting only while the picture is in its pause, and so on)
        break;
    }
    case 0x20: t.comp = v & 0xFFFF; break;
    default:
        if (n < 2)
            t.hold = v & 0xFFFF;
    }
}
} // namespace

void Reset(Machine& h, uint8_t* ram, uint8_t* scratch, vu::Machine* vu0, vu::Machine* vu1)
{
    h = {};
    h.ram = ram, h.scratch = scratch, h.vu[0] = vu0, h.vu[1] = vu1;
    gs::Reset(h.chip);
    h.chip.limit = FIELD_PIXELS;
    gif::Reset(h.gif, &h.chip);
    ipu::Reset(h.film);
    vif::Reset(h.vif[0], 0, vu0, nullptr);
    vif::Reset(h.vif[1], 1, vu1, &h.gif);
    vu1->kick = Kicked, vu1->kick_user = &h.gif;
    h.d_enable = 0x1201;
    h.imr = 0x7F00;
    h.blank_at = FIELD_CYCLES - BLANK_CYCLES;
}
void Run(Machine& h, int64_t now)
{
    if (now < h.now)
        return;
    if (now < h.quiet_until && !h.ask_anew && !h.vu[0]->running && !h.vu[1]->running)
    {
        h.now = now;
        return;
    }
    h.seen_at = 0;
    const uint32_t before = Csr(h);
    const int actors = Actors(h);
    for (;;)
    {
        int64_t first = NEVER;
        int who = 0;
        for (int a = 0; a < actors; a++)
            if (const int64_t at = Due(h, a); at < first)
                first = at, who = a;
        // The vector units go along: a program's end may be what somebody waits for, and unit 1 sends lists of its own.
        const int64_t until = std::min(first, now);
        bool moved = false;
        for (vu::Machine* m : h.vu)
            if (m->running && m->cycles + m->main_ahead < until && (m == h.vu[1] || h.vif[0].inside))
                vu::CatchUp(*m, until), moved = true;
        if (moved)
            continue;
        if (first > now)
            break;
        Act(h, who);
    }
    for (int n = 0; n < 4; n++)
        Count(h, n, now);
    h.now = now;
    for (; h.blank_at <= now; h.blank = !h.blank)
    {
        gs::NextPicture(h.chip);
        h.i_stat |= 1u << (h.blank ? I_VBLANK_END : I_VBLANK);
        if (!h.blank)
            h.csr = (h.csr | CSR_VSINT) ^ CSR_FIELD, h.pictures++;
        h.blank_at += h.blank ? FIELD_CYCLES - BLANK_CYCLES : BLANK_CYCLES;
    }
    if (const int64_t line = now / LINE_CYCLES; line != h.line)
        h.line = line, h.csr |= CSR_HSINT;
    AskAboutChip(h, before);
    h.quiet_until = 0;
    if (h.vu[0]->running || h.vu[1]->running || h.vif[0].inside || h.vif[1].inside)
        return;
    int64_t first = std::min(h.blank_at, (h.line + 1) * LINE_CYCLES);
    for (int a = 0; a < actors; a++)
        first = std::min(first, Due(h, a));
    for (int n = 0; n < 4; n++)
        first = std::min(first, TimerDue(h, n));
    h.quiet_until = first;
}
bool Vu0Alone(const Machine& h)
{
    auto& m = const_cast<Machine&>(h);
    return !h.ask_anew && !h.vu[0]->running && !Runs(m, VIF0) && Due(m, A_VIF0) == NEVER && Due(m, A_FROM) == NEVER;
}
int64_t Next(const Machine& h)
{
    int64_t first = h.blank_at;
    const int actors = Actors(h);
    for (int a = 0; a < actors; a++)
        first = std::min(first, Due(const_cast<Machine&>(h), a));
    for (int n = 0; n < 4; n++) // a timer's interrupt
        first = std::min(first, TimerDue(h, n));
    for (const vif::Unit& u : h.vif) // when a program ends nobody knows before
        if (u.inside && u.wait != vif::Wait::NOTHING && u.vu->running)
            first = std::min(first, h.now + 256);
    // A running program of unit 1 may kick a list with SIGNAL or FINISH at any cycle, and nobody knows when before:
    // look again at once, or a caller that follows Next sees the chip's interrupt up to a whole block (or picture) late. Most games switch these
    // interrupts off (whoever asks the chip itself gets the answer of that very cycle). Then it is enough to look as often as for a program's end.
    if (h.vu[1] && h.vu[1]->running)
        first = std::min(first, h.now + (~h.imr >> 8 & 3 && h.i_mask >> I_GS & 1 ? 1 : 256));
    // The start of the next line, when HSINT is wanted.
    if (!(h.imr >> 8 & CSR_HSINT))
        first = std::min(first, (h.now / LINE_CYCLES + 1) * LINE_CYCLES);
    return std::max(first, h.now + 1);
}
int PendingInterrupt(const Machine& h)
{
    const uint32_t waits = h.i_stat & h.i_mask & 0xFFFF;
    return waits ? std::countr_zero(waits) : -1;
}
int PendingTransfer(const Machine& h)
{
    const uint32_t waits = h.d_stat & h.d_stat >> 16 & 0xFFFF;
    return waits ? std::countr_zero(waits) : -1;
}

namespace
{
// Which channel an address belongs to, or CHANNELS.
uint32_t ChannelAt(uint32_t address)
{
    switch (address >> 8)
    {
    case 0x100080: return VIF0;
    case 0x100090: return VIF1;
    case 0x1000A0: return GIF;
    case 0x1000B0: return FROM_IPU;
    case 0x1000B4: return TO_IPU;
    case 0x1000D0: return FROM_SPR;
    case 0x1000D4: return TO_SPR;
    default: return CHANNELS; // (5 to 7 belong to the link with the I/O processor)
    }
}
uint32_t ReadWord(Machine& h, uint32_t address)
{
    if (IsTimer(address))
        return ReadTimer(h, address);
    if (const uint32_t n = ChannelAt(address); n < CHANNELS)
    {
        const Channel& c = h.channel[n];
        switch (address & 0xF0)
        {
        case 0x00: return c.chcr;
        case 0x10: return c.madr;
        case 0x20: return c.qwc & 0xFFFF;
        case 0x30: return c.tadr;
        case 0x40: return c.asr[0];
        case 0x50: return c.asr[1];
        case 0x80: return c.sadr;
        default: return 0;
        }
    }
    if (address >> 10 == 0x10003800 >> 10 || address >> 10 == 0x10003C00 >> 10)
    {
        const uint32_t n = address >> 10 & 1, v = vif::ReadRegister(h.vif[n], address & 0x3FF);
        if (n && !(address & 0x3F0) && (h.vif[1].stat & vif::FDR)) // the store holds pixels now
        {
            MoveBack(h);
            return (v & ~(31u << 24)) | (uint32_t)std::min<size_t>(16, (h.back.size() - h.back_at) / 16) << 24;
        }
        return v;
    }
    switch (address)
    {
    case 0x10003010: return (uint32_t)h.gif.closed_by_mode | (uint32_t)h.gif.takes_turns << 2;
    case 0x10003020: // GIF_STAT
    {
        const gif::Unit& g = h.gif;
        const bool way2 = h.vif[1].inside && h.vif[1].wait == vif::Wait::TURN && !vif::Ready(h.vif[1]);
        return (uint32_t)g.closed_by_mode | (uint32_t)g.closed_by_vif << 1 | (uint32_t)g.takes_turns << 2 | (uint32_t)g.stopped << 3 |
               (uint32_t)g.interrupted << 5 | (uint32_t)(h.stored && g.way != 3 && !g.closed_by_mode && !g.closed_by_vif) << 6 | (uint32_t)way2 << 7 |
               (uint32_t)!g.kicked.empty() << 8 | (uint32_t)(g.way != 0) << 9 | g.way << 10 | (uint32_t)h.to_main << 12 | (h.stored / 16) << 24;
    }
    case 0x1000E000: return h.d_ctrl;
    case 0x1000E010: return h.d_stat;
    case 0x1000E020: return h.d_pcr;
    case 0x1000E030: return h.d_sqwc;
    case 0x1000E040: return h.d_rbsr;
    case 0x1000E050: return h.d_rbor;
    case 0x1000E060: return h.d_stadr;
    case 0x1000F000: return h.i_stat;
    case 0x1000F010: return h.i_mask;
    case 0x1000F520: case 0x1000F590: return h.d_enable;
    default: return 0;
    }
}
bool Mine(uint32_t address)
{
    return IsTimer(address) || (address >= 0x10002000 && address < 0x10008000) || ChannelAt(address) < CHANNELS || (address >= 0x1000E000 && address < 0x1000E070) ||
           (address & ~0x1Fu) == 0x1000F000 || (address & ~15u) == 0x1000F520 || (address & ~15u) == 0x1000F590 || address >> 16 == 0x1200;
}
void GoOn(Machine& h) // transfers that were held up don't make up for lost time
{
    for (Channel& c : h.channel)
        c.at = std::max(c.at, h.now);
    for (vif::Unit& u : h.vif)
        u.at = std::max(u.at, h.now);
    h.film_at = std::max(h.film_at, h.now);
}
void WriteWord(Machine& h, uint32_t address, uint32_t v)
{
    if (IsTimer(address))
        return WriteTimer(h, address, v);
    if (const uint32_t n = ChannelAt(address); n < CHANNELS)
    {
        Channel& c = h.channel[n];
        const bool fast = n == FROM_SPR || n == TO_SPR;
        switch (address & 0xF0)
        {
        case 0x00: Start(h, n, v); break;
        case 0x10: c.madr = v & (fast ? 0x7FFFFFF0 : 0xFFFFFFF0); break;
        case 0x20: c.qwc = v & 0xFFFF; break;
        case 0x30: c.tadr = v & ~15u; break;
        case 0x40: c.asr[0] = v & ~15u; break;
        case 0x50: c.asr[1] = v & ~15u; break;
        case 0x80: c.sadr = v & (SCRATCH - 16); break;
        default: break;
        }
        return;
    }
    if (address >> 10 == 0x10003800 >> 10 || address >> 10 == 0x10003C00 >> 10)
    {
        vif::Unit& u = h.vif[address >> 10 & 1];
        u.at = std::max(u.at, h.now);
        return vif::WriteRegister(u, address & 0x3FF, v);
    }
    switch (address)
    {
    case 0x10002000: // IPU_CMD. Decoding squares takes a while to begin: some games change the transfer just after the order.
        if (ipu::Order(h.film, v))
            h.i_stat |= 1u << I_IPU;
        h.film_at = std::max(h.film_at, h.now) + (v >> 28 == 1 || v >> 28 == 2 ? 512 : 16);
        break;
    case 0x10002010: // IPU_CTRL
        if (v >> 30 & 1)
            ipu::Reset(h.film), h.i_stat |= 1u << I_IPU;
        ipu::Set(h.film, v);
        break;
    case 0x10003000: // GIF_CTRL
        if (v & 1)
            gif::Reset(h.gif, &h.chip), h.stored = 0;
        h.gif.stopped = v >> 3 & 1, gif::GoOn(h.gif, h.now);
        break;
    case 0x10003010: // GIF_MODE; with IMT way 1's waiting lists may go now, inside way 3's open picture
        h.gif.closed_by_mode = v & 1, h.gif.takes_turns = v >> 2 & 1, gif::GoOn(h.gif, h.now);
        break;
    case 0x1000E000: h.d_ctrl = v, GoOn(h); break;
    case 0x1000E010: h.d_stat = (h.d_stat & ~(v & 0xFFFF)) ^ (v & 0xFFFF0000); break; // written ones clear below and turn round above
    case 0x1000E020: h.d_pcr = v; break;
    case 0x1000E030: h.d_sqwc = v; break;
    case 0x1000E040: h.d_rbsr = v; break;
    case 0x1000E050: h.d_rbor = v; break;
    case 0x1000E060: h.d_stadr = v; break;
    case 0x1000F000: h.i_stat &= ~v; break;
    case 0x1000F010: h.i_mask ^= v & 0x7FFF; break;
    case 0x1000F590: h.d_enable = v, GoOn(h); break;
    default: break;
    }
}
void WriteChip(Machine& h, uint32_t address, uint64_t v)
{
    const uint32_t before = Csr(h);
    switch (address & 0xFFF0)
    {
    case 0x1000: // CSR: ones clear
        if (v >> 9 & 1)
        {
            // Where each way is inside its packet belongs to the GIF, which a reset of the chip leaves alone (PCSX2's gsCSRwrite).
            gs::Path path[3];
            std::copy(std::begin(h.chip.path), std::end(h.chip.path), path);
            gs::ResetRegisters(h.chip);
            std::copy(std::begin(path), std::end(path), h.chip.path);
            h.csr = 0, h.imr = 0x7F00;
            std::memset(h.chip_regs, 0, sizeof h.chip_regs);
            gif::GoOn(h.gif, h.now); // a SIGNAL that held way 1's waiting lists up is gone with the reset
            return;
        }
        h.csr &= ~((uint32_t)v & 0x1C);
        if (v & 3)
            gs::Answer(h.chip, (uint32_t)v & 3), gif::GoOn(h.gif, h.now);
        AskAboutChip(h, before & ~((uint32_t)v & 0x1F)); // (a mark that had waited is a new one)
        return;
    case 0x1010:
        if (Csr(h) & (h.imr & ~(uint32_t)v) >> 8 & 0x1F)
            h.i_stat |= 1u << I_GS;
        h.imr = ((uint32_t)v & 0x1F00) | 0x6000;
        return;
    case 0x1040: h.to_main = v & 1; return;
    case 0x1080: h.chip.signal = (uint32_t)v, h.chip.label = (uint32_t)(v >> 32); return;
    case 0x0000: h.chip.pmode = v; return;
    case 0x0020: h.chip.smode2 = v; return;
    case 0x0070: h.chip.dispfb[0] = v; return;
    case 0x0080: h.chip.display[0] = v; return;
    case 0x0090: h.chip.dispfb[1] = v; return;
    case 0x00A0: h.chip.display[1] = v; return;
    default: return; // what the television gets: pulses, background
    }
}
uint64_t ReadChip(const Machine& h, uint32_t address)
{
    if ((address & 0xFFF0) == 0x1080)
        return h.chip.signal | (uint64_t)h.chip.label << 32;
    return Csr(h) | CSR_WHO; // (all others show CSR)
}
void WriteStore(Machine& h, uint32_t which, const void* in) // 16 bytes straight into a store: 0, 1 the data units', 2 way 3's, 3 the film decoder's
{
    uint32_t w[4];
    std::memcpy(w, in, 16);
    // The processor waits until there is room, and its time goes on (`now` afterwards).
    for (int64_t from = h.now, wait = from; (which == 3 ? !ipu::Room(h.film) : which == 2 ? h.stored + 16 > sizeof h.store : vif::Room(h.vif[which]) < 4); wait += 64)
    {
        if (wait > from + 1000000) // the console would hang
        {
            h.left_out++;
            return;
        }
        Run(h, wait);
    }
    h.quiet_until = 0; // (Run has worked it out without what comes now)
    if (which == 3)
        ipu::Put(h.film, w, 1), h.film_at = std::max(h.film_at, h.now);
    else if (which == 2)
        std::memcpy(h.store + h.stored, w, 16), h.stored += 16, h.channel[GIF].at = std::max(h.channel[GIF].at, h.now);
    else
        vif::Put(h.vif[which], w, 4), h.vif[which].at = std::max(h.vif[which].at, h.now);
}
} // namespace

bool Read(Machine& h, uint32_t address, void* out, uint32_t size)
{
    if (!Mine(address))
        return false;
    uint8_t line[16] = {};
    if (address >> 16 == 0x1200)
    {
        const uint64_t v = ReadChip(h, address);
        std::memcpy(line, &v, 8);
    }
    else if (address >> 12 == 0x10005) // pixels
    {
        h.quiet_until = 0; // (room for more of them)
        MoveBack(h);
        if (h.back_at < h.back.size())
            std::memcpy(line, &h.back[h.back_at], 16), h.back_at += 16;
    }
    else if (address >> 12 == 0x10007) // squares of a film
    {
        h.quiet_until = 0;
        if (!(address & 0x10) && ipu::Take(h.film, line, 1))
            h.film_at = std::max(h.film_at, h.now);
    }
    else if (address >> 12 == 0x10002)
    {
        const uint64_t v = ipu::Read(h.film, address >> 4 & 3);
        std::memcpy(line, &v, 8);
    }
    else
    {
        const uint32_t v = ReadWord(h, address & ~15u);
        std::memcpy(line, &v, 4);
    }
    std::memcpy(out, line + (address & 15), std::min(size, 16 - (address & 15)));
    return true;
}
bool Write(Machine& h, uint32_t address, const void* in, uint32_t size)
{
    if (!Mine(address))
        return false;
    h.quiet_until = 0, h.seen_at = 0;
    const uint32_t place = address & 15, line = address & ~15u, all = std::min(size, 16 - place);
    if (address >= 0x10004000 && address < 0x10008000)
    {
        if (size == 16 && (address < 0x10007000 || (address & 0x10)))
            WriteStore(h, (address >> 12) - 0x10004, in);
        return true;
    }
    // Registers where a one means "do it" or "clear" take only the bytes that were written; the others keep the rest.
    // (A timer's mode is not one of them, though ones clear its flags: a narrow store merges with what it holds, flags read as ones included,
    // as PCSX2 does it (af289635, HwWrite.cpp _hwWrite8/_hwWrite16: read the word, put the bytes in, write the word).)
    const bool chip = address >> 16 == 0x1200, acts = line == 0x1000E010 || line == 0x1000F000 || line == 0x1000F010 || line == 0x12001000;
    uint8_t bytes[16] = {};
    if (chip && line == 0x12001080)
        Read(h, line, bytes, 16);
    else if (chip && !acts)
        std::memcpy(bytes, &h.chip_regs[line >> 4 & 15], 8);
    else if (!acts && size < 4)
        Read(h, line, bytes, 16);
    std::memcpy(bytes + place, in, all);
    uint64_t v;
    std::memcpy(&v, bytes, 8);
    if (chip)
    {
        if (line < 0x12000100)
            h.chip_regs[line >> 4 & 15] = v;
        if (place < 8)
            WriteChip(h, line, v);
    }
    else if (place < 4)
        WriteWord(h, line, (uint32_t)v);
    return true;
}
} // namespace hw
