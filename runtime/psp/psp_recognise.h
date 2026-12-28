// SPDX-License-Identifier: GPL-3.0-or-later
// Which files are PSP programs that can be played: a package (EBOOT.PBP) with a plain program in it, or the plain program
// itself (PRX, ELF). Only standard headers: the installer uses this without the console.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace psp_recognise
{
inline uint32_t Word(const uint8_t* p, size_t size, size_t at)
{
    return at <= size && size - at >= 4 ? (uint32_t)p[at] | (uint32_t)p[at + 1] << 8 | (uint32_t)p[at + 2] << 16 | (uint32_t)p[at + 3] << 24 : 0;
}
// A little-endian 32-bit MIPS program for the PSP's processor: a relocatable module (type FFA0), or marked as made for the
// Allegrex. (The PlayStation 2's are marked as made for the 5900.)
inline bool Program(const uint8_t* p, size_t size)
{
    if (size < 52 || std::memcmp(p, "\x7F" "ELF\1\1", 6) || p[18] != 8 || p[19]) return false;
    const uint32_t type = Word(p, size, 16) & 0xFFFF, flags = Word(p, size, 36);
    return type == 0xFFA0 || (type == 2 && (flags & 0x00FF0000) == 0x00A20000);
}
// The first bytes: enough for a program, or for a package's mark
inline bool Start(const uint8_t* first, size_t size) { return Program(first, size) || (size >= 40 && !std::memcmp(first, "\0PBP", 4)); }

// A text of a title block (PARAM.SFO), "" when it isn't there
inline std::string Title(const uint8_t* p, size_t size)
{
    if (size < 20 || std::memcmp(p, "\0PSF", 4)) return {};
    const size_t keys = Word(p, size, 8), values = Word(p, size, 12), count = Word(p, size, 16);
    for (size_t i = 0; i < count && i < 256 && 36 + 16 * i <= size; i++)
    {
        const size_t key = keys + (Word(p, size, 20 + 16 * i) & 0xFFFF), used = Word(p, size, 24 + 16 * i), at = values + Word(p, size, 32 + 16 * i);
        if (key > size || size - key < 6 || std::memcmp(p + key, "TITLE", 6) || at > size || used > size - at) continue;
        const void* end = std::memchr(p + at, 0, used);
        return std::string((const char*)p + at, end ? (size_t)((const uint8_t*)end - (p + at)) : used);
    }
    return {};
}
// The whole file
inline bool Game(const uint8_t* p, size_t size, std::string& title)
{
    title.clear();
    if (Program(p, size)) return true;
    if (size < 40 || std::memcmp(p, "\0PBP", 4)) return false;
    const size_t info = Word(p, size, 8), after = Word(p, size, 12), program = Word(p, size, 32), end = Word(p, size, 36);
    if (info > after || after > size || program > end || end > size || !Program(p + program, end - program)) return false;
    title = Title(p + info, after - info);
    return true;
}
}   // namespace psp_recognise
