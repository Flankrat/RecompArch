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
        static const auto table = [] {
            std::array<uint32_t, 256> t{};
            for (uint32_t i = 0; i < 256; i++)
            {
                uint32_t v = i;
                for (int bit = 0; bit < 8; bit++) v = v & 1 ? 0xEDB88320u ^ v >> 1 : v >> 1;
                t[i] = v;
            }
            return t;
        }();
        uint32_t crc = value;
        for (size_t i = 0; i < size; i++) crc = table[(crc ^ data[i]) & 0xFF] ^ crc >> 8;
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
