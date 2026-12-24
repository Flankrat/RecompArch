// SPDX-License-Identifier: GPL-3.0-or-later
// Shared archives from a folder: see system_archives.h
#include "n3ds/system/system_archives.h"

#include <cinttypes>
#include <cstdio>
#include <fstream>

#include "core/recomparch/system_archives.h"
#include "platform/utf8_path.h"

namespace n3ds
{
std::vector<uint8_t> ReadSystemArchive(const std::string& folder, uint64_t titleId)
{
    char name[32];
    std::snprintf(name, sizeof(name), "/%016" PRIx64 ".romfs", titleId);
    std::vector<uint8_t> data;
    std::ifstream file(PathFromUtf8(folder + name), std::ios::binary | std::ios::ate);
    // the size first: a file that isn't one of ours (too large, unreadable) gives nothing
    const std::streamoff size = file ? (std::streamoff)file.tellg() : -1;
    if (size <= 0 || size > (64ll << 20)) return data;
    data.resize((size_t)size);
    file.seekg(0);
    if (!file.read((char*)data.data(), size)) data.clear();
    return data;
}

void UseSystemArchives(const std::string& folder)
{
    RecompArch::SetSystemArchiveProvider([folder](u64 titleId) { return ReadSystemArchive(folder, titleId); });
}
}
