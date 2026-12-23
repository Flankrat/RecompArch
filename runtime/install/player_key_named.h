// SPDX-License-Identifier: GPL-3.0-or-later
// A key file with several named values and no stored hash (PLAYER-KEYS.md, owner Dec 23: "the game is the check").
// Text, one line "<name> = <hex digits>" per value, any order; blank lines and lines starting with # or ; are ignored.
// The console's module decides which names it needs and checks the values by what they open.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

using NamedKeys = std::map<std::string, std::vector<uint8_t>>;

// Reads the text. False with a sentence for the player (never holding a value): a line that isn't "name = hex",
// an odd number of hex digits, or one name twice with different digits.
bool PlayerKey_ParseNamed(const std::string& text, NamedKeys& out, std::string& error);
// The value must have this many bytes: false with "The value <name> has 30 hex digits; it needs 32."
bool PlayerKey_CheckNamedSize(const NamedKeys& keys, const std::string& name, size_t bytes, std::string& error);
// Overwrites every value in memory, then empties the map
void PlayerKey_WipeNamed(NamedKeys& keys);
