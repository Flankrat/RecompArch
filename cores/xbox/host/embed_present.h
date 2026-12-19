// SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
/* The game's picture inside RecompArch's window (embed_present.c). */
#ifndef RECOMPARCH_XBOX_EMBED_PRESENT_H
#define RECOMPARCH_XBOX_EMBED_PRESENT_H

/* When the bridge started this program for the hub's window (RECOMP_EMBED): opens the hub's
 * block, makes the Direct3D 11 device and the shared textures, and hands xboxrecomp's frames to
 * them with its framebuffer window hidden. 1: drawing for the hub; 0: not (the window shows as
 * before). Call once, early in WinMain, before the game starts. */
int ra_xbox_embed_start(void);

#endif
