/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ws_settings.h: the WonderSwan family's rows on the hub's settings pages (family.h "Settings"), stored under [ws] in config.ini. */
#ifndef RECOMP_WS_SETTINGS_H
#define RECOMP_WS_SETTINGS_H

#include "family/family.h"

static const RaSetting kRaWsSettings[] = {
    { "hold", "Hold the console",
      "Some games are played with the console upright. Then the picture is turned, the direction pad is the group of four buttons "
      "on the left (Y1 to Y4), the four face buttons are the one on the right (X1 to X4), and A and B are the shoulder buttons.",
      "graphics", RA_SETTING_CHOICE, "auto", "auto=As the game says|wide=Always sideways|tall=Always upright", 0, 0, 1 },
    { "shades", "Games without colours",
      "The first WonderSwan shows 16 shades. Grey, or tinted like its screen.",
      "graphics", RA_SETTING_CHOICE, "grey", "grey=Grey|screen=Like the screen", 0, 0, 1 },
    { "model", "Console",
      "The WonderSwan Color plays all games. A few games made for the first WonderSwan look or behave differently there. Games made "
      "for the Color alone always get one. Takes effect when the game starts.",
      "system", RA_SETTING_CHOICE, "color", "color=WonderSwan Color|mono=WonderSwan (the first one)", 0, 0, 0 },
    { "compiled", "Use the compiled code",
      "Off: the whole game is interpreted, to compare when something looks wrong.",
      "system", RA_SETTING_BOOL, "1", NULL, 0, 0, 0 },
};
#define RA_WS_SETTING_COUNT (sizeof(kRaWsSettings) / sizeof(kRaWsSettings[0]))

#endif
