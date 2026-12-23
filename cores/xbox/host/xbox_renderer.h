/* SPDX-License-Identifier: MIT (cores/xbox/LICENSE) */
/* Which renderer draws an original Xbox game (family.c), kept apart from family.c so that a test can
 * compile it on any system (tools/tests/test_xbox_renderer_default.py; family.c is Windows code).
 *
 * The graphics card (RecompArch's Vulkan renderer, cores/xbox/gpu) is the default since Dec 2026
 * (owner's decision: it draws the same pictures as the software rasteriser and is much faster). The
 * software rasteriser stays a choice, and takes over by itself:
 *   - at the start, when the graphics card can't be used here (no Vulkan 1.3, or a feature the
 *     renderer needs is missing: nv2a_vk_start says no and nv2a_vk_why says why), and
 *   - in the middle of a game, when the graphics card or its driver fails (nv2a_vk.c fail_over).
 *
 * The [xbox] renderer row becomes the switch RECOMP_XBOX_GPU before the boot: "0" for software, "1"
 * for anything else (the graphics card), so an unknown value or a missing row gives the default.
 * A switch already set in the environment wins (family.c set_switch): unset or empty, or a number
 * above 0, tries the graphics card; 0 or below is software. */
#ifndef RECOMPARCH_XBOX_RENDERER_H
#define RECOMPARCH_XBOX_RENDERER_H

#include <stdlib.h>
#include <string.h>

/* the [xbox] renderer row's default (xbox_settings.h uses the same) */
#define XBOX_RENDERER_DEFAULT "gpu"

/* what xbox_renderer_pick decided */
enum {
    XBOX_RENDERER_SOFTWARE_CHOSEN = 0, /* the player (or a developer's switch) chose software */
    XBOX_RENDERER_GPU = 1,             /* the graphics card draws */
    XBOX_RENDERER_SOFTWARE_FALLBACK = 2 /* the graphics card was wanted but can't be used here */
};

/* The switch value for the row's value: "0" only for "software" */
static inline const char *xbox_renderer_switch(const char *row)
{
    return row && strcmp(row, "software") == 0 ? "0" : "1";
}

/* Whether the switch's value asks for the graphics card: unset, empty or above 0 */
static inline int xbox_renderer_wants_gpu(const char *env)
{
    return !env || !*env || atoi(env) > 0;
}

/* The decision: try the graphics card when the switch asks for it (start() returns nonzero when it
 * started), else software. start is not called when software was chosen. */
static inline int xbox_renderer_pick(const char *env, int (*start)(void *), void *arg)
{
    if (!xbox_renderer_wants_gpu(env)) return XBOX_RENDERER_SOFTWARE_CHOSEN;
    if (start && start(arg)) return XBOX_RENDERER_GPU;
    return XBOX_RENDERER_SOFTWARE_FALLBACK;
}

#endif
