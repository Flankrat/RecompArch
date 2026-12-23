// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The running program's own file on Linux, Android and macOS (Windows asks GetModuleFileNameW).
#include <filesystem>
#include <system_error>

#ifdef __APPLE__
#include <cstdint>
#include <mach-o/dyld.h>
#include <string>
#endif

// Empty when it can't be found.
inline std::filesystem::path Platform_SelfPath()
{
    std::error_code ec;
#ifdef __APPLE__
    // (macOS has no /proc: its loader knows the path. The first call only asks how long it is)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string name(size, '\0');
    if (!size || _NSGetExecutablePath(name.data(), &size) != 0) return {};
    name.resize(name.find('\0') == std::string::npos ? name.size() : name.find('\0'));
    std::filesystem::path real = std::filesystem::canonical(name, ec);   // (symbolic links followed, as /proc does)
#else
    std::filesystem::path real = std::filesystem::read_symlink("/proc/self/exe", ec);
#endif
    return ec ? std::filesystem::path() : real;
}
