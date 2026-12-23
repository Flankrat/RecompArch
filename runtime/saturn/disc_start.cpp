// SPDX-License-Identifier: GPL-3.0-or-later
// What has to be known to start a Saturn disc: its header and its first program (disc.h, ReadDiscStart).
//
// A Saturn disc begins with a header: which console and regions it is for, its product number and title, the stacks and
// the address of its first program. That program is the first file in the root directory (ISO 9660), whatever its name.
// Only the header's fields are used. The sectors behind it also hold small programs, which the console's own BIOS checks and
// runs: they are never read here. The console's own test for an original disc isn't made (decided by the project's owner,
// Dec 23 2026); nothing stands in for it either, the program is simply started by our own BIOS replacement.
//
// The header's layout is as in Ymir (libs/ymir-core/include/ymir/media/saturn_header.hpp, commit e12c8689), the way to the
// first program and the default stacks as in Kronos (YabauseQuickLoadGame, commit e21fe2f9). Facts only, no code.
// tools/saturn_ip.py does the same for the build tools.
#include "disc.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace saturn {
namespace {

uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
uint32_t Le32(const uint8_t* p) { return uint32_t(p[3]) << 24 | p[2] << 16 | p[1] << 8 | p[0]; }

// A header field: anything that can't be shown becomes a space, spaces at the ends go and several become one
std::string Text(const uint8_t* p, size_t size)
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

// Inside one of the two work RAMs (1 MB each)? Their addresses with and without the cache.
bool InWorkRam(uint32_t address, uint64_t size)
{
    if (address >> 29 > 1) return false;
    const uint64_t a = address & 0x1FFFFFFF;
    return (a >= 0x06000000 && a + size <= 0x06100000) || (a >= 0x00200000 && a + size <= 0x00300000);
}

struct FirstFile { std::string name; uint32_t sector = 0, size = 0; };

// The first file (not a folder) of the root directory. False: `error`.
bool FindFirstFile(DiscImage& disc, FirstFile& out, std::string& error)
{
    uint8_t s[2048];
    if (!disc.read_data(16, s) || s[0] != 1 || std::memcmp(s + 1, "CD001", 5))
    {
        error = "this disc has no file system that can be read";
        return false;
    }
    const uint8_t* root = s + 156;
    uint32_t sector = Le32(root + 2) + root[1];
    const uint32_t sectors = std::min<uint32_t>((Le32(root + 10) + 2047) / 2048, 64); // (it is the first one; a longer list is damage)
    for (uint32_t n = 0; n < sectors; n++, sector++)
    {
        if (!disc.read_data(sector, s)) { error = "this disc's list of files can't be read"; return false; }
        for (size_t at = 0; at + 33 < 2048 && s[at];)
        {
            const uint8_t* r = s + at;
            const size_t length = r[0], name = r[32];
            if (length < 34 || at + length > 2048 || 33 + name > length) { error = "this disc's list of files is damaged"; return false; }
            at += length;
            if (r[25] & 2) continue; // a folder; the first two are the root itself
            out.name.assign(reinterpret_cast<const char*>(r + 33), name);
            for (char& c : out.name) if (c < 0x20 || c > 0x7E) c = '?';
            out.sector = Le32(r + 2) + r[1];
            out.size = Le32(r + 10);
            if ((r[25] & 0x80) || r[26]) // in several pieces, or woven into other files
            {
                error = "this disc's first program (" + out.name + ") is stored in a way RecompArch can't read yet";
                return false;
            }
            return true;
        }
    }
    error = "this disc has no program to start: its root directory holds no file";
    return false;
}

} // namespace

bool ReadDiscStart(DiscImage& disc, DiscStart& out, std::string& error)
{
    out = {};
    error.clear();
    uint8_t header[2048];
    if (!disc.read_data(0, header)) { error = "this disc's first sector can't be read (is it a music CD?)"; return false; }
    if (std::memcmp(header, "SEGA SEGASATURN", 15)) { error = "this is not a Saturn disc"; return false; }
    out.maker = Text(header + 0x10, 16);
    out.product = Text(header + 0x20, 10);
    out.version = Text(header + 0x2A, 6);
    std::memcpy(out.id, header + 0x20, 16);
    for (const char c : Text(header + 0x40, 10))
        if (std::strchr("JTUBKAEL", c) && out.areas.find(c) == std::string::npos) out.areas += c;
    out.title = Text(header + 0x60, 0x70);
    // "CD-1/2": disc 1 of 2. Some discs write other things here; then it is the only disc.
    unsigned number, count;
    const std::string numbers = Text(header + 0x38, 8);
    if (std::sscanf(numbers.c_str(), "CD-%2u/%2u", &number, &count) == 2 && number && number <= count) { out.number = int(number); out.count = int(count); }
    const auto stack = [](uint32_t address, uint32_t otherwise) { return address && InWorkRam(address - 4, 4) ? address & ~3u : otherwise; };
    out.master_stack = stack(Be32(header + 0xE8), 0x06002000);
    out.slave_stack = stack(Be32(header + 0xEC), 0x06001000);
    const uint32_t address = Be32(header + 0xF0);

    FirstFile file;
    if (!FindFirstFile(disc, file, error)) return false;
    out.file = file.name;
    if (!file.size) { error = "this disc's first program (" + file.name + ") is empty"; return false; }
    if (!InWorkRam(address, file.size) || (address & 1))
    {
        char text[160];
        std::snprintf(text, sizeof text, "%u bytes, doesn't fit where the disc wants it (0x%08X)", file.size, address);
        error = "this disc's first program, " + file.name + ", " + text;
        return false;
    }
    std::vector<uint8_t> data((size_t(file.size) + 2047) / 2048 * 2048);
    for (uint32_t n = 0; n < data.size() / 2048; n++)
        if (!disc.read_data(file.sector + n, data.data() + size_t(n) * 2048))
        {
            error = "this disc's first program (" + file.name + ") can't be read: the image is damaged or cut off";
            return false;
        }
    data.resize(file.size);
    // The header's text where the console leaves it: some programs look there for the disc they were started from
    out.program.parts.push_back({ 0x06002000, std::vector<uint8_t>(header, header + 0x100) });
    out.program.parts.push_back({ address & 0x1FFFFFFF, std::move(data) });
    out.program.entry = address & 0x1FFFFFFF;
    out.program.from_disc = true;
    return true;
}

char PreferredArea(const std::string& areas)
{
    for (const char c : { 'U', 'J', 'K', 'E', 'B', 'T', 'L', 'A' }) // (Mednafen's order, ss.cpp region_strings, for the first five)
        if (areas.find(c) != std::string::npos) return c;
    return 0;
}

} // namespace saturn
