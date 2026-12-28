/* SPDX-License-Identifier: GPL-3.0-or-later */
/* snes_settings.h: the SNES family's rows on the hub's settings pages (family.h "Settings"),
 * stored under [snes] in config.ini. */
#ifndef RECOMP_SNES_SETTINGS_H
#define RECOMP_SNES_SETTINGS_H

#include "family/family.h"

static const RaSetting kRaSnesSettings[] = {
    { "edges", "Show the picture's edges",
      "The console can draw 239 lines, but most games use 224 and televisions hid the rest. Off: 224 lines. On: all 239, with "
      "black bars in most games.",
      "graphics", RA_SETTING_BOOL, "0", NULL, 0, 0, 1 },
    { "compiled", "Use the compiled code",
      "Off: the whole game is interpreted, to compare when something looks wrong.",
      "system", RA_SETTING_BOOL, "1", NULL, 0, 0, 0 },
};
#define RA_SNES_SETTING_COUNT (sizeof(kRaSnesSettings) / sizeof(kRaSnesSettings[0]))

#endif
