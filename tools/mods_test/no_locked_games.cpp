// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_mods_test links install.cpp for its GameCube and Wii images only: no file is one of the library consoles' encrypted
// games here (tools/locked_test tests those).
#include "install/locked_games.h"

bool LockedGame_Is(const std::filesystem::path&) { return false; }
bool LockedGame_NeedsKey(const std::filesystem::path&, PlayerKey&) { return false; }
std::vector<std::string> LockedGame_Endings() { return {}; }
bool LockedGame_Read(const std::filesystem::path&, uint64_t, RomInfo&, std::string&) { return false; }
bool LockedGame_Unlock(const std::filesystem::path&, const RomInfo&, const std::filesystem::path&, std::string&, InstallProgress&, std::string&) { return false; }
bool LockedGame_FindTitle(const std::filesystem::path&, const std::string&, const std::filesystem::path&, RomInfo&, InstallProgress&, std::string&) { return false; }
