// SPDX-License-Identifier: GPL-3.0-or-later
// sfo.h: PARAM.SFO, the small table of a game's facts (title, title ID, version, parental level, what screens
// and sound it can use) that lies beside every PlayStation 3 game and in every folder of game data.
// The layout (a header, a list of entries, the keys' names, their values; little-endian) is as the PS3 Developer
// wiki's page "PARAM.SFO" describes it; written for RecompArch, no other program's code read for it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ps3
{
struct Sfo
{
    enum Format : uint16_t
    {
        kTextUnended = 0x0004, // text without a 0 at its end (used for a few system keys)
        kText = 0x0204,        // text that ends with a 0
        kNumber = 0x0404,      // a 32-bit number
    };
    struct Entry
    {
        std::string key;
        uint16_t format = kText;
        std::string text;    // kText, kTextUnended: without the final 0
        uint32_t number = 0; // kNumber
        uint32_t room = 0;   // how many bytes the value may take (for texts: with the 0)
    };
    std::vector<Entry> entries; // sorted by key, as the console keeps them

    const Entry* Find(const std::string& key) const;
    // "" when the key isn't there or isn't text
    std::string Text(const std::string& key) const;
    // false when the key isn't there or isn't a number
    bool Number(const std::string& key, uint32_t& value) const;
    // Adds or changes a text; room 0 keeps the old room or takes the text's size with its 0, rounded up to 4
    void SetText(const std::string& key, const std::string& value, uint32_t room = 0);
    void SetNumber(const std::string& key, uint32_t value);
};

constexpr size_t kSfoMostBytes = 64 * 1024; // a real one is a few hundred bytes to a few KiB
constexpr size_t kSfoMostEntries = 256;

// Reads a PARAM.SFO. false and a sentence in *why when it is damaged: every offset and length is checked
// against the file, a key must end inside its table, a text value inside its room.
bool Sfo_Read(const uint8_t* data, size_t size, Sfo& out, std::string* why = nullptr);
// Writes one the console's way: keys sorted, values padded to their room, the data table on a 4-byte boundary.
std::vector<uint8_t> Sfo_Write(const Sfo& sfo);
} // namespace ps3
