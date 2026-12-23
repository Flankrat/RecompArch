// SPDX-License-Identifier: GPL-3.0-or-later
// Reading and writing PNG files on Linux, for texture packs and texture dumps, using the PNG
// support built into SDL3.
#include "../image.h"
#include <SDL3/SDL.h>
#include <cstdio>
#include <cstring>

void Image_Init()
{
    // SDL needs no setup for its PNG reader and writer.
}

bool Image_LoadPNG(const std::filesystem::path& sourceFile, uint32_t& columns, uint32_t& rows, std::vector<uint8_t>& rgbaBytes)
{
    SDL_Surface* loaded = SDL_LoadPNG(sourceFile.c_str());
    if (!loaded) return false;
    // Callers expect RGBA8. On a little-endian CPU this SDL format lays each pixel out in
    // memory as red, green, blue, then alpha, one byte each.
    SDL_Surface* rgba = SDL_ConvertSurface(loaded, SDL_PIXELFORMAT_ABGR8888);
    SDL_DestroySurface(loaded);
    if (!rgba) return false;
    const uint32_t w = (uint32_t)rgba->w, h = (uint32_t)rgba->h;
    rgbaBytes.resize((size_t)w * h * 4);
    // Copy row by row: the surface's rows may be padded (pitch).
    for (uint32_t y = 0; y < h; y++)
        memcpy(rgbaBytes.data() + (size_t)y * w * 4, (const uint8_t*)rgba->pixels + (size_t)y * rgba->pitch, (size_t)w * 4);
    SDL_DestroySurface(rgba);
    columns = w;
    rows = h;
    return w != 0 && h != 0;
}

bool Image_SavePNG(const std::filesystem::path& destinationFile, uint32_t columns, uint32_t rows, const uint32_t* colorWords)
{
    // A surface that only points at the caller's pixels (no copy).
    SDL_Surface* s = SDL_CreateSurfaceFrom((int)columns, (int)rows, SDL_PIXELFORMAT_ABGR8888, (void*)colorWords, (int)(columns * 4));
    if (!s) return false;
    // Written to "<name>.part" first and renamed to the real name only when the whole file is out: a write
    // that fails half way (disk full, the program stopped) would otherwise leave a broken PNG behind, or
    // spoil the good one that was there before. (rename replaces an older file in one step.)
    std::filesystem::path part = destinationFile;
    part += ".part";
    // The PNG is made in memory and written out here, not with SDL_SavePNG: SDL (3.4.18, SDL_stb.c)
    // takes a short write as success, so on a full disk a big PNG would be cut off, reported saved and
    // renamed over the good file. Here every byte count and the close are checked.
    SDL_IOStream* mem = SDL_IOFromDynamicMem();
    bool ok = mem && SDL_SavePNG_IO(s, mem, false);
    SDL_DestroySurface(s);
    if (ok)
    {
        const void* data = SDL_GetPointerProperty(SDL_GetIOProperties(mem), SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER, nullptr);
        const Sint64 size = SDL_TellIO(mem);
        FILE* f = std::fopen(part.c_str(), "wb");
        ok = f && data && size > 0 && std::fwrite(data, 1, (size_t)size, f) == (size_t)size;
        if (f) ok = (std::fclose(f) == 0) && ok;   // the close writes what was still buffered: checked too
    }
    if (mem) SDL_CloseIO(mem);
    std::error_code ec;
    if (ok) std::filesystem::rename(part, destinationFile, ec);
    ok = ok && !ec;
    if (!ok) std::filesystem::remove(part, ec);
    return ok;
}
