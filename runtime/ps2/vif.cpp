// Copyright 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Modified for RecompArch: see vif.h.
#include "vif.h"

#include <algorithm>
#include <cstring>

namespace vif
{
namespace
{
enum Order : uint32_t
{
    O_NOP = 0x00, O_STCYCL = 0x01, O_OFFSET = 0x02, O_BASE = 0x03, O_ITOP = 0x04, O_STMOD = 0x05, O_MSKPATH3 = 0x06, O_MARK = 0x07, O_FLUSHE = 0x10,
    O_FLUSH = 0x11, O_FLUSHA = 0x13, O_MSCAL = 0x14, O_MSCALF = 0x15, O_MSCNT = 0x17, O_STMASK = 0x20, O_STROW = 0x30, O_STCOL = 0x31, O_MPG = 0x4A,
    O_DIRECT = 0x50, O_DIRECTHL = 0x51, O_UNPACK = 0x60
};
uint32_t OrderOf(const Unit& u) { return u.code >> 24 & ((u.code >> 24 & 0x60) == O_UNPACK ? 0x60 : 0x7F); }
constexpr uint32_t OrFull(uint32_t v) { return v ? v : 256; } // (a count of 0 means 256)

// --- UNPACK: numbers of 32, 16 or 8 bits (or colours of 5 5 5 1), one to four at a time, each vector to its own 16 bytes ---
struct Shape
{
    uint32_t lanes, bits, bytes; // of a vector as it is sent
};
Shape ShapeOf(uint32_t code)
{
    const uint32_t lanes = (code >> 26 & 3) + 1, bits = 32u >> (code >> 24 & 3);
    if (bits == 4) // only V4-5 is one
        return {lanes, 0, lanes == 4 ? 2u : 0u};
    return {lanes, bits, lanes * bits / 8};
}
uint32_t SentVectors(const Unit& u, uint32_t written) // of so many written ones, how many come from the stream
{
    const uint32_t cl = u.cycle & 0xFF, wl = OrFull(u.cycle >> 8 & 0xFF);
    return cl >= wl ? written : cl * (written / wl) + std::min(written % wl, cl);
}
uint32_t Element(const Unit& u, uint32_t byte, uint32_t bits, bool plain) // of the data; past its end what comes next in the store
{
    const uint32_t n = byte / 4;
    uint32_t v = 0;
    if (n < u.data.size())
        v = u.data[n];
    else if (n - u.data.size() < u.count)
        v = u.store[u.first + n - u.data.size()];
    v >>= byte % 4 * 8;
    return bits == 32 ? v : plain ? v & ((1u << bits) - 1) : (uint32_t)((int32_t)(v << (32 - bits)) >> (32 - bits));
}
void Unpack(Unit& u)
{
    const Shape s = ShapeOf(u.code);
    const uint32_t cl = u.cycle & 0xFF, wl = OrFull(u.cycle >> 8 & 0xFF), count = OrFull(u.code >> 16 & 0xFF);
    const bool masked = u.code >> 28 & 1, plain = u.code >> 14 & 1;
    uint32_t at = u.address * 16, from = 0, place = 0; // (place: which one of the group of `cl` or `wl`)
    for (uint32_t n = 0; n < count && s.bytes; n++, at += 16)
    {
        uint32_t* const to = (uint32_t*)(void*)(u.vu->mem + (at & u.vu->mem_mask & ~15u));
        for (uint32_t lane = 0; lane < 4; lane++)
        {
            uint32_t v;
            if (!s.bits)
            {
                const uint32_t c = Element(u, from, 16, true);
                v = lane == 3 ? c >> 8 & 0x80 : (c >> (5 * lane) & 0x1F) << 3;
            }
            else // one number fills all four, two go in twice, and a third's neighbour is the next vector's first
                v = Element(u, from + (s.lanes == 1 ? 0 : s.lanes == 2 ? lane & 1 : lane) * s.bits / 8, s.bits, plain);
            const uint32_t which = masked ? u.mask >> (std::min(place, 3u) * 8 + lane * 2) & 3 : 0;
            if (which == 3)
                continue;
            if (which == 1)
                v = u.row[lane];
            else if (which == 2)
                v = u.col[std::min(place, 3u)];
            else if (s.bits && u.mode == 1)
                v += u.row[lane];
            else if (s.bits && u.mode == 2)
                v = u.row[lane] += v;
            else if (s.bits && u.mode == 3)
                u.row[lane] = v;
            std::memcpy(to + lane, &v, 4);
        }
        place++;
        if (cl < wl) // more is written than sent: the rest of a group comes from the masks
        {
            from += place <= cl ? s.bytes : 0;
            place = place == wl ? 0 : place;
        }
        else // some places are jumped over
        {
            from += s.bytes;
            if (place >= wl)
                at += (cl - wl) * 16, place = 0;
        }
    }
}

// --- the orders ---
void StartProgram(Unit& u, uint32_t address)
{
    u.vu->itop = u.itop = u.itops & (u.number ? 0x3FF : 0xFF);
    if (u.number)
    {
        // Two halves of the memory take turns: a program works on one while the next data goes to the other.
        u.vu->top = u.top = u.tops & 0x3FF;
        u.tops = (u.stat & DBF) ? u.base : u.base + u.ofst;
        u.stat ^= DBF;
    }
    vu::StartAt(*u.vu, address, u.at);
}
void Finish(Unit& u) // all its words are there, and nothing is left to wait for
{
    const uint32_t imm = u.code & 0xFFFF, order = OrderOf(u);
    switch (order)
    {
    case O_STCYCL: u.cycle = imm; break;
    case O_OFFSET: u.stat &= ~(uint32_t)DBF, u.ofst = imm & 0x3FF, u.tops = u.base; break;
    case O_BASE: u.base = imm & 0x3FF; break;
    case O_ITOP: u.itops = imm & 0x3FF; break;
    case O_STMOD: u.mode = imm & 3; break;
    case O_MSKPATH3: u.gif->closed_by_vif = imm >> 15 & 1, u.gif->changed = u.at; break;
    case O_MARK: u.mark = imm, u.stat |= MRK; break;
    case O_MSCAL: case O_MSCALF: StartProgram(u, imm * 8); break;
    case O_MSCNT: StartProgram(u, u.vu->pc); break;
    case O_UNPACK: Unpack(u); break;
    default: break;
    }
    u.inside = false;
    u.num = 0;
    u.data.clear();
    if (u.tells) // the order said "tell the main processor". MARK does that without stopping
        u.stat |= order == O_MARK ? INT : INT | VIS, u.interrupt = true;
}
void Begin(Unit& u, uint32_t word)
{
    u.code = word;
    u.tells = word >> 31 && !(u.err & 1);
    u.inside = true;
    u.wait = Wait::NOTHING;
    u.left = u.part_count = 0;
    u.stat &= ~(uint32_t)ER1;
    const uint32_t imm = word & 0xFFFF, order = OrderOf(u);
    const bool only_1 = order == O_OFFSET || order == O_BASE || order == O_MSKPATH3 || order == O_FLUSH || order == O_FLUSHA || order == O_DIRECT || order == O_DIRECTHL;
    switch (u.number || !only_1 ? order : 0x7F)
    {
    case O_NOP: case O_STCYCL: case O_OFFSET: case O_BASE: case O_ITOP: case O_STMOD: case O_MSKPATH3: case O_MARK: break;
    case O_FLUSHE: case O_MSCAL: case O_MSCNT: u.wait = Wait::PROGRAM; break;
    case O_FLUSH: case O_MSCALF: u.wait = u.number ? Wait::LISTS : Wait::PROGRAM; break;
    case O_FLUSHA: u.wait = Wait::ALL_LISTS; break;
    case O_STMASK: u.left = 1; break;
    case O_STROW: case O_STCOL: u.left = 4; break;
    case O_MPG:
        u.num = OrFull(word >> 16 & 0xFF);
        u.left = u.num * 2, u.address = imm * 8, u.wait = Wait::PROGRAM;
        break;
    case O_DIRECT: case O_DIRECTHL: u.left = (imm ? imm : 0x10000) * 4, u.wait = Wait::TURN; break;
    case O_UNPACK:
        u.num = OrFull(word >> 16 & 0xFF);
        u.left = (SentVectors(u, u.num) * ShapeOf(word).bytes + 3) / 4;
        u.address = (imm & 0x3FF) + (u.number && (imm & 0x8000) ? u.tops : 0);
        break;
    default: // no order: the console says so and goes on with the next word
        u.left_out++;
        if (!(u.err & 4))
            u.stat |= ER1;
        u.tells = u.inside = false;
    }
}
bool Over(const Unit& u) // what it waited for
{
    switch (u.wait)
    {
    case Wait::PROGRAM: return !u.vu->running;
    case Wait::LISTS: return !u.vu->running && !gif::Busy(*u.gif, false);
    case Wait::ALL_LISTS: return !u.vu->running && !gif::Busy(*u.gif, true);
    case Wait::TURN: return gif::MayGo(*u.gif, 2, OrderOf(u) == O_DIRECTHL);
    default: return true;
    }
}
uint32_t Data(Unit& u) // gives the order words from the store; how many it took
{
    const uint32_t* const w = u.store + u.first;
    uint32_t n = std::min(u.left, u.count);
    switch (OrderOf(u))
    {
    case O_STMASK: u.mask = *w; break;
    case O_STROW: std::memcpy(u.row + 4 - u.left, w, n * 4); break;
    case O_STCOL: std::memcpy(u.col + 4 - u.left, w, n * 4); break;
    case O_MPG:
        vu::Upload(*u.vu, u.address, w, n * 4);
        u.address += n * 4, u.num = (u.left - n + 1) / 2;
        break;
    case O_UNPACK: u.data.insert(u.data.end(), w, w + n); break;
    default: // DIRECT, in groups of four words
    {
        const bool whole = OrderOf(u) == O_DIRECTHL;
        u.gif->now = u.at;
        if (u.part_count == 0 && n >= 4)
        {
            n = (uint32_t)gif::Send(*u.gif, 2, (const uint8_t*)w, n / 4 * 16, whole) / 4;
            if (!n)
                u.wait = Wait::TURN;
            break;
        }
        n = std::min(n, 4 - u.part_count);
        std::memcpy(u.part + u.part_count, w, n * 4);
        u.part_count += n;
        if (u.part_count == 4 && gif::Send(*u.gif, 2, (const uint8_t*)u.part, 16, whole))
            u.part_count = 0;
        else if (u.part_count == 4) // the last word stays in the store until the group is taken
            u.part_count--, n--, u.wait = Wait::TURN;
    }
    }
    u.left -= n;
    return n;
}
void Took(Unit& u, uint32_t words) // four words in two cycles of the main processor
{
    u.first += words, u.count -= words, u.half += words;
    u.at += u.half / 2, u.half &= 1;
}
uint32_t ReadStat(const Unit& u)
{
    const bool stopped = u.stat & (VSS | VFS | VIS);
    uint32_t v = u.stat | (u.inside ? 1 : stopped && u.count ? 2 : 0);
    if (u.inside && u.wait != Wait::NOTHING && !Over(u))
        v |= u.wait != Wait::TURN && u.vu->running ? VEW : VGW;
    // (On the console the store counts as empty while an order's interrupt holds it up: ps2autotests dma/vif/intstall.)
    return v | ((u.stat & VIS) ? 0 : (u.count + 3) / 4) << 24;
}
} // namespace

void Reset(Unit& u, uint32_t number, vu::Machine* vu, gif::Unit* gif)
{
    u = {};
    u.number = number, u.vu = vu, u.gif = gif;
}
void Put(Unit& u, const uint32_t* words, uint32_t count)
{
    if (u.first + u.count + count > sizeof u.store / 4)
        std::memmove(u.store, u.store + u.first, u.count * 4), u.first = 0;
    std::memcpy(u.store + u.first + u.count, words, count * 4);
    u.count += count;
}
bool Ready(const Unit& u)
{
    if ((u.stat & VFS) || (!u.inside && (u.stat & (VSS | VIS))))
        return false;
    return u.inside ? Over(u) && (u.count || !u.left) : u.count != 0;
}
void Work(Unit& u)
{
    for (const int64_t until = u.at + 32; u.at < until && Ready(u);)
    {
        if (!u.inside)
        {
            const uint32_t word = u.store[u.first];
            Took(u, 1);
            Begin(u, word);
        }
        else
        {
            u.wait = Wait::NOTHING;
            if (u.left)
                Took(u, Data(u));
        }
        if (u.inside && !u.left && Over(u))
            Finish(u);
    }
}
uint32_t ReadRegister(const Unit& u, uint32_t offset)
{
    switch (offset & 0x3F0)
    {
    case 0x000: return ReadStat(u);
    case 0x020: return u.err;
    case 0x030: return u.mark;
    case 0x040: return u.cycle;
    case 0x050: return u.mode;
    case 0x060: // (of an UNPACK, what isn't there yet; unit 0's has only eight bits)
    {
        uint32_t v = u.num;
        if (u.inside && OrderOf(u) == O_UNPACK && v)
        {
            const uint32_t bytes = std::max(1u, ShapeOf(u.code).bytes), sent = (uint32_t)u.data.size() * 4 / bytes;
            while (v && SentVectors(u, u.num - v + 1) <= sent)
                v--;
        }
        return u.number ? v : v & 0xFF;
    }
    case 0x070: return u.mask;
    case 0x080: return u.code;
    case 0x090: return u.itops;
    case 0x0A0: return u.base;
    case 0x0B0: return u.ofst;
    case 0x0C0: return u.tops;
    case 0x0D0: return u.itop;
    case 0x0E0: return u.top;
    case 0x100: case 0x110: case 0x120: case 0x130: return u.row[offset >> 4 & 3];
    case 0x140: case 0x150: case 0x160: case 0x170: return u.col[offset >> 4 & 3];
    default: return 0;
    }
}
void WriteRegister(Unit& u, uint32_t offset, uint32_t v)
{
    switch (offset & 0x3F0)
    {
    case 0x000:
        if (u.number)
            u.stat = (u.stat & ~(uint32_t)FDR) | (v & FDR);
        break;
    case 0x010:
        if (v & 1) // everything is forgotten, but not what its registers say about UNPACK
        {
            u.stat = u.err = u.first = u.count = u.left = u.part_count = u.num = 0;
            u.inside = u.tells = u.interrupt = false;
            u.wait = Wait::NOTHING;
            u.data.clear();
            if (u.number)
                u.gif->closed_by_vif = false, u.gif->changed = u.at;
        }
        if (v & 2)
            u.stat |= VFS; // stop at once
        if (v & 4)
            u.stat |= VSS; // stop behind this order
        if (v & 8)
            u.stat &= ~(uint32_t)(VSS | VFS | VIS | INT | ER1 | 1 << 12); // and go on
        break;
    case 0x020: u.err = v & 7; break;
    case 0x030: u.mark = v & 0xFFFF, u.stat &= ~(uint32_t)MRK; break;
    case 0x100: case 0x110: case 0x120: case 0x130: u.row[offset >> 4 & 3] = v; break;
    case 0x140: case 0x150: case 0x160: case 0x170: u.col[offset >> 4 & 3] = v; break;
    default: break;
    }
}
} // namespace vif
