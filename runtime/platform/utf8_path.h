// SPDX-License-Identifier: GPL-3.0-or-later
// Converting between filesystem paths and UTF-8 text, the same way on every system.
#pragma once

#include <filesystem>
#include <string>

// The path as UTF-8 bytes. Goes through the path's UTF-8 form, so names outside the
// system code page (Japanese folder names on Windows, ...) never throw.
inline std::string PathToUtf8(const std::filesystem::path& p)
{
    std::u8string u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

// A path from UTF-8 bytes
inline std::filesystem::path PathFromUtf8(const std::string& s)
{
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}
