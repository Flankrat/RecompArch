/* SPDX-License-Identifier: GPL-3.0-or-later */
/* n64_settings.h: the Nintendo 64 family's rows on the hub's settings pages (family.h "Settings"), stored under [n64] in config.ini. */
#ifndef RECOMP_N64_SETTINGS_H
#define RECOMP_N64_SETTINGS_H

#include "family/family.h"

static const RaSetting kRaN64Settings[] = {
    { "scale", "Resolution",
      "How fine the picture is drawn. More than the console's own needs more of the graphics card. Used from the next start of the game.",
      "graphics", RA_SETTING_CHOICE, "1", "1=As the console|2=2 x|4=4 x", 0, 0, 0 },
    { "renderer", "Draw on the graphics card",
      "Off: the console's drawing chip is left out, and only what a game's own program puts into the picture is seen. To compare when "
      "something looks wrong. Used from the next start of the game.",
      "graphics", RA_SETTING_BOOL, "1", NULL, 0, 0, 0 },
    { "rumble_pak", "Rumble Pak",
      "What lets the controllers shake. Switch it off for a game that complains about it. Used from the next start of the game.",
      "controllers", RA_SETTING_BOOL, "1", NULL, 0, 0, 0 },
    { "expansion_pak", "Expansion Pak",
      "8 MB of memory instead of 4. Some games need it; a few old ones get along better without. Used from the next start of the game.",
      "system", RA_SETTING_BOOL, "1", NULL, 0, 0, 0 },
    { "save", "Save memory",
      "What the game's cartridge keeps its saves in. Automatic: what the file says, which only homebrew's does.",
      "system", RA_SETTING_CHOICE, "auto",
      "auto=Automatic|none=None|1=EEPROM, 4 kbit|2=EEPROM, 16 kbit|3=SRAM, 256 kbit|4=SRAM, 768 kbit|5=Flash, 1 Mbit|6=SRAM, 1 Mbit", 0, 0, 0 },
    { "compiled", "Use the compiled code",
      "Off: the whole game is interpreted, to compare when something looks wrong.",
      "system", RA_SETTING_BOOL, "1", NULL, 0, 0, 0 },
};
#define RA_N64_SETTING_COUNT (sizeof(kRaN64Settings) / sizeof(kRaN64Settings[0]))

#endif
