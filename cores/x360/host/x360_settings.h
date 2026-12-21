/* SPDX-License-Identifier: MIT (cores/x360/LICENSE) */
/* The Xbox 360 family's settings rows (runtime/family/family.h, "Settings"; batch 8 of the Xbox
 * cores plan, Dec 2026).
 *
 * The hub shows these rows on the Xbox 360 game's own settings pages and keeps them in
 * config.ini under [x360] (the hub's file, with a game's own config.ini holding only what
 * differs for that game). The family (x360_family.cpp) reads the value in use with
 * RaHost.setting("x360.<key>") and hands it to ReXGlue as the ReXGlue setting named after each
 * row; nothing reaches ReXGlue on a command line. The hub includes this header too, so it can
 * draw the rows without loading a game's library.
 *
 * Settings every console shares are not here: the internal resolution ("xbox_scale"), VSync,
 * fullscreen, volume and rumble are the hub's own rows.
 *
 * A choice row's choices are "value=Label" pairs separated by '|': config.ini keeps the value,
 * the hub shows the label. */
#ifndef RECOMPARCH_X360_SETTINGS_H
#define RECOMPARCH_X360_SETTINGS_H

#ifndef RECOMPARCH_FAMILY_H /* (the hub includes runtime/family/family.h first, by its own path) */
#include "family.h"
#endif

/* key                  ReXGlue setting
 * graphics_api         gpu.driver (auto: Direct3D 12 on Windows, Vulkan elsewhere; the same row
 *                      batch 7b adds, so its "vulkan" choice joins here when the compositor takes
 *                      Vulkan frames)
 * anisotropy           gpu.anisotropic_override
 * antialiasing         gpu.xenos.swap_post_effect
 * readback_resolve     gpu.xenos.readback_resolve
 * language             kernel.user_language */
static const RaSetting kRaX360Settings[] = {
    { "graphics_api", "Graphics API",
      "What Xbox 360 games draw with. Automatic: Direct3D 12 on Windows. Takes effect when a game starts.",
      "graphics", RA_SETTING_CHOICE, "auto", "auto=Automatic|d3d12=Direct3D 12", 0, 0, 0 },
    { "anisotropy", "Anisotropic filtering",
      "Keeps textures sharp on surfaces seen at a slant (roads, floors). Higher costs a little speed. As the game "
      "asks: the game's own choice.",
      "graphics", RA_SETTING_CHOICE, "3", "-1=As the game asks|0=Off|1=1x|2=2x|3=4x|4=8x|5=16x", 0, 0, 1 },
    { "antialiasing", "Anti-aliasing (FXAA)",
      "Smooths jagged edges on the finished picture. FXAA is cheap; extreme smooths more and blurs a little more.",
      "graphics", RA_SETTING_CHOICE, "none", "none=Off|fxaa=FXAA|fxaa_extreme=FXAA (extreme)", 0, 0, 0 },
    { "readback_resolve", "Render-to-texture readback",
      "For games that read back what they drew (some show black or missing effects without it). Off is fastest; "
      "Fast and Some are one frame late; Full is exact and slow.",
      "graphics", RA_SETTING_CHOICE, "none",
      "none=Off|fast=Fast (one frame late)|some=Some (one frame late, less often)|full=Full (exact, slow)", 0, 0, 1 },
    { "language", "Console language",
      "The language the console tells the game to use, for games that ship several.",
      "system", RA_SETTING_CHOICE, "1",
      "1=English|2=Japanese|3=German|4=French|5=Spanish|6=Italian|7=Korean|8=Traditional Chinese|9=Portuguese|"
      "10=Simplified Chinese|11=Polish|12=Russian",
      0, 0, 0 },
};
#define RA_X360_SETTING_COUNT ((uint32_t)(sizeof(kRaX360Settings) / sizeof(kRaX360Settings[0])))

#endif /* RECOMPARCH_X360_SETTINGS_H */
