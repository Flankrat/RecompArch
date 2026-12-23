// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Stand-ins for the parts of the program that the readers under test call and these tests don't
// link (recomparch_damaged_test, recomparch_fuzz). Included by exactly one .cpp of each. The test
// sets s_root, a folder of its own, first.
#include "config.h"
#include "game_folder.h"
#include "install/install.h"
#include "install/releases.h"
#include "mods/mods.h"
#include "platform/platform.h"
#include "region.h"

#include <filesystem>
#include <map>
#include <string>
#include <vector>

static std::filesystem::path s_root;
#ifndef STAND_INS_FOR_FUZZ   // (recomparch_fuzz links config.cpp and mods.cpp)
Config g_config;
#endif
std::filesystem::path Platform_UserDir() { return s_root / "user"; }
std::filesystem::path Platform_DolphinUserDir() { return {}; }
std::filesystem::path GameFolder_Current() { return s_root / "game"; }
bool Region_Selected() { return true; }
static GameRelease s_release{};
const GameRelease& Region_Current() { return s_release; }
const PPCRegionCode& Region_Code()
{
    static const PPCRegionCode* none = nullptr;
    return *none;   // (never asked for here)
}
bool Install_ReadDiscFile(const std::filesystem::path&, const std::string&, std::vector<uint8_t>&, size_t) { return false; }
#ifndef STAND_INS_FOR_FUZZ
std::vector<std::filesystem::path> Mods_Roots(const std::string&) { return {}; }
std::map<std::string, ModOverride> Mods_BuildOverlay(const std::vector<ModInfo>&, const std::vector<std::string>&, const std::filesystem::path&) { return {}; }
void Tas_OnFileRead(const std::string&) {}
std::vector<ModInfo> Mods_Scan(const std::vector<std::filesystem::path>&, const std::vector<ModSetting>&, const std::string&) { return {}; }
#endif
