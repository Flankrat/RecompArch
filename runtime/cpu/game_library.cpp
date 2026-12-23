// SPDX-License-Identifier: GPL-3.0-or-later
// Opening a game's library without a system message box (game_library.h).
#include "game_library.h"

#include <cstdint>
#include <cstring>
#include <format>
#include <fstream>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace fs = std::filesystem;

namespace
{
constexpr const char* kCutShort = "part of the file is missing";
constexpr const char* kNotALibrary = "it isn't a library file";

// size bytes at an offset of the file; false when they aren't all there
bool ReadAt(std::ifstream& f, uint64_t fileSize, uint64_t at, void* out, size_t size)
{
    if (at > fileSize || size > fileSize - at) return false;
    f.clear();
    f.seekg((std::streamoff)at);
    return (bool)f.read((char*)out, (std::streamsize)size);
}
bool Inside(uint64_t fileSize, uint64_t at, uint64_t size) { return at <= fileSize && size <= fileSize - at; }

template <class T>
T Get(const uint8_t* p)
{
    T v;   // (every computer the program runs on is little-endian, as both formats are here)
    std::memcpy(&v, p, sizeof(v));
    return v;
}

#ifdef _WIN32
// A DLL: the "MZ" header names the place of the "PE" one, which the section table follows; each
// section's bytes must lie inside the file (Microsoft's "PE Format" document)
std::string FileProblem(std::ifstream& f, uint64_t size)
{
    uint8_t mz[64], pe[24];
    if (!ReadAt(f, size, 0, mz, sizeof(mz))) return kCutShort;
    if (mz[0] != 'M' || mz[1] != 'Z') return kNotALibrary;
    const uint64_t at = Get<uint32_t>(mz + 0x3C);
    if (!ReadAt(f, size, at, pe, sizeof(pe))) return kCutShort;
    if (std::memcmp(pe, "PE\0\0", 4) != 0) return kNotALibrary;
    const uint32_t sections = Get<uint16_t>(pe + 6), optional = Get<uint16_t>(pe + 20);
    std::vector<uint8_t> table(sections * 40u);
    if (!ReadAt(f, size, at + 24 + optional, table.data(), table.size())) return kCutShort;
    for (uint32_t i = 0; i < sections; i++)
    {
        const uint8_t* s = &table[i * 40u];
        const uint32_t bytes = Get<uint32_t>(s + 16), start = Get<uint32_t>(s + 20);
        if (bytes && start && !Inside(size, start, bytes)) return kCutShort;
    }
    return "";
}
#else
// A 64-bit ELF library: every part its program header table loads must lie inside the file, and
// so must the section table at its end, when it has one (the "ELF-64 Object File Format" document)
std::string FileProblem(std::ifstream& f, uint64_t size)
{
    uint8_t h[64];
    if (!ReadAt(f, size, 0, h, sizeof(h))) return kCutShort;
    if (std::memcmp(h, "\x7f" "ELF", 4) != 0) return kNotALibrary;
    if (h[4] != 2 || h[5] != 1) return "";   // (not 64-bit little-endian: for the system to judge)
    const uint64_t parts = Get<uint64_t>(h + 32), sections = Get<uint64_t>(h + 40);
    const uint32_t partSize = Get<uint16_t>(h + 54), partCount = Get<uint16_t>(h + 56);
    const uint32_t sectionSize = Get<uint16_t>(h + 58), sectionCount = Get<uint16_t>(h + 60);
    if (partSize < 56 || !partCount) return kNotALibrary;
    std::vector<uint8_t> table((size_t)partSize * partCount);
    if (!ReadAt(f, size, parts, table.data(), table.size())) return kCutShort;
    for (uint32_t i = 0; i < partCount; i++)
    {
        const uint8_t* p = &table[(size_t)i * partSize];
        if (Get<uint32_t>(p) == 1 /* PT_LOAD */ && !Inside(size, Get<uint64_t>(p + 8), Get<uint64_t>(p + 32)))
            return kCutShort;
    }
    if (sections && !Inside(size, sections, (uint64_t)sectionSize * sectionCount)) return kCutShort;
    return "";
}
#endif
}   // namespace

std::string GameLibrary_FileProblem(const fs::path& file)
{
    std::error_code ec;
    const uint64_t size = fs::file_size(file, ec);
    if (ec) return "";
    std::ifstream f(file, std::ios::binary);
    if (!f) return "";
    return size ? FileProblem(f, size) : "the file is empty";
}

#ifdef _WIN32
LibraryLoadFn g_testLibraryLoad = nullptr;

namespace
{
// While it lives, this thread's loads return their errors and show no box. Only this thread's mode
// changes (SetErrorMode would change the whole process, for other threads too, and children
// inherit it), and what was already asked for stays asked for.
struct QuietLoads
{
    DWORD before = 0;
    BOOL changed;
    QuietLoads() { changed = SetThreadErrorMode(GetThreadErrorMode() | SEM_FAILCRITICALERRORS, &before); }
    ~QuietLoads() { if (changed) SetThreadErrorMode(before, nullptr); }
};
}   // namespace
#endif

LibraryOpened GameLibrary_Open(const fs::path& file, LibraryUse use)
{
    LibraryOpened r;
    r.detail = GameLibrary_FileProblem(file);
    if (!r.detail.empty())
    {
        r.problem = LibraryProblem::Damaged;
        return r;
    }
#ifdef _WIN32
    const DWORD flags = use == LibraryUse::Family ? LOAD_WITH_ALTERED_SEARCH_PATH : 0;
    DWORD error = 0;
    {
        QuietLoads quiet;
        r.handle = g_testLibraryLoad ? g_testLibraryLoad(file.c_str(), flags) : (void*)LoadLibraryExW(file.c_str(), nullptr, flags);
        if (!r.handle) error = GetLastError();   // (before the mode's own call can change it)
    }
    if (r.handle) return r;
    r.detail = std::format("Windows error {}", error);
    r.problem = error == ERROR_BAD_EXE_FORMAT || error == ERROR_BAD_FORMAT || error == ERROR_FILE_CORRUPT
                    ? LibraryProblem::Damaged
                : error == ERROR_MOD_NOT_FOUND || error == ERROR_PROC_NOT_FOUND ? LibraryProblem::NeedsFile
                                                                                : LibraryProblem::Other;
#else
    int flags = RTLD_NOW | RTLD_LOCAL;
#if defined(__linux__) && !defined(__ANDROID__)
    if (use == LibraryUse::Family) flags = RTLD_NOW | RTLD_GLOBAL;
#else
    (void)use;
#endif
    r.handle = dlopen(file.c_str(), flags);
    if (r.handle) return r;
    const char* why = dlerror();
    r.detail = why ? why : "no reason given";
    auto says = [&](const char* text) { return r.detail.find(text) != std::string::npos; };
    // (glibc: "libX.so: cannot open shared object file: No such file or directory"; Android:
    // "dlopen failed: library "libX.so" not found: needed by ...")
    r.problem = says("cannot open shared object file") || says("not found: needed by") ? LibraryProblem::NeedsFile
              : says("ELF") || says("file too short")                                 ? LibraryProblem::Damaged
                                                                                      : LibraryProblem::Other;
#endif
    return r;
}

std::string GameLibrary_Sentence(const fs::path& file, LibraryProblem problem, const std::string& detail)
{
#ifdef __ANDROID__
    const char* button = "Build again";   // (the app's button)
#else
    const char* button = "Build it again";
#endif
    const std::u8string u = file.u8string();   // (.string() can throw on Windows for some names)
    const std::string where = std::string(u.begin(), u.end()) + ": " + detail;
    if (problem == LibraryProblem::NeedsFile)
        return std::format("the game's library can't be loaded, because a file it needs is missing or doesn't fit ({}). "
                           "Choose \"{}\"; if that doesn't help, install this program again.", where, button);
    return std::format("the game's library {} ({}). Choose \"{}\" to make a new one from the installed game.",
                       problem == LibraryProblem::Damaged ? "is damaged" : "can't be loaded", where, button);
}
