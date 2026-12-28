// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What the hub's key-file screens show (the first start's setup page, Settings > Key files, a console's
// own page): which key files this program's consoles need and whether each is in place. The player adds
// each file; nothing searches for them. No key's bytes ever leave player_key.h's functions: these only
// say "has" or "missing".
#include "player_key.h"

#include <string>
#include <vector>

// One key file and the consoles that need it ("Wii", "Xbox 360"; several share one row)
struct KeySetupRow
{
    PlayerKey key;
    std::string consoles;
};
// One console as the key screens see it (from consoles.h's table)
struct KeySetupConsole
{
    const char* name;
    bool needsKey;
    PlayerKey key;
};
// The rows for these consoles: only those that need a key, one per key, in the consoles' order.
// Empty in a program without player keys (PlayerKey_Supported): then nothing about keys is shown.
std::vector<KeySetupRow> KeySetup_Rows(const std::vector<KeySetupConsole>& consoles);
// Whether any row is missing its file (the first start's setup page opens only then)
bool KeySetup_AnyMissing(const std::vector<KeySetupRow>& rows);
// The status words of a row, as the player reads them
const char* KeySetup_StatusText(bool have);   // "Has key file" / "Missing key file"
const char* KeySetup_ButtonText(bool have);   // "Replace..." / "Add key file..."
