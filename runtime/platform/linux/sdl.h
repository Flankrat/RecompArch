// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// What the Linux platform files share about SDL3: the SDL header and two small hooks.
#include <SDL3/SDL.h>

// Every SDL event the main thread receives is passed here first (input.cpp): it picks up
// controllers being plugged in or out. Main thread only.
void Input_HandleEvent(const SDL_Event& event);
// The game's own icon for a window: game_code/<game>.png next to its library (made from the
// game's banner when its code is built); nothing when there is none (app_icon.cpp).
void Sdl_SetAppIcon(SDL_Window* window);
