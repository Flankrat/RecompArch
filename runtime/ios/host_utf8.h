// SPDX-License-Identifier: GPL-3.0-or-later
// A host path or file name as UTF-8 text, by a conversion that can't throw, for log lines and
// for names handed to the game. (path::string() goes through the Windows code page and throws
// for a name it can't hold, and u8string() may throw for a name with a lone UTF-16 surrogate.)
#pragma once

#include "../platform/utf8_path.h"

#include <filesystem>
#include <string>

namespace IOS::HLE
{
// The whole path as UTF-8 (platform/utf8_path.h)
inline std::string PathUtf8(const std::filesystem::path& p)
{
    return PathShown(p);
}

// The last component of the path (its file name) as UTF-8.
inline std::string FileNameUtf8(const std::filesystem::path& p)
{
    return PathUtf8(p.filename());
}
}  // namespace IOS::HLE
