// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Half a library for the tests, as a build that was stopped or a full disk leaves one: the first half of a real one of this
// system. Linux' loader takes such a file without a word, and the program ends with a signal when the missing part is touched, so a
// loader that doesn't look first (runtime/platform/library_check.h) ends the test.
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#ifdef _WIN32
// (declared here, so that a test needn't bring all of windows.h)
extern "C" __declspec(dllimport) unsigned long __stdcall GetModuleFileNameW(struct HINSTANCE__*, wchar_t*, unsigned long);
#elif defined(__linux__)
#include <cstdlib>
#include <dlfcn.h>
#endif

// This program's own file: whole, and of the same format as a library
inline std::filesystem::path ThisProgram()
{
#ifdef _WIN32
    wchar_t name[2048] = {};
    GetModuleFileNameW(nullptr, name, 2047);
    return name;
#else
    std::error_code ec;
    return std::filesystem::read_symlink("/proc/self/exe", ec);
#endif
}

// true: the file is written. false: not on this system (macOS), or it couldn't be made.
inline bool HalfLibrary(const std::filesystem::path& to)
{
    std::filesystem::path from;
#ifdef _WIN32
    from = ThisProgram();
#elif defined(__linux__)
    Dl_info library{};
    if (dladdr((void*)&std::strtol, &library) && library.dli_fname) from = library.dli_fname;   // (the C library)
#endif
    std::ifstream in(from, std::ios::binary);
    const std::string whole((std::istreambuf_iterator<char>(in)), {});
    if (whole.size() < 16384) return false;
    std::ofstream out(to, std::ios::binary | std::ios::trunc);
    out.write(whole.data(), std::streamsize(whole.size() / 2));
    out.close();
    return !out.fail();
}
