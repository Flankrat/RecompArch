/* SPDX-License-Identifier: GPL-3.0-or-later */
/* gba_settings.h: the Game Boy Advance family's rows on the hub's settings pages (family.h "Settings"), stored
 * under [advance] in config.ini. Not [gba]: that section is the GameCube link's ([GBA], its games and its
 * start-up file), and the names of sections are read without looking at capitals. */
#ifndef RECOMP_GBA_SETTINGS_H
#define RECOMP_GBA_SETTINGS_H

#include "family/family.h"

#define RA_GBA_FAMILY "advance"

static const RaSetting kRaGbaSettings[] = {
    { "screen_colours", "Colours like the real screen",
      "The softer, darker colours the console's screen showed. Off: the plain values, which look stronger.",
      "graphics", RA_SETTING_BOOL, "0", NULL, 0, 0, 1 },
    { "compiled", "Use the compiled code",
      "Off: the whole game is interpreted, to compare when something looks wrong.",
      "system", RA_SETTING_BOOL, "1", NULL, 0, 0, 0 },
};
#define RA_GBA_SETTING_COUNT (sizeof(kRaGbaSettings) / sizeof(kRaGbaSettings[0]))

#endif
