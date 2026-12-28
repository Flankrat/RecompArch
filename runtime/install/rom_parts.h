// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What rom_games.cpp and rom_sets.cpp share: a CRC-32 made one piece after another, and reading a file in pieces.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

// A file's CRC-32, one piece after another
struct RomCrc32
{
    uint32_t value = ~0u;
    void Add(const uint8_t* data, size_t size)
    {
        // (eight bytes a step: table[k][b] is what byte b does k bytes further on. One byte a step takes ten seconds for 4 GB)
        static const auto table = [] {
            std::array<std::array<uint32_t, 256>, 8> t{};
            for (uint32_t i = 0; i < 256; i++)
            {
                uint32_t v = i;
                for (int bit = 0; bit < 8; bit++) v = v & 1 ? 0xEDB88320u ^ v >> 1 : v >> 1;
                t[0][i] = v;
            }
            for (int k = 1; k < 8; k++)
                for (uint32_t i = 0; i < 256; i++) t[k][i] = t[0][t[k - 1][i] & 0xFF] ^ t[k - 1][i] >> 8;
            return t;
        }();
        uint32_t crc = value;
        for (; size >= 8; size -= 8, data += 8)
        {
            const uint32_t v = crc ^ (data[0] | (uint32_t)data[1] << 8 | (uint32_t)data[2] << 16 | (uint32_t)data[3] << 24);
            crc = table[7][v & 0xFF] ^ table[6][v >> 8 & 0xFF] ^ table[5][v >> 16 & 0xFF] ^ table[4][v >> 24] ^
                  table[3][data[4]] ^ table[2][data[5]] ^ table[1][data[6]] ^ table[0][data[7]];
        }
        for (size_t i = 0; i < size; i++) crc = table[0][(crc ^ data[i]) & 0xFF] ^ crc >> 8;
        value = crc;
    }
    void Add(const std::string& text) { Add((const uint8_t*)text.data(), text.size()); }
    std::string Text() const { return std::format("{:08X}", ~value); }
};

// Reads a file from where f stands to `size` more bytes, a piece at a time; false: it can't be read that far, or `piece` said stop
inline bool RomReadPieces(std::ifstream& f, uint64_t size, const std::function<bool(const uint8_t*, size_t)>& piece)
{
    std::vector<uint8_t> buffer((size_t)std::min<uint64_t>(size, 1u << 20));
    for (uint64_t left = size; left;)
    {
        const size_t n = (size_t)std::min<uint64_t>(left, buffer.size());
        if (!f.read((char*)buffer.data(), (std::streamsize)n) || !piece(buffer.data(), n)) return false;
        left -= n;
    }
    return true;
}
