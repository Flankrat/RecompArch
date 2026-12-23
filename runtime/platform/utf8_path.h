// SPDX-License-Identifier: GPL-3.0-or-later
// Converting between filesystem paths and UTF-8 text, the same way on every system.
#pragma once

#include "utf8_text.h"

#include <cstdint>
#include <filesystem>
#include <string>

// The path as UTF-8 bytes. Goes through the path's UTF-8 form, so names outside the
// system code page (Japanese folder names on Windows, ...) don't throw. (One thing still does, on
// Windows: a name with half a UTF-16 pair, which has no UTF-8 form. For messages: PathShown.)
inline std::string PathToUtf8(const std::filesystem::path& p)
{
    std::u8string u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

// The path as UTF-8 text for messages and logs: never throws. On Windows the UTF-16 text is encoded by
// hand, a lone surrogate becoming U+FFFD; elsewhere the path's bytes are taken as they are.
inline std::string PathShown(const std::filesystem::path& p)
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

// A path from UTF-8 bytes. Windows: throws for anything else (Utf8_FromForeign first, for text from outside).
inline std::filesystem::path PathFromUtf8(const std::string& s)
{
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

// A path from a name in a file somebody else made or edited (an #include, a list of folders), in any
// encoding; doesn't throw. On Windows, where a path is text, and on macOS, whose disks refuse a name that
// isn't UTF-8 (so no file there can have one), such a name is read as Western European. Elsewhere (Linux) a
// path is bytes: it goes through byte for byte, or it would name another file.
inline std::filesystem::path PathFromForeign(const std::string& s)
{
#if defined(_WIN32) || defined(__APPLE__)
    return PathFromUtf8(Utf8_FromForeign(s));
#else
    return std::filesystem::path(s);
#endif
}
