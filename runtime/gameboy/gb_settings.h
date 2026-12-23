/* SPDX-License-Identifier: GPL-3.0-or-later */
/* gb_settings.h: the Game Boy family's rows on the hub's settings pages (family.h "Settings"),
 * stored under [gb] in config.ini. The colour sets are RecompArch's own. */
#ifndef RECOMP_GB_SETTINGS_H
#define RECOMP_GB_SETTINGS_H

#include "family/family.h"

static const RaSetting kRaGbSettings[] = {
    { "colours", "Colours of original Game Boy games",
      "The four shades an original Game Boy game is shown in. Game Boy Color games have colours of their own.",
      "graphics", RA_SETTING_CHOICE, "grey",
      "grey=Grey|green=Green screen|paper=Warm paper|night=Night blue|contrast=High contrast", 0, 0, 1 },
    { "screen_colours", "Colours like the real screen",
      "Game Boy Color games: the softer colours the console's screen showed. Off: the plain values, which look stronger.",
      "graphics", RA_SETTING_BOOL, "1", NULL, 0, 0, 1 },
    { "model", "Console",
      "Which Game Boy runs the game. Automatic: a Game Boy Color for games made for it, else the original.",
      "system", RA_SETTING_CHOICE, "auto", "auto=Automatic|dmg=Game Boy|pocket=Game Boy Pocket|color=Game Boy Color", 0, 0, 0 },
    { "compiled", "Use the compiled code",
      "Off: the whole game is interpreted, to compare when something looks wrong.",
      "system", RA_SETTING_BOOL, "1", NULL, 0, 0, 0 },
};
#define RA_GB_SETTING_COUNT (sizeof(kRaGbSettings) / sizeof(kRaGbSettings[0]))

#endif
