// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// Shared by the Linux platform files (SDL3).
#include <SDL3/SDL.h>

// Main thread, for every event: controllers being added and removed (input.cpp).
void Input_HandleEvent(const SDL_Event& e);
// The game's own icon for a window: game_code/<game>.png next to its library (made from the
// game's banner when its code is built); nothing when there is none (app_icon.cpp).
void Sdl_SetAppIcon(SDL_Window* window);
