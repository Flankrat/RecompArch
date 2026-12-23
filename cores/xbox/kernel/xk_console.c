/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 RecompArch contributors
 *
 * The console our kernel functions describe (what xk_group3.h asks the program for). For the change-over
 * a game is told what xboxrecomp told it, so that only the functions change and not the console:
 *  - language, picture (with RECOMP_VIDEO_WIDESCREEN and RECOMP_VIDEO_480P), DVD region and the PC's time
 *    zone are asked of xboxrecomp's own answer, the whole user's part of the settings. It says 0 for
 *    "various": 2 would mean that summer time doesn't count, and shift every date in summer by an hour;
 *  - picture standard and game region are 0, "not set". NTSC America and North America would be the better
 *    answers, but a game can tell the difference: a change of its own, with a game test;
 *  - the video cable is 0 as well, for the same reason (1 would be the HDTV cable the picture functions show).
 * All keys are zero bytes: nobody's keys. */
#include "xk_group3.h"
#include "xk_seam.h"

#include <string.h>

#include "kernel/kernel.h"

enum { USER_PART = 0x60, USER_BYTES = 96, GAME_REGION = 0x2C, PICTURE_STANDARD = 0x58, VARIOUS = 0xB8 };

static const XkConsole s_console = {
    .cache_partitions = 3,
    .hardware_flags = 0,
    .graphics_revision = 0xA1,
    .media_revision = 0xB1,
    .kernel_version = { 1, 0, 5849, 0 },
    .video_cable = 0,
    .program_path = "\\Device\\CdRom0\\default.xbe", /* (the console's path, for every game; not the PC's folder) */
};

static uint8_t s_settings[256]; /* written before the game starts, only read afterwards: no lock */

void xk_console_install(void)
{
    ULONG type = 0, bytes = 0;
    uint8_t user[USER_BYTES];
    int answered = xbox_ExQueryNonVolatileSetting(XC_MAX_OS, &type, user, USER_BYTES, &bytes) == 0 && bytes == USER_BYTES;
    xk_console_install_from(answered ? user : NULL);
}

/* The settings from xboxrecomp's user part (96 bytes), or without it (NULL: xboxrecomp didn't give 96 bytes),
 * group 3's own with "various" 0, as xboxrecomp says it. Apart from xk_console_install so that the
 * self-test can try both. */
void xk_console_install_from(const uint8_t *user)
{
    xk_group3_default_settings(s_settings);
    memset(s_settings + GAME_REGION, 0, 4);
    memset(s_settings + PICTURE_STANDARD, 0, 4);
    if (user)
        memcpy(s_settings + USER_PART, user, USER_BYTES);
    else
        memset(s_settings + VARIOUS, 0, 4);
}

const XkConsole *xk_console(void)
{
    return &s_console;
}

void xk_settings_read(uint8_t block[256])
{
    memcpy(block, s_settings, sizeof(s_settings));
}
