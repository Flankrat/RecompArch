// SPDX-License-Identifier: GPL-3.0-or-later
// made_for.h: a test card of our own with a checksum that is wanted (CRC-32). The console knows six real cards by theirs; this way
// what it does for them is tested without them.
#pragma once
#include "pce_card.h"
#include <vector>

// Four bytes at `at`, which the card has to have free, are chosen so that the whole file has the checksum.
inline std::vector<uint8_t> MadeFor(std::vector<uint8_t> card, uint32_t checksum, size_t at = 0x1FF0)
{
    const auto back = [](uint32_t crc, int bits) { // the checksum's steps, backwards
        for (; bits; bits--)
            crc = crc >> 31 ? (crc ^ 0xEDB88320u) << 1 | 1 : crc << 1;
        return crc;
    };
    uint32_t behind = ~checksum;
    for (size_t i = card.size(); i > at + 4; i--)
        behind = back(behind, 8) ^ card[i - 1];
    const uint32_t patch = ~pce_crc(card.data(), at) ^ back(behind, 32);
    for (int k = 0; k < 4; k++)
        card[at + (size_t)k] = (uint8_t)(patch >> 8 * k);
    return card;
}
