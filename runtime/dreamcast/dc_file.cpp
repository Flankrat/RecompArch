// SPDX-License-Identifier: GPL-3.0-or-later
// dc_file.cpp: see dc_file.h. The ELF header's fields: the System V ABI and its SuperH supplement (machine 42).
#include "dreamcast/dc_file.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

bool DcFile_Image(const std::vector<uint8_t>& file, std::vector<uint8_t>& image, std::string& why)
{
    constexpr uint64_t ROOM = 0x8D000000 - DC_PROGRAM_AT;           // to the end of main memory
    const auto no = [&](const char* text) { return why = text, false; };
    const auto half = [&](size_t at) { return uint32_t(file[at] | file[at + 1] << 8); };
    const auto word = [&](size_t at) { return half(at) | half(at + 2) << 16; };
    image.clear();
    if (file.empty()) return no("The program is empty.");
    if (file.size() < 4 || std::memcmp(file.data(), "\x7f" "ELF", 4))
    {
        if (file.size() > ROOM) return no("The file is larger than the memory a program can have.");
        return image = file, true;
    }
    if (file.size() < 52 || file[4] != 1 || file[5] != 1 || half(16) != 2 || half(18) != 42)
        return no("This ELF file is not a program for the SH-4 (little-endian).");
    const uint64_t headers = word(28), size = half(42), count = half(44);
    if (size < 32 || headers + size * count > file.size()) return no("This ELF file is damaged.");
    if ((word(24) & 0x1FFFFFFF) != (DC_PROGRAM_AT & 0x1FFFFFFF))
    {
        char text[120];
        std::snprintf(text, sizeof text, "This program starts at %08X, not at %08X as programs from a disc do.", word(24), DC_PROGRAM_AT);
        return no(text);
    }
    uint64_t all = 0;                                               // (parts that lie over each other could take for ever)
    for (uint64_t i = 0; i < count; i++)
    {
        const size_t h = size_t(headers + size * i);
        const uint64_t offset = word(h + 4), length = word(h + 16);
        if (word(h) != 1 || !length) continue;                      // not something to load
        if (offset + length > file.size()) return image.clear(), no("This ELF file is damaged.");
        const int64_t to = int64_t(word(h + 8) & 0x1FFFFFFF) - int64_t(DC_PROGRAM_AT & 0x1FFFFFFF);
        const uint64_t skip = std::min<uint64_t>(length, uint64_t(std::max<int64_t>(0, -to)));     // (the file's own headers can lie in front)
        if (skip == length) continue;
        const uint64_t first = uint64_t(to + int64_t(skip)), end = first + length - skip;
        if (end > ROOM || (all += length) > ROOM) return image.clear(), no("This program doesn't fit into the console's memory.");
        if (image.size() < end) image.resize(size_t(end));
        std::memcpy(image.data() + first, file.data() + offset + skip, size_t(length - skip));
    }
    return image.empty() ? no("There is no program in this ELF file.") : true;
}
