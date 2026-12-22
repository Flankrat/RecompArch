// SPDX-License-Identifier: GPL-3.0-or-later
// melonDS looks a game's save memory up in a table of its own (ROMList.cpp). Where that table's
// entries come from isn't written down there, so it is left out; this empty one takes its place, and
// a game that isn't in it gets melonDS's usual guess, 8 KB of EEPROM. Finding the right kind by
// watching the game's own commands is a later stage.
#include "ROMList.h"

namespace melonDS
{
// (one entry that no game code equals: the lookup reads the first before it counts)
const ROMListEntry ROMList[] = { { 0xFFFFFFFF, 0, 0 } };
const size_t ROMListEntryCount = 1;
}
