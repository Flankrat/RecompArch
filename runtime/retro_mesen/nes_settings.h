/* SPDX-License-Identifier: GPL-3.0-or-later */
/* nes_settings.h: the NES family's rows on the hub's settings pages (family.h "Settings"),
 * stored under [nes] in config.ini. */
#ifndef RECOMP_NES_SETTINGS_H
#define RECOMP_NES_SETTINGS_H

#include "family/family.h"

static const RaSetting kRaNesSettings[] = {
    { "edges", "Show the picture's edges",
      "Televisions hid the first and last lines of the picture, so many games leave flickering or rubbish there. Off: they stay hidden.",
      "graphics", RA_SETTING_BOOL, "0", NULL, 0, 0, 1 },
    { "compiled", "Use the compiled code",
      "Off: the whole game is interpreted, to compare when something looks wrong.",
      "system", RA_SETTING_BOOL, "1", NULL, 0, 0, 0 },
};
#define RA_NES_SETTING_COUNT (sizeof(kRaNesSettings) / sizeof(kRaNesSettings[0]))

#endif
