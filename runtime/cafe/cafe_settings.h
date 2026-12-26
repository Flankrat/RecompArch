/* SPDX-License-Identifier: GPL-3.0-or-later */
/* cafe_settings.h: the Wii U family's rows on the hub's settings pages (family.h "Settings"),
 * stored under [wiiu] in config.ini. */
#ifndef RECOMP_CAFE_SETTINGS_H
#define RECOMP_CAFE_SETTINGS_H

#include "../family/family.h"

static const RaSetting kRaCafeSettings[] = {
    /* (the program shows them: family/screens_host.h; a phone shows one, and "windows" means that there) */
    { "display", "Screens",
      "How the television's picture and the GamePad's are shown. Automatic: a window for each when there are two monitors, "
      "else the GamePad beside the television. A click or a finger on the GamePad's picture touches its screen.",
      "graphics", RA_SETTING_CHOICE, "auto",
      "auto=Automatic|windows=Two windows|beside=GamePad beside the television|corner=GamePad in a corner|"
      "stacked=One above the other|side=Side by side|tv=Television only|gamepad=GamePad only", 0, 0, 0 },
    { "cores", "Processor cores",
      "How the console's three cores run. One after the other is the safe choice and always goes the same way; at the same time is "
      "faster on a PC with several free cores.",
      "system", RA_SETTING_CHOICE, "turns", "turns=One after the other|side=At the same time", 0, 0, 0 },
    { "compiled", "Use the compiled code",
      "Off: the whole game is interpreted, to compare when something looks wrong. Much slower.",
      "system", RA_SETTING_BOOL, "1", NULL, 0, 0, 0 },
};
#define RA_CAFE_SETTING_COUNT (sizeof(kRaCafeSettings) / sizeof(kRaCafeSettings[0]))

#endif
