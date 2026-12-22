/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ps1_settings.c: the settings Beetle PSX's modules read, at the console's own values, and its renderer
 * interface (rhi/rhi_intf.h) for the software picture, which draws into the console's video memory itself:
 * there is no second renderer to tell. */
#include <stdarg.h>
#include <stdio.h>

#include "mednafen/mednafen.h"
#include "mednafen/psx/psx.h"
#include "mednafen/psx/gpu.h"
#include "beetle_psx_globals.h"
#include "osd_message.h"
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
void osd_message(unsigned priority, enum retro_log_level level, enum retro_message_target target, enum retro_message_type type,
                 const char* format, ...)
{
    (void)priority; (void)level; (void)target; (void)type; (void)format;
}
/* saved states come later: nothing is written or read */
int StateAction(StateMem* sm, int load, int data_only) { (void)sm; (void)load; (void)data_only; return 0; }

enum rhi_renderer_type rhi_intf_is_type(void) { return RHI_SOFTWARE; }
bool rhi_intf_has_software_renderer(void) { return true; }
bool rhi_intf_context_ready(void) { return true; } /* (the software picture always is) */
double rhi_console_timing_fps(void) { return FPS_NTSC_NONINTERLACED; } /* (asked only by features that are off) */

/* the part of a line that is shown (start, width): all the program asked for */
uint32_t rhi_common_crop_window(int crop, int32_t x1, int32_t x2)
{
    (void)crop;
    return (uint32_t)(x2 > x1 ? x2 - x1 : 0) << 16 | ((uint32_t)x1 & 0xFFFFu);
}

void rhi_intf_set_tex_window(uint8_t tww, uint8_t twh, uint8_t twx, uint8_t twy) { (void)tww; (void)twh; (void)twx; (void)twy; }
void rhi_intf_invalidate_clut_cache(void) {}
void rhi_intf_begin_pgxp_depth_group(void) {}
void rhi_intf_set_draw_area(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) { (void)x0; (void)y0; (void)x1; (void)y1; }
void rhi_intf_set_vram_framebuffer_coords(uint32_t x, uint32_t y) { (void)x; (void)y; }
void rhi_intf_set_horizontal_display_range(uint16_t x1, uint16_t x2) { (void)x1; (void)x2; }
void rhi_intf_set_vertical_display_range(uint16_t y1, uint16_t y2) { (void)y1; (void)y2; }
void rhi_intf_set_display_mode(bool depth_24bpp, bool is_pal, bool is_480i, int width_mode)
{
    (void)depth_24bpp; (void)is_pal; (void)is_480i; (void)width_mode;
}
void rhi_intf_toggle_display(bool status) { (void)status; }
void rhi_intf_push_triangle(float p0x, float p0y, float p0w, float p1x, float p1y, float p1w, float p2x, float p2y, float p2w,
                            uint32_t c0, uint32_t c1, uint32_t c2, const float* precise_rgb, uint16_t t0x, uint16_t t0y,
                            uint16_t t1x, uint16_t t1y, uint16_t t2x, uint16_t t2y, uint16_t min_u, uint16_t min_v,
                            uint16_t max_u, uint16_t max_v, uint16_t texpage_x, uint16_t texpage_y, uint16_t clut_x,
                            uint16_t clut_y, uint8_t texture_blend_mode, uint8_t depth_shift, bool dither, int blend_mode,
                            bool mask_test, bool set_mask, bool may_be_2d) {}
void rhi_intf_push_quad(float p0x, float p0y, float p0w, float p1x, float p1y, float p1w, float p2x, float p2y, float p2w,
                        float p3x, float p3y, float p3w, uint32_t c0, uint32_t c1, uint32_t c2, uint32_t c3,
                        const float* precise_rgb, uint16_t t0x, uint16_t t0y, uint16_t t1x, uint16_t t1y, uint16_t t2x,
                        uint16_t t2y, uint16_t t3x, uint16_t t3y, uint16_t min_u, uint16_t min_v, uint16_t max_u,
                        uint16_t max_v, uint16_t texpage_x, uint16_t texpage_y, uint16_t clut_x, uint16_t clut_y,
                        uint8_t texture_blend_mode, uint8_t depth_shift, bool dither, int blend_mode, bool mask_test,
                        bool set_mask, bool is_sprite, bool may_be_2d, uint32_t uv_offset) {}
void rhi_intf_load_image(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t* src, uint32_t stride, bool mask_test, bool set_mask) {}
bool rhi_intf_read_vram(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t* vram) { return false; }
void rhi_intf_fill_rect(uint32_t color, uint16_t x, uint16_t y, uint16_t w, uint16_t h) {}
void rhi_intf_copy_rect(uint16_t src_x, uint16_t src_y, uint16_t dst_x, uint16_t dst_y, uint16_t w, uint16_t h, bool mask_test, bool set_mask) {}
uint32_t rhi_intf_vram_dirty_groups(unsigned br) { (void)br; return 0; }
bool rhi_intf_snapshot_valid(uint32_t slot, uint32_t gen) { (void)slot; (void)gen; return false; }
bool rhi_intf_snapshot_restore(uint32_t slot, uint32_t gen) { (void)slot; (void)gen; return false; }
bool rhi_intf_slot_begin(void) { return false; }
void rhi_intf_slot_stash(uint16_t x, uint16_t y, uint16_t w, uint16_t h, bool back) { (void)x; (void)y; (void)w; (void)h; (void)back; }
bool rhi_intf_slot_capture(unsigned slot, uint16_t x, uint16_t y, uint16_t w, uint16_t h) { (void)slot; (void)x; (void)y; (void)w; (void)h; return false; }
void rhi_intf_slot_end(void) {}
void rhi_intf_slot_show(int slot) { (void)slot; }
