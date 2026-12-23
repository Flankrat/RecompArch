/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ps1_settings.c: the settings Beetle PSX's modules read, at the console's own values. The core's software picture
 * draws into the console's video memory itself; there is no second renderer to tell (rhi/rhi_intf.h in patch 0002). */
#include <stdarg.h>
#include <stdio.h>

#include "mednafen/mednafen.h"
#include "mednafen/psx/psx.h"
#include "mednafen/psx/gpu.h"
#include "beetle_psx_globals.h"
#include "rhi/rhi_intf.h"

/* picture */
enum dither_mode psx_gpu_dither_mode = DITHER_NATIVE;
bool psx_gpu_rasterize_both_fields, psx_gpu_bob_scanout, fast_pal, gpu_fbwrite_fifo_delay;
unsigned psx_gpu_vulkan_scale = 1, psx_gpu_overclock_shift;
int line_render_mode, crop_overscan;
uint8_t widescreen_hack, widescreen_hack_aspect_ratio_setting;
int psx_pgxp_color, psx_pgxp_fog, psx_pgxp_2d_tol;
/* time: no overclocking */
int32_t psx_overclock_factor, psx_overclock_rem[OVERCLOCK_REMS];
bool psx_gte_overclock;
/* sound, disc, controllers */
uint8_t spu_samples = 1;
bool psx_spu_silent_voice_opt = true;
unsigned cd_2x_speedup = 1;
bool cd_async, cd_warned_slow;
int64_t cd_slow_timeout = 8000; /* microseconds */
bool setting_apply_analog_default;
uint8_t analog_combo[2], analog_combo_hold;

static void print(enum retro_log_level level, const char* format, ...)
{
    va_list a;
    if (level < RETRO_LOG_WARN) return;
    va_start(a, format);
    vfprintf(stderr, format, a);
    va_end(a);
}
retro_log_printf_t log_cb = print;
/* saved states come later: nothing is written or read */
int StateAction(StateMem* sm, int load, int data_only) { (void)sm; (void)load; (void)data_only; return 0; }

/* pictures a second without interlacing: 263 lines of 3413 ticks (asked only by features that are off) */
double rhi_console_timing_fps(void) { return 53693181.8 / (263 * 3413); }

/* the part of a line that is shown (start, width): all the program asked for */
uint32_t rhi_common_crop_window(int crop, int32_t start, int32_t end)
{
    (void)crop;
    return (uint32_t)(end > start ? end - start : 0) << 16 | ((uint32_t)start & 0xFFFFu);
}
