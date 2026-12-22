/* SPDX-License-Identifier: MIT (cores/xbox/LICENSE) */
/* Draws the original Xbox's NV2A graphics on the graphics card with Vulkan 1.3: xboxrecomp's
 * pushbuffer executor hands over each batch as the game sent it (toolkit patch 0021, Nv2aRawBackend)
 * and two uber shaders (shaders/) run the game's vertex program and register combiners there. Any
 * program and any combiner set-up draws at once: no shader is ever compiled for a game, so nothing
 * stutters for it. Nothing is linked: Vulkan is loaded when nv2a_vk_start is called.
 *
 * xboxrecomp's software rasteriser stays the reference, and takes over by itself, with a line in the
 * log, when the start fails or the graphics card fails while a game runs. Drawn by neither, or here
 * only as zeros like there: bump mapping, the dot-product textures other than DOT_ST, point sprites,
 * 3D textures (the log says when a game uses one). Unlike the rasteriser this draws mip levels, points and lines. */
#ifndef RECOMPARCH_NV2A_VK_H
#define RECOMPARCH_NV2A_VK_H
#include <stdint.h>

/* guest: host address of guest address 0. 0: can't be used here (nv2a_vk_why says why, for a player);
 * the software rasteriser stays. Environment, for tests: NV2A_VK_DEVICE=<part of a name> (also picks a
 * Vulkan that runs on the processor), NV2A_VK_NO_MIPS=1 (level 0 only, as the rasteriser samples),
 * NV2A_VK_CULL=1 (cull every draw as the registers say; the rasteriser does so for stencil draws only),
 * NV2A_VK_LINEAR_COLOUR=1, NV2A_VK_VALIDATE=1, NV2A_VK_FAIL_AT=<frame> (fail on purpose there). */
int nv2a_vk_start(uint8_t *guest);
const char *nv2a_vk_why(void);
/* 1: each finished picture is written to the game's framebuffer in guest memory and handed to
 * xboxrecomp's window path, from a thread of the renderer's own */
void nv2a_vk_write_back(int on);
/* The surface at guest address va as 0xAARRGGBB (waits for the graphics card); 0: none there */
int nv2a_vk_read_surface(uint32_t va, uint32_t *argb, uint32_t w, uint32_t h);
void nv2a_vk_report(void);
#endif
