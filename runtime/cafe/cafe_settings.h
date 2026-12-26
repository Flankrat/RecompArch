/* SPDX-License-Identifier: GPL-3.0-or-later */
/* cafe_settings.h: the Wii U family's rows on the hub's settings pages (family.h "Settings"),
 * stored under [wiiu] in config.ini. */
#ifndef RECOMP_CAFE_SETTINGS_H
#define RECOMP_CAFE_SETTINGS_H

#include "../family/family.h"

static const RaSetting kRaCafeSettings[] = {
    { "screen", "Picture",
      "Which of the console's two pictures are shown. A click or a finger on the GamePad's touches its screen.",
      "graphics", RA_SETTING_CHOICE, "both", "both=Both|tv=Television|gamepad=GamePad", 0, 0, 0 },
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
