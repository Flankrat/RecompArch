// SPDX-License-Identifier: GPL-2.0-only
// Reading and writing PNG files on Linux, for texture packs and texture dumps, using the PNG
// support built into SDL3.
#include "../image.h"
#include <SDL3/SDL.h>
#include <cstring>

void Image_Init()
{
    // SDL needs no setup for its PNG reader and writer.
}

bool Image_LoadPNG(const std::filesystem::path& p0, uint32_t& p1, uint32_t& p2, std::vector<uint8_t>& p3)
{
    SDL_Surface* loaded = SDL_LoadPNG(p0.c_str());
    if (!loaded) return false;
    // Callers expect RGBA8. On a little-endian CPU this SDL format lays each pixel out in
    // memory as red, green, blue, then alpha, one byte each.
    SDL_Surface* rgba = SDL_ConvertSurface(loaded, SDL_PIXELFORMAT_ABGR8888);
    SDL_DestroySurface(loaded);
    if (!rgba) return false;
    const uint32_t w = (uint32_t)rgba->w, h = (uint32_t)rgba->h;
    p3.resize((size_t)w * h * 4);
    // Copy row by row: the surface's rows may be padded (pitch).
    for (uint32_t y = 0; y < h; y++)
        memcpy(p3.data() + (size_t)y * w * 4, (const uint8_t*)rgba->pixels + (size_t)y * rgba->pitch, (size_t)w * 4);
    SDL_DestroySurface(rgba);
    p1 = w;
    p2 = h;
    return w != 0 && h != 0;
}

bool Image_SavePNG(const std::filesystem::path& p0, uint32_t p1, uint32_t p2, const uint32_t* p3)
{
    // A surface that only points at the caller's pixels (no copy).
    SDL_Surface* s = SDL_CreateSurfaceFrom((int)p1, (int)p2, SDL_PIXELFORMAT_ABGR8888, (void*)p3, (int)(p1 * 4));
    if (!s) return false;
    bool ok = SDL_SavePNG(s, p0.c_str());
    SDL_DestroySurface(s);
    return ok;
}
