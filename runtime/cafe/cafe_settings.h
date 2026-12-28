/* SPDX-License-Identifier: GPL-3.0-or-later */
/* cafe_settings.h: the Wii U family's rows on the hub's settings pages (family.h "Settings"),
 * stored under [wiiu] in config.ini. */
#ifndef RECOMP_CAFE_SETTINGS_H
#define RECOMP_CAFE_SETTINGS_H

#include "../family/family.h"

static const RaSetting kRaCafeSettings[] = {
    /* (the program shows them: family/screens_host.h; a phone shows one, and "windows" means that there) */
    { "display", "Screens",
      "How the television's picture and the GamePad's are shown. Automatic: a window for each when there are two monitors, "
      "else the GamePad beside the television. A click or a finger on the GamePad's picture touches its screen.",
      "graphics", RA_SETTING_CHOICE, "auto",
      "auto=Automatic|windows=Two windows|beside=GamePad beside the television|corner=GamePad in a corner|"
      "stacked=One above the other|side=Side by side|tv=Television only|gamepad=GamePad only", 0, 0, 0 },
    { "gamepad_sound", "GamePad's sound",
      "What a game plays through the GamePad's own speakers. Automatic: mixed quietly into the television's sound when it is a sound of its own, "
      "and left out when it only repeats the television's, as in most games.",
      "audio", RA_SETTING_CHOICE, "auto", "auto=Automatic|mix=Always mixed in|off=Off", 0, 0, 1 },
    { "cores", "Processor cores",
      "How the console's three cores run. Automatic: at the same time on a PC whose processor runs eight threads or more, "
      "but for the few games that are slower that way; one after the other on a phone. One after the other always goes the same way: try it when a game stops or behaves oddly.",
      "system", RA_SETTING_CHOICE, "auto", "auto=Automatic|side=At the same time|turns=One after the other", 0, 0, 0 },
    { "compiled", "Use the compiled code",
      "Off: the whole game is interpreted, to compare when something looks wrong. Much slower.",
      "system", RA_SETTING_BOOL, "1", NULL, 0, 0, 0 },
};
#define RA_CAFE_SETTING_COUNT (sizeof(kRaCafeSettings) / sizeof(kRaCafeSettings[0]))

#endif
