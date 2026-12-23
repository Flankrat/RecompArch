// SPDX-License-Identifier: GPL-3.0-or-later
// Opening a game's library without a system message box (game_library.h).
#include "game_library.h"

#include <algorithm>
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
[[maybe_unused]] constexpr const char* kCutShort = "part of the file is missing";
[[maybe_unused]] constexpr const char* kNoEnd = "the end of the file was never written";
[[maybe_unused]] constexpr const char* kNotALibrary = "it isn't a library file";
[[maybe_unused]] constexpr const char* kOtherProcessor = "it was made for another kind of processor";

LibraryFault Damaged(const char* detail) { return { LibraryProblem::Damaged, detail }; }

// size bytes at an offset of the file; false when they aren't all there
[[maybe_unused]] bool ReadAt(std::ifstream& f, uint64_t fileSize, uint64_t at, void* out, size_t size)
{
    if (at > fileSize || size > fileSize - at) return false;
    f.clear();
    f.seekg((std::streamoff)at);
    return (bool)f.read((char*)out, (std::streamsize)size);
}
[[maybe_unused]] bool Inside(uint64_t fileSize, uint64_t at, uint64_t size) { return at <= fileSize && size <= fileSize - at; }

template <class T>
T Get(const uint8_t* p)
{
    T v;   // (every computer the program runs on is little-endian, as both formats are here)
    std::memcpy(&v, p, sizeof(v));
    return v;
}

// This program's own processor, as each format numbers it
#if defined(_M_ARM64) || defined(__aarch64__)
[[maybe_unused]] constexpr uint32_t kPeMachine = 0xAA64, kElfMachine = 183;
#else
[[maybe_unused]] constexpr uint32_t kPeMachine = 0x8664, kElfMachine = 62;
#endif

#ifdef _WIN32
// A DLL: the "MZ" header names the place of the "PE" one, which the section table follows; each
// section's bytes must lie inside the file (Microsoft's "PE Format" document)
LibraryFault FileProblem(std::ifstream& f, uint64_t size)
{
    uint8_t mz[64], pe[24];
    if (!ReadAt(f, size, 0, mz, sizeof(mz))) return Damaged(kCutShort);
    if (mz[0] != 'M' || mz[1] != 'Z') return Damaged(kNotALibrary);
    const uint64_t at = Get<uint32_t>(mz + 0x3C);
    if (!ReadAt(f, size, at, pe, sizeof(pe))) return Damaged(kCutShort);
    if (std::memcmp(pe, "PE\0\0", 4) != 0) return Damaged(kNotALibrary);
    if (Get<uint16_t>(pe + 4) != kPeMachine) return { LibraryProblem::OtherProcessor, kOtherProcessor };
    const uint32_t sections = Get<uint16_t>(pe + 6), optional = Get<uint16_t>(pe + 20);
    std::vector<uint8_t> table(sections * 40u);
    if (!ReadAt(f, size, at + 24 + optional, table.data(), table.size())) return Damaged(kCutShort);
    for (uint32_t i = 0; i < sections; i++)
    {
        const uint8_t* s = &table[i * 40u];
        const uint32_t bytes = Get<uint32_t>(s + 16), start = Get<uint32_t>(s + 20);
        if (bytes && start && !Inside(size, start, bytes)) return Damaged(kCutShort);
    }
    return {};
}
#elif defined(__APPLE__)
// A Mac library (Mach-O) is neither of the formats this file reads: nothing to say about it, the
// system judges it when it is opened
LibraryFault FileProblem(std::ifstream&, uint64_t) { return {}; }
#else
// A 64-bit ELF library: every part its program header table loads must lie inside the file, and
// so must the section table, when it has one (the "ELF-64 Object File Format" document). Linkers
// put that table at the file's very end, so its last entry also tells whether the end was written:
// a computer that lost its power can leave a file of the right size that ends in zeros, and no
// section but the first has an entry of nothing but zeros.
LibraryFault FileProblem(std::ifstream& f, uint64_t size)
{
    uint8_t h[64];
    if (!ReadAt(f, size, 0, h, sizeof(h))) return Damaged(kCutShort);
    if (std::memcmp(h, "\x7f" "ELF", 4) != 0) return Damaged(kNotALibrary);
    // (the program is 64-bit and little-endian, so any other class or byte order is another processor's.
    // Looked at here because glibc answers "cannot open shared object file" to it, as if a file were missing)
    if (h[4] != 2 || h[5] != 1 || Get<uint16_t>(h + 18) != kElfMachine)
        return { LibraryProblem::OtherProcessor, kOtherProcessor };
    const uint64_t parts = Get<uint64_t>(h + 32), sections = Get<uint64_t>(h + 40);
    const uint32_t partSize = Get<uint16_t>(h + 54), partCount = Get<uint16_t>(h + 56);
    const uint32_t sectionSize = Get<uint16_t>(h + 58), sectionCount = Get<uint16_t>(h + 60);
    if (partSize < 56 || !partCount) return Damaged(kNotALibrary);
    // (before the memory for it is taken: both numbers come from the file and can ask for 4 GB)
    if (!Inside(size, parts, (uint64_t)partSize * partCount)) return Damaged(kCutShort);
    std::vector<uint8_t> table((size_t)partSize * partCount);
    if (!ReadAt(f, size, parts, table.data(), table.size())) return Damaged(kCutShort);
    for (uint32_t i = 0; i < partCount; i++)
    {
        const uint8_t* p = &table[(size_t)i * partSize];
        if (Get<uint32_t>(p) == 1 /* PT_LOAD */ && !Inside(size, Get<uint64_t>(p + 8), Get<uint64_t>(p + 32)))
            return Damaged(kCutShort);
    }
    if (sections && !Inside(size, sections, (uint64_t)sectionSize * sectionCount)) return Damaged(kCutShort);
    if (sections && sectionCount > 1 && sectionSize >= 64)
    {
        uint8_t last[64];
        if (!ReadAt(f, size, sections + (uint64_t)sectionSize * (sectionCount - 1), last, sizeof(last))) return Damaged(kCutShort);
        if (std::all_of(last, last + sizeof(last), [](uint8_t b) { return b == 0; })) return Damaged(kNoEnd);
    }
    return {};
}
#endif
}   // namespace

LibraryFault GameLibrary_FileProblem(const fs::path& file)
{
    std::error_code ec;
    const uint64_t size = fs::file_size(file, ec);
    if (ec) return {};
    std::ifstream f(file, std::ios::binary);
    if (!f) return {};
    return size ? FileProblem(f, size) : Damaged("the file is empty");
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
    (LibraryFault&)r = GameLibrary_FileProblem(file);
    if (r.problem != LibraryProblem::None) return r;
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
    // (a "bad file" answer isn't blamed on this file alone: its headers were just found right, and
    // Windows answers the same when a DLL it needs is damaged)
    r.problem = error == ERROR_BAD_EXE_FORMAT || error == ERROR_BAD_FORMAT || error == ERROR_FILE_CORRUPT
                    ? LibraryProblem::DamagedOrNeeds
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
    // (without the folder's name, which may be called anything and is in the text)
    std::string text = r.detail;
    const std::string folder = file.parent_path().native();
    for (size_t at; !folder.empty() && (at = text.find(folder)) != std::string::npos;) text.erase(at, folder.size());
    auto says = [&](const char* part) { return text.find(part) != std::string::npos; };
    // (glibc: "libX.so: cannot open shared object file: No such file or directory"; Android:
    // "dlopen failed: library "libX.so" not found: needed by ..."; both: a needed library that is
    // there but lacks a function, "undefined symbol: X" and "cannot locate symbol "X" referenced by ...")
    // (the text may be about a library this one needs: its own headers were just found right)
    r.problem = says("cannot open shared object file") || says("not found: needed by") || says("undefined symbol") ||
                        says("cannot locate symbol")                                  ? LibraryProblem::NeedsFile
              : says("ELF") || says("file too short")                                 ? LibraryProblem::DamagedOrNeeds
                                                                                      : LibraryProblem::Other;
#endif
    return r;
}

std::string GameLibrary_Sentence(const fs::path& file, LibraryProblem problem, const std::string& detail)
{
#ifdef __ANDROID__
    // (the app's main menu; it finds a damaged library: cpu/build_queue.cpp. Never "install this app
    // again" there: Android deletes an app's saves with it)
    const char* build = "Choose \"Build all games\" in the app's menu";
    const char* program = "check for an update of this app in the same menu";
#else
    const char* build = "Choose \"Build it again\"";
    const char* program = "install this program again";
#endif
    const char* what = "can't be loaded";
    bool programToo = false;   // (the fault may lie in a file that comes with the program)
    switch (problem)
    {
    case LibraryProblem::Damaged: what = "is damaged"; break;
    case LibraryProblem::OtherProcessor: what = "can't be used here"; break;
    case LibraryProblem::NeedsFile: what = "can't be loaded, because a file it needs is missing or doesn't fit", programToo = true; break;
    case LibraryProblem::DamagedOrNeeds: what = "or a file it needs is damaged", programToo = true; break;
    default: break;
    }
    const std::u8string u = file.u8string();   // (.string() can throw on Windows for some names)
    const std::string where = std::string(u.begin(), u.end()) + ": " + detail;
    if (programToo) return std::format("the game's library {} ({}). {}; if that doesn't help, {}.", what, where, build, program);
    return std::format("the game's library {} ({}). {} to make a new one from the installed game.", what, where, build);
}
