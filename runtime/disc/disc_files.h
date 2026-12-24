// SPDX-License-Identifier: GPL-3.0-or-later
// The files on a disc (ISO 9660), as far as an installer needs them: find one by its path and read it. Header only and without
// any console's rules, on top of the sectors that disc_image.h gives. A disc is untrusted: whatever is damaged ends in false.
//
//   DiscFile f;
//   std::vector<uint8_t> text;
//   if (DiscFiles_Find(disc, "SYSTEM.CNF", f) && DiscFiles_Read(disc, f, text, 4096)) ...
//
// The layout is ECMA-119's. Upper and lower case count as the same; a version (";1") and a dot at a name's end are left out.
#pragma once

#include "disc_image.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

struct DiscFile
{
    std::string name;       // "SYSTEM.CNF"
    uint64_t sector = 0;
    uint32_t size = 0;
    bool folder = false;
    bool whole = true;      // false: in several pieces, or woven into other files (DiscFiles_Read can't read it)
};

struct DiscVolume
{
    std::string system, name;   // "PLAYSTATION", "MY_GAME": without the spaces behind them
    uint32_t sectors = 0;       // how large the file system says it is
    DiscFile root;
};

inline uint32_t DiscFiles_Le32(const uint8_t* p) { return p[0] | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

// What stands in a header's field: anything that can't be shown becomes a space, those at the ends go and several become one
inline std::string DiscFiles_Text(const uint8_t* p, size_t size)
{
    std::string out;
    for (size_t i = 0; i < size; i++)
    {
        const char c = p[i] > 0x20 && p[i] < 0x7F ? char(p[i]) : ' ';
        if (c != ' ' || (!out.empty() && out.back() != ' ')) out += c;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

// The file system's start. `first`: the first sector of its area (a GD-ROM's games: 45000, or the last session's first track)
inline bool DiscFiles_Volume(DiscSource& disc, DiscVolume& out, uint64_t first = 0)
{
    uint8_t s[2048];
    if (!disc.read_data(first + 16, 1, s) || s[0] != 1 || std::memcmp(s + 1, "CD001", 5) != 0) return false;
    out.system = DiscFiles_Text(s + 8, 32);
    out.name = DiscFiles_Text(s + 40, 32);
    out.sectors = DiscFiles_Le32(s + 80);
    out.root = {};
    out.root.sector = uint64_t(DiscFiles_Le32(s + 158)) + s[157];
    out.root.size = DiscFiles_Le32(s + 166);
    out.root.folder = true;
    return true;
}

// What is in a folder, in the disc's order (without itself and the one above it). false: the list is damaged or can't be read
inline bool DiscFiles_List(DiscSource& disc, const DiscFile& folder, std::vector<DiscFile>& out)
{
    out.clear();
    uint8_t s[2048];
    const uint32_t sectors = std::min<uint32_t>((folder.size + 2047u) / 2048u, 4096);   // (more than any disc's folder has: damage)
    for (uint32_t n = 0; n < sectors; n++)
    {
        if (!disc.read_data(folder.sector + n, 1, s)) return false;
        for (size_t at = 0; at + 33 < 2048 && s[at];)
        {
            const uint8_t* r = s + at;
            const size_t length = r[0], name = r[32];
            if (length < 34 || at + length > 2048 || 33 + name > length) return false;
            at += length;
            if (name == 1 && r[33] < 2) continue;
            DiscFile f;
            f.name.assign(reinterpret_cast<const char*>(r + 33), name);
            f.name.resize(std::min(f.name.size(), f.name.find(';')));
            if (!f.name.empty() && f.name.back() == '.') f.name.pop_back();
            for (char& c : f.name)
                if (c < 0x20 || c > 0x7E) c = '?';
            f.sector = uint64_t(DiscFiles_Le32(r + 2)) + r[1];
            f.size = DiscFiles_Le32(r + 10);
            f.folder = (r[25] & 2) != 0;
            f.whole = !(r[25] & 0x80) && !r[26] && !r[27];
            out.push_back(std::move(f));
        }
    }
    return true;
}

// The file or folder with this path from the root on ("PSP_GAME/SYSDIR/EBOOT.BIN"; \ is the same as /)
inline bool DiscFiles_Find(DiscSource& disc, const std::string& path, DiscFile& out, uint64_t first = 0)
{
    const auto upper = [](std::string s) {
        for (char& c : s)
            if (c >= 'a' && c <= 'z') c = char(c - 'a' + 'A');
        return s;
    };
    DiscVolume volume;
    if (!DiscFiles_Volume(disc, volume, first)) return false;
    DiscFile here = volume.root;
    std::vector<DiscFile> list;
    for (size_t at = 0; at < path.size();)
    {
        const size_t end = std::min(path.find_first_of("/\\", at), path.size());
        std::string part = upper(path.substr(at, end - at));
        at = end + 1;
        part.resize(std::min(part.size(), part.find(';')));
        if (!part.empty() && part.back() == '.') part.pop_back();
        if (part.empty()) continue;
        if (!here.folder || !DiscFiles_List(disc, here, list)) return false;
        const auto it = std::find_if(list.begin(), list.end(), [&](const DiscFile& f) { return upper(f.name) == part; });
        if (it == list.end()) return false;
        here = *it;
    }
    out = here;
    return true;
}

// A file's bytes. false: larger than `largest`, stored in pieces, or not all of it can be read
inline bool DiscFiles_Read(DiscSource& disc, const DiscFile& file, std::vector<uint8_t>& out, uint32_t largest = 64u << 20)
{
    out.clear();
    if (file.folder || !file.whole || file.size > largest) return false;
    const uint32_t sectors = file.size / 2048 + (file.size % 2048 != 0);
    // (a damaged list can promise more than the disc holds: asked before the memory is taken)
    if (file.sector + sectors > disc.sectors()) return false;
    out.resize(size_t(sectors) * 2048);
    for (uint32_t n = 0; n < sectors;)
    {
        const uint32_t some = std::min<uint32_t>(sectors - n, 64);
        if (!disc.read_data(file.sector + n, some, out.data() + size_t(n) * 2048)) return out.clear(), false;
        n += some;
    }
    out.resize(file.size);
    return true;
}
