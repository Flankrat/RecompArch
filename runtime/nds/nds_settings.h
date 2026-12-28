// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// nds_settings.h: the Nintendo DS's settings rows (family.h, "Settings"): kept in config.ini under [nds],
// a game's own config.ini on top. The hub can include this without the rest of the family.
#include "family/family.h"

#include <cstddef>
#include <cstdlib>

inline constexpr RaSetting kNdsSettings[] = {
    { "compiled", "Use the game's compiled code",
      "Off: the game plays right after it is installed, interpreted. On: its code has to be built on this PC first. For a big "
      "game that takes long, up to half an hour, and it isn't faster yet: it can even be slower. Saves are the same either way. "
      "Takes effect when the game starts.",
      "system", RA_SETTING_BOOL, "0", nullptr, 0, 0, 0 },
    { "save_memory", "Save memory",
      "Which kind of save memory the game's cartridge has. RecompArch finds this out while the game is played. Choose it "
      "yourself for a game that doesn't find its save, or when RecompArch says it can't tell. Every save is copied before "
      "another kind is used. Takes effect when the game starts.",
      "system", RA_SETTING_CHOICE, "0",
      "0=Automatic|512=512 bytes EEPROM|8192=8 KB EEPROM|32768=32 KB FRAM|65536=64 KB EEPROM|131072=128 KB EEPROM|"
      "262144=256 KB flash|524288=512 KB flash|1048576=1 MB flash|8388608=8 MB flash", 0, 0, 0 },
};

// Whether the player has asked for the game's code compiled ahead of time (cpu/rom_build.h RomBuild_Wanted asks the same)
inline bool NdsSetting_Compiled(const RaHost* host)
{
    const char* v = host->setting ? host->setting(host, "nds.compiled") : nullptr;
    return v && v[0] == '1';
}

// The size the player has chosen; 0: none (what isn't one of the choices counts as that)
inline size_t NdsSetting_SaveSize(const RaHost* host)
{
    const char* v = host->setting ? host->setting(host, "nds.save_memory") : nullptr;
    return v ? (size_t)std::strtoul(v, nullptr, 10) : 0;
}
