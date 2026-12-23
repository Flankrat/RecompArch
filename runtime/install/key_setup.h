// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What the hub's key-file screens show (the first start's setup page, Settings > Key files, a console's
// own page): which key files this program's consoles need, whether each is in place, and finding them in a
// folder the player picks, by what the files hold, not by their names. No key's bytes ever leave
// player_key.h's functions: these only say "has" or "missing" and which key a file is.
#include "player_key.h"

#include <cstdint>
#include <filesystem>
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

// A folder's files that are one of these keys: each found key's bytes go to found (same order as keys;
// empty: not found), to be saved by the caller (WiiKey_Save / PlayerKey_Save) and then wiped. Looks into
// subfolders down to 3 levels, at most 5,000 files, only files of 64 KB or less; never follows links.
// Returns how many of the keys were found.
struct KeySetupScanLimits
{
    int depth = 3;
    int files = 5000;
    uintmax_t size = 64 * 1024;
};
int KeySetup_ScanFolder(const std::filesystem::path& folder, const std::vector<PlayerKey>& keys,
                        std::vector<KeyBytes>& found, const KeySetupScanLimits& limits = {});
// The words for a scan's result: "Found: Wii common key." / "No key files found in that folder."
std::string KeySetup_ScanText(const std::vector<PlayerKey>& keys, const std::vector<KeyBytes>& found);
