/* SPDX-License-Identifier: GPL-3.0-or-later */
/* md_settings.h: the Genesis family's rows on the hub's settings pages (family.h "Settings"),
 * stored under [md] in config.ini. */
#ifndef RECOMP_MD_SETTINGS_H
#define RECOMP_MD_SETTINGS_H

#include "family/family.h"

static const RaSetting kRaMdSettings[] = {
    { "region", "Console",
      "Which console runs the game. Automatic: what the game's file asks for. European consoles are slower "
      "(50 pictures a second instead of 60); many games also change their language or name.",
      "system", RA_SETTING_CHOICE, "auto", "auto=Automatic|us=Genesis (Americas)|jp=Mega Drive (Japan)|eu=Mega Drive (Europe)", 0, 0, 0 },
    { "pads", "Controllers",
      "The six-button controller works with nearly every game. A few early games misread it: choose three buttons for those.",
      "system", RA_SETTING_CHOICE, "six", "six=Six buttons|three=Three buttons", 0, 0, 0 },
    { "compiled", "Use the compiled code",
      "Off: the whole game is interpreted, to compare when something looks wrong.",
      "system", RA_SETTING_BOOL, "1", NULL, 0, 0, 0 },
};
#define RA_MD_SETTING_COUNT (sizeof(kRaMdSettings) / sizeof(kRaMdSettings[0]))

#endif
