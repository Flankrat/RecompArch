/* SPDX-License-Identifier: GPL-3.0-or-later */
/* vb_settings.h: the Virtual Boy family's rows on the hub's settings pages (family.h "Settings"),
 * stored under [vb] in config.ini. */
#ifndef RECOMP_VB_SETTINGS_H
#define RECOMP_VB_SETTINGS_H

#include "family/family.h"

static const RaSetting kRaVbSettings[] = {
    { "view", "3D picture",
      "The console shows each eye a picture of its own. One eye's picture looks right on any screen. Side by side is for 3D "
      "televisions and headsets, red and cyan for paper glasses in these colours (red on the left).",
      "graphics", RA_SETTING_CHOICE, "left", "left=Off (left eye)|right=Off (right eye)|side=Side by side|glasses=Red and cyan glasses", 0, 0, 1 },
    { "colour", "Colour",
      "The console's own light is red. Grey is easier on the eyes. (Red and cyan glasses need their own colours.)",
      "graphics", RA_SETTING_CHOICE, "red", "red=Red|grey=Grey", 0, 0, 1 },
    { "compiled", "Use the compiled code",
      "Off: the whole game is interpreted, to compare when something looks wrong.",
      "system", RA_SETTING_BOOL, "1", NULL, 0, 0, 0 },
};
#define RA_VB_SETTING_COUNT (sizeof(kRaVbSettings) / sizeof(kRaVbSettings[0]))

#endif
