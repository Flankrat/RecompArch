/* SPDX-License-Identifier: GPL-3.0-or-later */
/* pce_settings.h: the TurboGrafx-16 family's rows on the hub's settings pages (family.h "Settings"),
 * stored under [pce] in config.ini. */
#ifndef RECOMP_PCE_SETTINGS_H
#define RECOMP_PCE_SETTINGS_H

#include "family/family.h"

static const RaSetting kRaPceSettings[] = {
    { "edges", "Show the picture's edges",
      "Televisions hid the outer part of the picture, so many games leave a border or rubbish there. Off: it stays hidden.",
      "graphics", RA_SETTING_BOOL, "0", NULL, 0, 0, 1 },
    { "six_buttons", "Controllers with six buttons",
      "Off: the usual controller with buttons I and II. On: one with III to VI as well. Only switch it on for games made for it: "
      "most others read it wrongly.",
      "controllers", RA_SETTING_BOOL, "0", NULL, 0, 0, 0 },
    { "tap", "Several players",
      "The console has one socket; more players need an adapter with several. Automatic: the adapter is plugged in while two or more "
      "controllers are connected. A few games for one player don't get along with it: choose One controller for them.",
      "controllers", RA_SETTING_CHOICE, "auto", "auto=Automatic|one=One controller|tap=Always the adapter", 0, 0, 0 },
    { "console", "Console",
      "Automatic: a SuperGrafx for the five games made for it, else a TurboGrafx-16, which plays the PC Engine's games too.",
      "system", RA_SETTING_CHOICE, "auto", "auto=Automatic|turbografx=TurboGrafx-16|supergrafx=SuperGrafx", 0, 0, 0 },
    { "compiled", "Use the compiled code",
      "Off: the whole game is interpreted, to compare when something looks wrong.",
      "system", RA_SETTING_BOOL, "1", NULL, 0, 0, 0 },
};
#define RA_PCE_SETTING_COUNT (sizeof(kRaPceSettings) / sizeof(kRaPceSettings[0]))

#endif
