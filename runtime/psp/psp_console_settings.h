/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The PSP family's rows on the hub's settings pages (family.h "Settings"), stored under [psp] in config.ini. */
#ifndef RECOMP_PSP_SETTINGS_H
#define RECOMP_PSP_SETTINGS_H

#include "family/family.h"

static const RaSetting kRaPspSettings[] = {
    { "compiled", "Use the compiled code",
      "Off: the whole game is interpreted, which is much slower, to compare when something looks wrong.",
      "system", RA_SETTING_BOOL, "1", NULL, 0, 0, 0 },
};
#define RA_PSP_SETTING_COUNT (sizeof(kRaPspSettings) / sizeof(kRaPspSettings[0]))

#endif
