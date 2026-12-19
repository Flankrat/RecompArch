// SPDX-License-Identifier: GPL-3.0-or-later
// The window icon on Linux: the game's picture, made from its banner when its code was
// built and put next to its library as game_code/<game>.png (tools/game_icon.py,
// tools/build_game_dll.py); without one RecompArch's own, recomparch.png next to the
// program (data/icons, copied there by the build).
#include "sdl.h"
#include "../image.h"
#include "../platform.h"
#include "../../cpu/game_dll.h"

#include <fstream>
#include <iterator>
#include <string>
#include <vector>

void Sdl_SetAppIcon(SDL_Window* window)
{
    std::filesystem::path icon = GameDll_IconPath(".png");
    if (icon.empty()) icon = Platform_ExeDir() / "recomparch.png";
    if (!window) return;
    std::ifstream f(icon, std::ios::binary);
    if (!f) return;
    std::vector<char> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> rgba;
    if (!Image_Decode(data.data(), data.size(), w, h, rgba)) return;
    // RGBA bytes in memory order: SDL's ABGR8888 on little-endian machines
    if (SDL_Surface* s = SDL_CreateSurfaceFrom((int)w, (int)h, SDL_PIXELFORMAT_RGBA32, rgba.data(), (int)w * 4))
    {
        SDL_SetWindowIcon(window, s);
        SDL_DestroySurface(s);
    }
}
