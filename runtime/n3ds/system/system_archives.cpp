// SPDX-License-Identifier: GPL-3.0-or-later
// Shared archives from a folder: see system_archives.h
#include "n3ds/system/system_archives.h"

#include <cinttypes>
#include <cstdio>

#include "core/recomparch/system_archives.h"

namespace n3ds
{
std::vector<uint8_t> ReadSystemArchive(const std::string& folder, uint64_t titleId)
{
    char name[32];
    std::snprintf(name, sizeof(name), "/%016" PRIx64 ".romfs", titleId);
    std::vector<uint8_t> data;
    FILE* f = std::fopen((folder + name).c_str(), "rb");
    if (!f) return data;
    // the size first: a file that isn't one of ours (too large, unreadable) gives nothing
    long size = -1;
    if (std::fseek(f, 0, SEEK_END) == 0) size = std::ftell(f);
    if (size > 0 && size <= (64l << 20) && std::fseek(f, 0, SEEK_SET) == 0)
    {
        data.resize((size_t)size);
        if (std::fread(data.data(), 1, data.size(), f) != data.size()) data.clear();
    }
    std::fclose(f);
    return data;
}

void UseSystemArchives(const std::string& folder)
{
    RecompArch::SetSystemArchiveProvider([folder](u64 titleId) { return ReadSystemArchive(folder, titleId); });
}
}
