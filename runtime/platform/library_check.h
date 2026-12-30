// SPDX-License-Identifier: GPL-3.0-or-later
// Is a library file whole? Seen from its headers, without loading it (header only, as quiet_load.h).
//
// A game's library that was cut short (a build that was stopped, a full disk, a copy that ended early)
// is refused by Windows' loader. Linux' loader takes it without a word, and the program ends with a
// signal when the missing part is touched. And the hub never loads an Xbox or Xbox 360 game's library,
// so before this only the game itself found out, at its start.
//
// What it can't see: changed bytes inside a whole file; on Windows, a file of the right size whose end
// was never written; the same on macOS, whose signature the system checks when a part is touched.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

// macOS' kind of library (Mach-O, 64 bit), for Apple silicon. On every system, so that every system's test checks it
// (tools/gamedll_test). A file for several processors at once ("universal") is left to the system: ours never are.
inline std::string LibraryFile_MachOProblem(const std::filesystem::path& file)
{
    static constexpr const char* kCut = "part of the file is missing";
    std::error_code ec;
    const uint64_t size = std::filesystem::file_size(file, ec);
    if (ec) return {};
    std::ifstream f(file, std::ios::binary);
    if (!f) return {};
    if (!size) return "the file is empty";
    auto inside = [size](uint64_t at, uint64_t bytes) { return at <= size && bytes <= size - at; };
    auto read = [&](uint64_t at, void* out, size_t bytes) {
        if (!inside(at, bytes)) return false;
        f.clear();
        f.seekg((std::streamoff)at);
        return (bool)f.read((char*)out, (std::streamsize)bytes);
    };
    auto u32 = [](const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; };
    auto u64 = [](const uint8_t* p) { uint64_t v; std::memcpy(&v, p, 8); return v; };
    // The header names the processor and how many "load commands" follow. Each part of the file that is
    // loaded has one, and so has the signature, which stands last: all their bytes must lie inside
    // (<mach-o/loader.h> describes the format; the numbers here are written out)
    uint8_t h[32];
    if (!read(0, h, sizeof(h))) return kCut;
    if (u32(h) == 0xBEBAFECAu || u32(h) == 0xBFBAFECAu) return {};   // (universal)
    if (u32(h) != 0xFEEDFACFu) return "it isn't a library file";
    if (u32(h + 4) != 0x0100000Cu) return "it was made for another kind of processor";   // (ARM, 64 bit)
    uint64_t at = sizeof(h);
    for (uint32_t n = 0; n < u32(h + 16); n++)
    {
        uint8_t c[56];
        if (!read(at, c, 8)) return kCut;
        const uint32_t kind = u32(c), bytes = u32(c + 4);
        if (bytes < 8 || !inside(at, bytes)) return kCut;
        if (kind == 0x19 /* a part of the memory */ && bytes >= sizeof(c))
        {
            if (!read(at, c, sizeof(c)) || !inside(u64(c + 40), u64(c + 48))) return kCut;
        }
        else if (kind == 0x1D /* the signature */ && bytes >= 16)
        {
            if (!read(at, c, 16) || !inside(u32(c + 8), u32(c + 12))) return kCut;
        }
        at += bytes;
    }
    return {};
}

// What is wrong with it in a few words, or "" when nothing is (also when it can't be opened or isn't
// there: loading it says why). Takes no memory for what the file claims about itself.
inline std::string LibraryFile_Problem(const std::filesystem::path& file)
{
#ifdef __APPLE__
    return LibraryFile_MachOProblem(file);
#else
    static constexpr const char* kCut = "part of the file is missing";
    static constexpr const char* kNotOne = "it isn't a library file";
    static constexpr const char* kOther = "it was made for another kind of processor";
    std::error_code ec;
    const uint64_t size = std::filesystem::file_size(file, ec);
    if (ec) return {};
    std::ifstream f(file, std::ios::binary);
    if (!f) return {};
    if (!size) return "the file is empty";
    auto inside = [size](uint64_t at, uint64_t bytes) { return at <= size && bytes <= size - at; };
    auto read = [&](uint64_t at, void* out, size_t bytes) {   // false when they aren't all there
        if (!inside(at, bytes)) return false;
        f.clear();
        f.seekg((std::streamoff)at);
        return (bool)f.read((char*)out, (std::streamsize)bytes);
    };
    // (every computer the program runs on is little-endian, as both formats are here)
    auto u16 = [](const uint8_t* p) { uint16_t v; std::memcpy(&v, p, 2); return v; };
    auto u32 = [](const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; };
#ifdef _WIN32
#if defined(_M_ARM64) || defined(__aarch64__)
    constexpr uint16_t kMachine = 0xAA64;
#else
    constexpr uint16_t kMachine = 0x8664;
#endif
    // "MZ" names the place of "PE", which the section table follows; each section's bytes must lie
    // inside the file (Microsoft's "PE Format" document)
    uint8_t mz[64], pe[24];
    if (!read(0, mz, sizeof(mz))) return kCut;
    if (mz[0] != 'M' || mz[1] != 'Z') return kNotOne;
    const uint64_t at = u32(mz + 0x3C);
    if (!read(at, pe, sizeof(pe))) return kCut;
    if (std::memcmp(pe, "PE\0\0", 4) != 0) return kNotOne;
    if (u16(pe + 4) != kMachine) return kOther;
    const uint64_t table = at + 24 + u16(pe + 20);
    for (uint32_t n = 0; n < u16(pe + 6); n++)
    {
        uint8_t s[40];
        if (!read(table + n * uint64_t(40), s, sizeof(s))) return kCut;
        if (const uint32_t bytes = u32(s + 16), start = u32(s + 20); bytes && start && !inside(start, bytes)) return kCut;
    }
#else
#if defined(__aarch64__)
    constexpr uint16_t kMachine = 183;
#else
    constexpr uint16_t kMachine = 62;
#endif
    // Every part the program headers load must lie inside the file, and so must the section table
    // (the "ELF-64 Object File Format" document). Linkers put that table last, so its last entry also
    // tells whether the end was written: after a power cut a file can have its size and end in zeros.
    auto u64 = [](const uint8_t* p) { uint64_t v; std::memcpy(&v, p, 8); return v; };
    uint8_t h[64];
    if (!read(0, h, sizeof(h))) return kCut;
    if (std::memcmp(h, "\x7f" "ELF", 4) != 0) return kNotOne;
    if (h[4] != 2 || h[5] != 1 || u16(h + 18) != kMachine) return kOther;   // (not 64-bit little-endian: another's too)
    const uint64_t parts = u64(h + 32), sections = u64(h + 40);
    const uint32_t partSize = u16(h + 54), partCount = u16(h + 56), sectionSize = u16(h + 58), sectionCount = u16(h + 60);
    if (partSize < 56 || !partCount) return kNotOne;
    for (uint32_t n = 0; n < partCount; n++)
    {
        uint8_t p[56];
        if (!read(parts + n * (uint64_t)partSize, p, sizeof(p))) return kCut;
        if (const uint64_t bytes = u64(p + 32); u32(p) == 1 /* PT_LOAD */ && bytes && !inside(u64(p + 8), bytes)) return kCut;
    }
    if (uint8_t last[64]; sections && sectionCount > 1 && sectionSize >= sizeof(last))
    {
        if (!read(sections + (uint64_t)sectionSize * (sectionCount - 1), last, sizeof(last))) return kCut;
        if (std::all_of(last, last + sizeof(last), [](uint8_t b) { return b == 0; })) return "the end of the file was never written";
    }
#endif
    return {};
#endif
}
