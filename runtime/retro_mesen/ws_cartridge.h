// SPDX-License-Identifier: GPL-3.0-or-later
// ws_cartridge.h: what tells a WonderSwan cartridge from other files. For the hub's list of games (ws_console.h) and the family.
//
// The file has no mark at its beginning. What every cartridge has: whole banks of 64 KB, and in its last 16 bytes, where the
// processor starts, a far jump (EA, offset, segment) and then the header (WSdev wiki, "ROM header"). The jump leads into the
// cartridge: segments below 1000h are the console's own memory, which holds nothing yet.
#pragma once

#include <cstddef>
#include <cstdint>

inline bool WsCartridge(const uint8_t* rom, size_t size)
{
    if (!rom || size < 0x10000 || size > 0x1000000 || size % 0x10000) return false;
    const uint8_t* end = rom + size - 16;
    return end[0] == 0xEA && (((unsigned)end[4] << 8 | end[3]) + (((unsigned)end[2] << 8 | end[1]) >> 4)) >= 0x1000;
}
// Made for the WonderSwan Color alone
inline bool WsCartridgeColor(const uint8_t* rom, size_t size) { return rom[size - 9] & 1; }
