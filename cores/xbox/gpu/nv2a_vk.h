/* SPDX-License-Identifier: MIT (cores/xbox/LICENSE) */
/* PROTOTYPE (lane xgpu, Dec 2026; not merged). Draws the original Xbox's NV2A graphics on the
 * graphics card with Vulkan: xboxrecomp's pushbuffer executor hands over each batch as the game
 * sent it (toolkit patch 0021, Nv2aRawBackend) and two uber shaders (shaders/) run the game's vertex
 * program and register combiners there. No game data and no shader compiler is needed at run time,
 * and nothing is linked: Vulkan is loaded when nv2a_vk_start is called. */
#ifndef RECOMPARCH_NV2A_VK_H
#define RECOMPARCH_NV2A_VK_H
#include <stdint.h>

/* guest: host address of guest address 0. 0: no usable Vulkan (say so and stay on the software
 * rasteriser). Environment, for tests: NV2A_VK_DEVICE=<part of a name>, NV2A_VK_LINEAR_COLOUR=1
 * (colours as xboxrecomp 0.18.0's rasteriser interpolates them), NV2A_VK_CULL=1 (cull every draw as
 * the registers say; the rasteriser does so for stencil draws only), NV2A_VK_VALIDATE=1. */
int nv2a_vk_start(uint8_t *guest);
/* 1: flip() copies the shown picture back into guest memory, for the ordinary window path */
void nv2a_vk_write_back(int on);
/* The surface at guest address va as 0xAARRGGBB (waits for the graphics card); 0: none there */
int nv2a_vk_read_surface(uint32_t va, uint32_t *argb, uint32_t w, uint32_t h);
void nv2a_vk_report(void);
#endif
