// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// recomparch_fuzz: the runtime's readers of files a stranger may have made, on random damage.
// Each target takes any bytes and must come back: no crash, nothing read or written outside its
// buffers (AddressSanitizer and UBSan watch), no exception, no endless work.
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <vector>

using FuzzBytes = std::vector<uint8_t>;
struct FuzzTarget
{
    const char* name;
    void (*run)(const uint8_t* data, size_t size);
    std::vector<FuzzBytes> (*seeds)();   // small good files, made here (never a game's)
};
extern const FuzzTarget kArchiveTarget;   // archive.cpp (its own file: two headers name an InstallResult)
extern const FuzzTarget kImageTarget;     // disc_image.cpp (disc images of the CD, GD-ROM and DVD consoles)
std::filesystem::path FuzzDir();          // a folder of this process's own for files a reader opens by path
