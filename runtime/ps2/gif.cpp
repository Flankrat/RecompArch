// Copyright 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Modified for RecompArch: see gif.h.
#include "gif.h"

#include <algorithm>
#include <cstring>

namespace gif
{
namespace
{
constexpr size_t MEMORY = 0x4000, ROOM = 1u << 20;
bool InPicture(const gs::Path& p) { return p.inside && (p.tag >> 59 & 1); }

size_t Take(Unit& u, uint32_t way, const uint8_t* data, size_t size)
{
    size_t used = 0;
    if (u.way != way)
        u.interrupted = u.way == 3, u.way = way;
    while (used < size && u.way == way)
    {
        const size_t n = gs::Packet(*u.chip, way - 1, data + used, size - used);
        const gs::Path& p = u.chip->path[way - 1];
        used += n;
        if (n && !p.inside && (p.tag >> 15 & 1)) // the packet is over
        {
            u.way = u.interrupted ? 3 : 0;
            u.interrupted = false;
            u.changed = u.now;
        }
        if (!n)
            break;
    }
    return used;
}
void SendKicked(Unit& u)
{
    size_t at = 0;
    while (at < u.kicked.size() && MayGo(u, 1))
        at += Take(u, 1, &u.kicked[at], u.kicked.size() - at);
    u.kicked.erase(u.kicked.begin(), u.kicked.begin() + (ptrdiff_t)at);
}
} // namespace

void Reset(Unit& u, gs::Machine* chip)
{
    u = {};
    u.chip = chip;
    for (gs::Path& p : chip->path)
        p = {};
}
bool MayGo(const Unit& u, uint32_t way, bool whole)
{
    if (u.stopped || u.chip->halted)
        return false;
    if (u.way == way)
        return true;
    if (u.way) // somebody else's packet is open
        return u.way == 3 && u.takes_turns && !whole && InPicture(u.chip->path[2]);
    return way == 1 || (u.kicked.empty() && !(way == 3 && (u.closed_by_mode || u.closed_by_vif)));
}
size_t Send(Unit& u, uint32_t way, const uint8_t* data, size_t size, bool whole)
{
    size_t used = 0;
    size &= ~size_t(15);
    while (used < size)
    {
        SendKicked(u);
        if (!MayGo(u, way, whole))
            break;
        used += Take(u, way, data + used, size - used);
    }
    SendKicked(u);
    return used;
}
void Kick(Unit& u, const uint8_t* memory, uint32_t address)
{
    // How long is it? Every tag says how much follows it, and whether it is the last.
    size_t size = 0;
    for (bool last = false; !last;)
    {
        uint64_t tag;
        std::memcpy(&tag, memory + ((address + size) & (MEMORY - 16)), 8);
        const uint32_t rows = (uint32_t)tag & 0x7FFF, kind = (uint32_t)(tag >> 58 & 3), fields = (uint32_t)(tag >> 60) ? (uint32_t)(tag >> 60) : 16;
        size += 16 + 16 * (size_t)(kind == 0 ? rows * fields : kind == 1 ? (rows * fields + 1) / 2 : rows);
        last = tag >> 15 & 1;
        if (size > MEMORY || (last && u.kicked.size() + size > ROOM))
        {
            u.lost++;
            return;
        }
    }
    const size_t before = u.kicked.size(), at = address & (MEMORY - 16), first = std::min(size, MEMORY - at);
    u.kicked.resize(before + size);
    std::memcpy(&u.kicked[before], memory + at, first);
    std::memcpy(u.kicked.data() + before + first, memory, size - first);
    SendKicked(u);
}
void GoOn(Unit& u, int64_t now)
{
    u.now = u.changed = now;
    SendKicked(u);
}
bool Busy(const Unit& u, bool way3_too) { return !u.kicked.empty() || u.interrupted || u.way == 1 || u.way == 2 || (way3_too && u.way == 3); }
} // namespace gif
