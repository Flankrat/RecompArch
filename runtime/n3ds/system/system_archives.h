// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The console's shared archives (shared font, later word list and country names) from free replacements that
// tools/n3ds/system_font.py makes: one RomFS image per archive, named by its title ID in hex
// (FOLDER/0004009b00014002.romfs). No file of the console is read or needed.
// Built only together with the clean Azahar copy (it uses core/recomparch/system_archives.h), by nothing in this
// repository's CMake yet (as compiled_cpu.cpp): CI doesn't compile it.
#include <cstdint>
#include <string>
#include <vector>

namespace n3ds
{
// Reads FOLDER/<title ID>.romfs; empty when there is none (or it is larger than 64 MB, which no archive is)
std::vector<uint8_t> ReadSystemArchive(const std::string& folder, uint64_t titleId);

// Makes the system ask FOLDER for every shared archive a program opens (RecompArch::SetSystemArchiveProvider)
void UseSystemArchives(const std::string& folder);
}
