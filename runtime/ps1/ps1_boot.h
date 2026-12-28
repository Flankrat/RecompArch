// SPDX-License-Identifier: GPL-3.0-or-later
// ps1_boot.h: what a PlayStation disc says about itself: whether it is one, the program it starts, its number, its region.
// Header only, so that the installer can use it without the console (Ps1_Disc below is the hub's row for discs).
//
// Written from the ISO 9660 format and nocash's public "PlayStation Specifications" (chapters "CDROM File Formats" and "BIOS
// Bootrom": SYSTEM.CNF, PSX.EXE); tools/ps1/boot.py finds the same in Python.
#pragma once

#include "disc/disc_image.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace ps1_boot
{
inline constexpr uint32_t kSector = 2048, kLargestFolder = 256 * kSector, kLargestProgram = 0x200000 + 0x800, kLargestText = 0x4000;
inline constexpr uint64_t kLongestCd = 99 * 4500;   // (99 minutes)

inline uint32_t Word(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
inline std::string Upper(std::string s)
{
    for (char& c : s) c = (char)std::toupper((unsigned char)c);
    return s;
}
inline std::string Trim(const std::string& s)
{
    const size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

// ---- the disc's files. Every length is checked: the image may be damaged
struct Entry { uint32_t first = 0, size = 0; bool folder = false; };

inline bool Read(DiscSource& d, const Entry& e, uint32_t largest, std::vector<uint8_t>& out)
{
    if (e.size > largest || (uint64_t)e.first + (e.size + kSector - 1) / kSector > d.sectors()) return false;
    out.assign((size_t)(e.size + kSector - 1) / kSector * kSector, 0);
    if (!out.empty() && !d.read_data(e.first, (uint32_t)(out.size() / kSector), out.data())) return false;
    out.resize(e.size);
    return true;
}
// "A/B.EXE" from the root on, in capitals or not, the version (";1") left out
inline bool Find(DiscSource& d, const std::string& path, Entry& at)
{
    uint8_t volume[kSector];
    if (!d.read_data(16, 1, volume) || volume[0] != 1 || std::memcmp(volume + 1, "CD001", 5)) return false;
    at = { Word(volume + 158), Word(volume + 166), true };
    for (size_t from = 0; from < path.size();)
    {
        const size_t to = std::min(path.find('/', from), path.size());
        const std::string part = Upper(path.substr(from, to - from));
        from = to + 1;
        std::vector<uint8_t> folder;
        if (!at.folder || !Read(d, at, kLargestFolder, folder)) return false;
        bool found = false;
        for (size_t pos = 0; !found && pos < folder.size();)
        {
            const uint8_t* r = folder.data() + pos;
            const size_t left = std::min(folder.size() - pos, (size_t)(kSector - pos % kSector));   // (a record never goes over a sector's end)
            if (!r[0]) { pos += left; continue; }
            if (r[0] < 34 || r[0] > left || 33u + r[32] > r[0]) return false;
            std::string name = Upper(std::string((const char*)r + 33, r[32]));
            if (name == part || name.substr(0, name.find(';')) == part) found = true, at = { Word(r + 2), Word(r + 10), (r[25] & 2) != 0 };
            pos += r[0];
        }
        if (!found) return false;
    }
    return true;
}

// ---- what the disc starts
struct Boot { std::string program; uint32_t stack = 0; bool newer = false, listed = false; };   // newer: a PlayStation 2 disc; listed: it has a SYSTEM.CNF

// 'cdrom:\DIR\NAME.EXE;1 more' -> "DIR/NAME.EXE"
inline std::string DiscPath(std::string v)
{
    v = v.substr(0, v.find_first_of(" \t"));
    const std::string start = Upper(v.substr(0, 7));
    if (start.rfind("CDROM:", 0) == 0) v.erase(0, 6);
    else if (start == "CDROM0:") v.erase(0, 7);
    v = v.substr(0, v.find(';'));
    std::replace(v.begin(), v.end(), '\\', '/');
    while (!v.empty() && v.front() == '/') v.erase(0, 1);
    return v;
}
inline bool ReadBoot(DiscSource& d, Boot& out)
{
    Entry e;
    if (!Find(d, "SYSTEM.CNF", e))
    {
        if (!Find(d, "PSX.EXE", e)) return false;   // (what the console starts when there is no SYSTEM.CNF)
        out.program = "PSX.EXE";
        return true;
    }
    std::vector<uint8_t> bytes;
    if (e.folder || !Read(d, e, kLargestText, bytes)) return false;
    out.listed = true;
    const std::string text(bytes.begin(), std::find(bytes.begin(), bytes.end(), 0));
    for (size_t from = 0; from < text.size();)
    {
        const size_t to = std::min(text.find('\n', from), text.size());
        const std::string line = text.substr(from, to - from);
        from = to + 1;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string name = Upper(Trim(line.substr(0, eq))), value = Trim(line.substr(eq + 1));
        if (name == "BOOT2") out.newer = true;
        else if (name == "BOOT" && out.program.empty()) out.program = DiscPath(value);
        else if (name == "STACK") out.stack = (uint32_t)std::strtoul(value.c_str(), nullptr, 16);
    }
    return true;
}
// "SLUS_012.34" -> "SLUS-01234"; "" for any other name
inline std::string IdOf(const std::string& path)
{
    std::string id, name = Upper(path.substr(path.find_last_of('/') + 1));   // (npos + 1 is 0)
    for (const char c : name) if (c != '_' && c != '-' && c != '.') id += c;
    if (id.size() != 9 || !std::all_of(id.begin(), id.begin() + 4, [](char c) { return c >= 'A' && c <= 'Z'; }) ||
        !std::all_of(id.begin() + 4, id.end(), [](char c) { return c >= '0' && c <= '9'; })) return {};
    return id.insert(4, "-");
}
// The text in sector 4 of a licensed disc names the maker's branch; the drive tells a program the letters that go with it.
// A disc without that text has none, and none are made up.
inline std::string RegionOf(DiscSource& d)
{
    uint8_t b[kSector];
    if (!d.read_data(4, 1, b)) return {};
    std::string text;
    for (size_t i = 0; i < 0x60; i++) if (b[i] > ' ' && b[i] < 0x7F) text += (char)b[i];
    text = Upper(text);
    if (text.find("LICENSED") == std::string::npos) return {};
    for (const auto& [word, letters] : { std::pair("AMER", "SCEA"), std::pair("EURO", "SCEE"), std::pair("INC.", "SCEI") })
        if (text.find(word) != std::string::npos) return letters;
    return {};
}

inline bool IsCd(const DiscSource& d) { return d.medium() != DiscMedium::GdRom && d.medium() != DiscMedium::Dvd && d.sectors() <= kLongestCd; }
inline std::string VolumeOf(DiscSource& d)
{
    uint8_t b[kSector];
    std::string name;
    if (d.read_data(16, 1, b))
        for (size_t i = 40; i < 72; i++) name += b[i] >= ' ' && b[i] < 0x7F ? (char)b[i] : ' ';
    return Trim(name);
}
// The program a disc starts, whole. "", or why there is none, for the player and without a full stop
inline std::string ReadProgram(DiscSource& d, const Boot& boot, std::vector<uint8_t>& out)
{
    Entry e;
    if (boot.program.empty()) return "this PlayStation disc doesn't say which program to start, or its image is damaged";
    if (!Find(d, boot.program, e) || e.folder) return "this PlayStation disc starts a program that isn't on it: its image may be damaged or not complete";
    if (!Read(d, e, kLargestProgram, out) || out.size() <= 0x800 || std::memcmp(out.data(), "PS-X EXE", 8))
        return "the program that this PlayStation disc starts can't be read: its image may be damaged or not complete";
    return {};
}
// "MY_GAME_DISC2" -> 2, and name "MY_GAME": some discs of a game have their number in their own name. 0: this one has not. (Nothing
// else on a disc says that it is one of several: each has a product number of its own, and the next number may be another game.)
inline int NumberIn(std::string& name)
{
    const std::string upper = Upper(name);
    for (const char* word : { "DISC", "DISK", "CD" })
    {
        const size_t at = upper.rfind(word);
        if (at == std::string::npos || !at || std::isalnum((unsigned char)upper[at - 1])) continue;   // (a word of its own, behind the title)
        const size_t digit = upper.find_first_not_of(" _-", at + std::strlen(word));
        if (digit == std::string::npos || digit + 1 != upper.size() || upper[digit] < '1' || upper[digit] > '9') continue;
        const size_t end = name.find_last_not_of(" _-", at - 1);
        if (end == std::string::npos) continue;
        name.resize(end + 1);
        return upper[digit] - '0';
    }
    return 0;
}
}   // namespace ps1_boot

// The hub's question to each console (install/rom_games.h RomConsole::disc; RomDisc: install/rom_disc.h): whether an opened image is
// one of its discs, and what the installer needs of it.
template <class RomDisc>
bool Ps1Disc(DiscSource& disc, RomDisc& out)
{
    ps1_boot::Boot boot;
    if (!ps1_boot::IsCd(disc) || !ps1_boot::ReadBoot(disc, boot) || boot.newer) return false;
    out.title = ps1_boot::VolumeOf(disc);
    if (const int number = ps1_boot::NumberIn(out.title))
        out.set = out.title, out.number = number, out.count = 0;   // (how many there are it doesn't say)
    out.numberInName = true;   // (few discs say it themselves; the file's name usually does)
    // (homebrew: the drive then answers a request for data with an error, as a console's does. Its program and its music play all the same)
    if (ps1_boot::RegionOf(disc).empty())
        out.note = "This disc has no PlayStation licence text, so the drive won't read its files for the program, just as in a real console: a game that loads more from its disc stops there.";
    out.refuse = ps1_boot::ReadProgram(disc, boot, out.program);
    if (!out.refuse.empty()) out.program.clear();
    return true;
}
