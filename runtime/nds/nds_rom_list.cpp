// SPDX-License-Identifier: GPL-3.0-or-later
// melonDS looks a game's save memory up in a table of its own (ROMList.cpp). Where that table's
// entries come from isn't written down there, so it is left out; this empty one takes its place, and
// for a game that isn't in it the save the player already has tells the kind by its size: it is never
// cut or stretched. Without one it is melonDS's usual guess, 8 KB of EEPROM. Finding the right kind by
// watching the game's own commands is a later stage.
#include "ROMList.h"

#include <iterator>

namespace melonDS
{
// (one entry that no game code equals: the lookup reads the first before it counts)
const ROMListEntry ROMList[] = { { 0xFFFFFFFF, 0, 0 } };
const size_t ROMListEntryCount = 1;

u32 NdsSaveKind(u32 bytes)
{
    // The sizes CartRetail.cpp knows, EEPROM up to 128 KB and flash above. Any other size never
    // gets here (nds_console.cpp refuses it)
    constexpr u32 kSizes[] = { 0, 512, 8 << 10, 64 << 10, 128 << 10, 256 << 10, 512 << 10, 1024 << 10 };
    for (u32 kind = 1; kind < std::size(kSizes); kind++)
        if (bytes == kSizes[kind]) return kind;
    return 2;
}
}
