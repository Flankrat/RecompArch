// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A Bluetooth address belongs to one device and never changes, so it can tell whose log this is. In what a player may send (the
// log, a crash report) only its last part stays, which is enough to tell two Wii Remotes apart: 00:1F:32:AB:CD:5E is ..:5E.
#include <string>

inline std::string BtAddress_Shorten(const std::string& text)
{
    const auto hex = [&](size_t i) {
        const char c = i < text.size() ? text[i] : ' ';
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    };
    const auto letter = [&](size_t i) { return hex(i) || (i < text.size() && ((text[i] >= 'g' && text[i] <= 'z') || (text[i] >= 'G' && text[i] <= 'Z'))); };
    constexpr size_t kLength = 17;   // six pairs of hex digits, with ':', '-' or '_' between them (the same everywhere)
    const auto address = [&](size_t at) {
        const char sep = at + 2 < text.size() ? text[at + 2] : ' ';
        if (sep != ':' && sep != '-' && sep != '_') return false;
        for (size_t i = 0; i < kLength; i++)
            if (i % 3 == 2 ? text[at + i] != sep : !hex(at + i)) return false;
        // (part of something longer, a row of bytes: none)
        if (letter(at + kLength) || (at + kLength < text.size() && text[at + kLength] == sep && hex(at + kLength + 1) && hex(at + kLength + 2))) return false;
        return !(at && letter(at - 1)) && !(at > 2 && text[at - 1] == sep && hex(at - 2) && hex(at - 3) && !(at > 3 && letter(at - 4)));
    };
    std::string out;
    size_t from = 0;
    for (size_t at = 0; at + kLength <= text.size();)
        if (address(at))
        {
            out.append(text, from, at - from).append("..").append(text, at + kLength - 3, 3);
            from = at += kLength;
        }
        else at++;
    return from ? out.append(text, from) : text;
}
