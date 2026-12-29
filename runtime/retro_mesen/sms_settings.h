/* SPDX-License-Identifier: GPL-3.0-or-later */
/* sms_settings.h: the rows of the Master System, Game Gear and SG-1000 families on the hub's settings pages (family.h "Settings"),
 * stored under [sms], [gg] and [sg] in config.ini. */
#ifndef RECOMP_SMS_SETTINGS_H
#define RECOMP_SMS_SETTINGS_H

#include "family/family.h"

#define SMS_ROW_SPRITES                                                                                                               \
    { "sprites", "No sprite limit",                                                                                                   \
      "The console shows only a few moving pictures in one line of the screen and leaves out the rest, which then flickers. On: all " \
      "of them. A few games hide something that way on purpose.",                                                                     \
      "graphics", RA_SETTING_BOOL, "0", NULL, 0, 0, 1 }
#define SMS_ROW_COMPILED                                                                                                              \
    { "compiled", "Use the compiled code",                                                                                            \
      "Off: the whole game is interpreted, to compare when something looks wrong.",                                                   \
      "system", RA_SETTING_BOOL, "1", NULL, 0, 0, 0 }

static const RaSetting kRaSmsSettings[] = {
    SMS_ROW_SPRITES,
    { "region", "Console",
      "Games made for Europe run at 50 pictures a second and may be too fast or show errors at 60. The game file doesn't say which "
      "one it is made for.",
      "system", RA_SETTING_CHOICE, "ntsc", "ntsc=USA and Japan (60 pictures a second)|pal=Europe (50 pictures a second)", 0, 0, 0 },
    SMS_ROW_COMPILED,
};
static const RaSetting kRaGgSettings[] = {
    SMS_ROW_SPRITES,
    { "region", "Console",
      "Some games show other texts on a Japanese console.",
      "system", RA_SETTING_CHOICE, "export", "export=USA and Europe|japan=Japan", 0, 0, 0 },
    SMS_ROW_COMPILED,
};
static const RaSetting kRaSgSettings[] = {
    { "colours", "Colours",
      "The SG-1000's own colours, or those a Master System shows for its games.",
      "graphics", RA_SETTING_CHOICE, "own", "own=SG-1000|sms=Master System", 0, 0, 1 },
    SMS_ROW_SPRITES,
    SMS_ROW_COMPILED,
};
#define RA_SMS_SETTING_COUNT (sizeof(kRaSmsSettings) / sizeof(kRaSmsSettings[0]))
#define RA_GG_SETTING_COUNT (sizeof(kRaGgSettings) / sizeof(kRaGgSettings[0]))
#define RA_SG_SETTING_COUNT (sizeof(kRaSgSettings) / sizeof(kRaSgSettings[0]))

#endif
