// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Opens a file that may hold a key or a licence: what is read goes straight to the reader, not through the stream's own buffer,
// which nobody overwrites. One standard library wants to be told before the file is opened (GCC's), another only listens
// afterwards (Microsoft's), so both are done.
#include <filesystem>
#include <fstream>

inline void OpenUnbuffered(std::ifstream& f, const std::filesystem::path& file)
{
    f.rdbuf()->pubsetbuf(nullptr, 0);
    f.open(file, std::ios::binary);
    if (f) f.rdbuf()->pubsetbuf(nullptr, 0);
}
