/* SPDX-License-Identifier: GPL-3.0-or-later */
/* saturn_settings.h: the Saturn family's rows on the hub's settings pages (family.h "Settings"), stored under [saturn] in
 * config.ini. Two readers, one list: the family's table points at it, and the hub draws the page without loading the family's
 * library (runtime/family/family_settings.cpp). */
#ifndef RECOMP_SATURN_SETTINGS_H
#define RECOMP_SATURN_SETTINGS_H

#include "family/family.h"

static const RaSetting kRaSaturnSettings[] = {
    { "region", "Region", "Where the console was sold. Automatic: one the disc names. Many games choose their language by it, and some only run on their own.",
      "system", RA_SETTING_CHOICE, "auto", "auto=Automatic|U=North America|J=Japan|E=Europe|K=Korea|B=South America|T=Asia|A=Asia (50 Hz)|L=South America (50 Hz)", 0, 0, 0 },
    { "television", "Television", "60 pictures a second (Japan, America) or 50 (Europe). Automatic: as in the console's region. Some games only play right on one.",
      "system", RA_SETTING_CHOICE, "auto", "auto=Automatic|60=60 Hz|50=50 Hz", 0, 0, 0 },
    { "cartridge", "Cartridge", "What sits in the cartridge slot. Games known to need a memory cartridge get it by themselves.", "system", RA_SETTING_CHOICE,
      "0", "0=Saves|1=1 MB memory|4=4 MB memory", 0, 0, 0 },
    { "full_cache", "Exact processor cache", "Slower. A few games need it to work.", "system", RA_SETTING_BOOL, "0", NULL, 0, 0, 0 },
    { "compiled", "Use the compiled code", "Off: the whole game is interpreted, to compare when something looks wrong.", "system", RA_SETTING_BOOL, "1", NULL, 0, 0, 0 },
};
#define RA_SATURN_SETTING_COUNT (sizeof(kRaSaturnSettings) / sizeof(kRaSaturnSettings[0]))

#endif
