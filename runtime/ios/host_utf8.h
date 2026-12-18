// SPDX-License-Identifier: GPL-2.0-or-later
// A host path or file name as UTF-8 text, by a conversion that can't throw, for log lines and
// for names handed to the game. (path::string() goes through the Windows code page and throws
// for a name it can't hold, and u8string() may throw for a name with a lone UTF-16 surrogate.)
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace IOS::HLE
{
// The whole path as UTF-8. On Windows the UTF-16 text is encoded by hand, a lone surrogate
// becoming U+FFFD; elsewhere the path's bytes are taken as they are.
inline std::string PathUtf8(const std::filesystem::path& p)
{
    const auto& name = p.native();
#ifdef _WIN32
    std::string out;
    out.reserve(name.size());
    for (size_t i = 0; i < name.size(); i++)
    {
        uint32_t c = (uint16_t)name[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < name.size() && (uint16_t)name[i + 1] >= 0xDC00 &&
            (uint16_t)name[i + 1] <= 0xDFFF)
        {
            c = 0x10000 + ((c - 0xD800) << 10) + ((uint16_t)name[i + 1] - 0xDC00);   // a surrogate pair
            i++;
        }
        else if (c >= 0xD800 && c <= 0xDFFF)
        {
            c = 0xFFFD;   // a lone surrogate
        }
        if (c < 0x80)
        {
            out += (char)c;
        }
        else if (c < 0x800)
        {
            out += (char)(0xC0 | (c >> 6));
            out += (char)(0x80 | (c & 0x3F));
        }
        else if (c < 0x10000)
        {
            out += (char)(0xE0 | (c >> 12));
            out += (char)(0x80 | ((c >> 6) & 0x3F));
            out += (char)(0x80 | (c & 0x3F));
        }
        else
        {
            out += (char)(0xF0 | (c >> 18));
            out += (char)(0x80 | ((c >> 12) & 0x3F));
            out += (char)(0x80 | ((c >> 6) & 0x3F));
            out += (char)(0x80 | (c & 0x3F));
        }
    }
    return out;
#else
    return std::string(name);
#endif
}

// The last component of the path (its file name) as UTF-8.
inline std::string FileNameUtf8(const std::filesystem::path& p)
{
    return PathUtf8(p.filename());
}
}  // namespace IOS::HLE
