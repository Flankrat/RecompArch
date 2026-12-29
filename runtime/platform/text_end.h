// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A text cut to so many letters, for a window that draws every letter equally wide.
#include <cstddef>
#include <string>

// The text itself if it has at most `most` letters, else "..." and its end, `most` letters together. (Of a path, the end says the most.)
// text: UTF-8; a letter of several bytes stays whole
inline std::string Text_End(const std::string& text, size_t most)
{
    const auto begins = [](char c) { return ((unsigned char)c & 0xC0) != 0x80; };   // (a letter's first byte)
    size_t letters = 0;
    for (const char c : text) letters += begins(c);
    if (letters <= most) return text;
    const size_t keep = most > 3 ? most - 3 : 0;
    size_t at = text.size();
    for (size_t kept = 0; kept < keep;) kept += begins(text[--at]);
    return std::string(most < 3 ? most : 3, '.') + text.substr(at);
}
