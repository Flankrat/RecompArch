/* SPDX-License-Identifier: MIT (cores/xbox/LICENSE) */
/* The original Xbox family's settings rows (runtime/family/family.h, "Settings"; batch 8 of the
 * Xbox cores plan, Dec 2026).
 *
 * The hub shows these rows on the Xbox game's own settings pages and keeps them in config.ini
 * under [xbox] (the hub's file, with a game's own config.ini holding only what differs for that
 * game). The family (family.c) reads the value in use with RaHost.setting("xbox.<key>") and
 * sets the xboxrecomp switch named after each row before the game boots. xboxrecomp reads its
 * switches once, so every row takes effect at the next start. A switch already set in the
 * environment wins (a developer's override; the log says so). xboxrecomp's other switches stay
 * developer switches in the environment.
 *
 * Settings every console shares are not here: VSync, fullscreen, volume and rumble are the
 * hub's own rows.
 *
 * A choice row's choices are "value=Label" pairs separated by '|': config.ini keeps the value,
 * the hub shows the label. */
#ifndef RECOMPARCH_XBOX_SETTINGS_H
#define RECOMPARCH_XBOX_SETTINGS_H

#ifndef RECOMPARCH_FAMILY_H /* (the hub includes runtime/family/family.h first, by its own path) */
#include "family.h"
#endif

/* key              xboxrecomp switch
 * renderer         RECOMP_XBOX_GPU=1 (gpu, the default): RecompArch's own renderer (cores/xbox/gpu); the
 *                  software one takes over by itself when that can't be used (xbox_renderer.h, family.c);
 *                  RECOMP_XBOX_GPU=0 (software): xboxrecomp's software rasteriser
 * texture_filter   RECOMP_TEX_BILINEAR=1 (bilinear), RECOMP_TEX_ANISO=8|16 (anisotropic)
 * widescreen       RECOMP_VIDEO_WIDESCREEN=1
 * raster_threads   RECOMP_RASTER_THREADS=<n> (0: not set, xboxrecomp chooses)
 * hrtf             RECOMP_APU_HRTF=0 when off */
static const RaSetting kRaXboxSettings[] = {
    { "renderer", "Renderer",
      "What draws the game. Graphics card: the default, much faster; it needs Vulkan 1.3, and where it can't be used "
      "(or its driver fails during a game) the software renderer takes over by itself. Software: the processor, "
      "slow in busy scenes.",
      "graphics", RA_SETTING_CHOICE, "gpu",   /* (= XBOX_RENDERER_DEFAULT, xbox_renderer.h) */
      "gpu=Graphics card|software=Software", 0, 0, 0 },
    { "texture_filter", "Texture filtering",
      "How textures are sampled where the game leaves it open. Nearest is the sharp, blocky look the game gets without "
      "filtering; bilinear smooths; anisotropic also keeps slanted surfaces sharp and is slower.",
      "graphics", RA_SETTING_CHOICE, "nearest",
      "nearest=Nearest (as before)|bilinear=Bilinear|aniso8=Anisotropic 8x|aniso16=Anisotropic 16x", 0, 0, 0 },
    { "widescreen", "Widescreen (16:9) console",
      "Tells the game the console is set to widescreen, as the Xbox dashboard's setting did. Games that support "
      "it draw 16:9; others ignore it.",
      "graphics", RA_SETTING_BOOL, "0", 0, 0, 0, 0 },
    { "raster_threads", "Renderer threads",
      "Threads the software renderer draws with (the graphics card doesn't use this). 0: chosen for this computer (it leaves a few cores for the game).",
      "graphics", RA_SETTING_INT, "0", 0, 0, 64, 0 },
    { "hrtf", "3D sound (HRTF)",
      "The console's 3D sound processing for voices placed around the player. Off: those voices play flat.",
      "audio", RA_SETTING_BOOL, "1", 0, 0, 0, 0 },
};
#define RA_XBOX_SETTING_COUNT ((uint32_t)(sizeof(kRaXboxSettings) / sizeof(kRaXboxSettings[0])))

#endif /* RECOMPARCH_XBOX_SETTINGS_H */
