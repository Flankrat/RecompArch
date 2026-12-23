// SPDX-License-Identifier: GPL-3.0-or-later
// UTF-8 text from outside: is it UTF-8, and what to do when it isn't.
#pragma once

#include <cstdint>
#include <string>

// Whether the bytes are well-formed UTF-8 (no overlong forms, no surrogates, at most U+10FFFF)
inline bool Utf8_IsValid(const std::string& s)
{
    size_t i = 0;
    while (i < s.size())
    {
        const unsigned char c = (unsigned char)s[i];
        if (c < 0x80)
        {
            i++;
            continue;
        }
        size_t n;
        uint32_t cp;
        if ((c & 0xE0) == 0xC0) n = 1, cp = c & 0x1F;
        else if ((c & 0xF0) == 0xE0) n = 2, cp = c & 0x0F;
        else if ((c & 0xF8) == 0xF0) n = 3, cp = c & 0x07;
        else return false;
        if (i + n >= s.size()) return false;   // (cut off)
        for (size_t k = 1; k <= n; k++)
        {
            const unsigned char d = (unsigned char)s[i + k];
            if ((d & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (d & 0x3F);
        }
        static const uint32_t kMin[4] = {0, 0x80, 0x800, 0x10000};
        if (cp < kMin[n] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += n + 1;
    }
    return true;
}

// Text from a file somebody else made, as UTF-8: as it is when it is UTF-8 already, else each byte read as
// a Windows-1252 character (Western European; every byte has one, so this can't fail).
// Windows turns text into a path through a strict conversion: std::filesystem::path throws
// std::system_error for bytes that aren't UTF-8, in every program and whatever the code page. So a
// name out of a disc image, an archive or a list has to come through here before PathFromUtf8.
// Not for paths on Linux and Android, where names are bytes and any change names another file
// (PathFromForeign, utf8_path.h, does it on Windows and macOS only: a Mac's disk refuses such names).
// Check a name (install/file_names.h) after this, not before: "com\xB9" becomes the device name COM1
// with a superscript digit.
inline std::string Utf8_FromForeign(const std::string& s)
{
    if (Utf8_IsValid(s)) return s;
    // 0x80 to 0x9F; the five bytes without a character keep their number, as in Windows' own table
    static const uint16_t k80[32] = {
        0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
        0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178 };
    std::string out;
    out.reserve(s.size() + s.size() / 2);
    for (const char ch : s)
    {
        const uint8_t b = (uint8_t)ch;
        const uint32_t c = b >= 0x80 && b < 0xA0 ? k80[b - 0x80] : b;
        if (c < 0x80) out += (char)c;
        else if (c < 0x800)
        {
            out += (char)(0xC0 | (c >> 6));
            out += (char)(0x80 | (c & 0x3F));
        }
        else
        {
            out += (char)(0xE0 | (c >> 12));
            out += (char)(0x80 | ((c >> 6) & 0x3F));
            out += (char)(0x80 | (c & 0x3F));
        }
    }
    return out;
}
