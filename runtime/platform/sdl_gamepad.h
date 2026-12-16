// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "input.h"
#include "../input/gamepad.h"
#include <SDL3/SDL.h>

// Shared by the Linux backend and the Windows path that does not use XInput:
// turns an SDL gamepad into the XInput-style PadState / checks its brand.

// True for PS3, PS4 and PS5 controllers, false for every other type.
inline bool SdlGamepad_PlayStation(SDL_Gamepad* pad)
{
    switch (SDL_GetGamepadType(pad))
    {
    case SDL_GAMEPAD_TYPE_PS3:
    case SDL_GAMEPAD_TYPE_PS4:
    case SDL_GAMEPAD_TYPE_PS5:
        return true;
    default:
        return false;
    }
}

// Fills out from the pad's current buttons, sticks and triggers.
inline void SdlGamepad_Read(SDL_Gamepad* pad, PadState& out)
{
    out = PadState{};

    // SDL button -> PAD bit; several SDL buttons may land on the same bit.
    static const struct { SDL_GamepadButton sdl; uint16_t bit; } map[] = {
        {SDL_GAMEPAD_BUTTON_DPAD_UP, PAD_DPAD_UP},
        {SDL_GAMEPAD_BUTTON_DPAD_DOWN, PAD_DPAD_DOWN},
        {SDL_GAMEPAD_BUTTON_DPAD_LEFT, PAD_DPAD_LEFT},
        {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, PAD_DPAD_RIGHT},
        {SDL_GAMEPAD_BUTTON_START, PAD_START},
        {SDL_GAMEPAD_BUTTON_BACK, PAD_BACK},
        {SDL_GAMEPAD_BUTTON_LEFT_STICK, PAD_LTHUMB},
        {SDL_GAMEPAD_BUTTON_RIGHT_STICK, PAD_RTHUMB},
        {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, PAD_LB},
        {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, PAD_RB},
        {SDL_GAMEPAD_BUTTON_GUIDE, PAD_HOME},      // acts as the Wii HOME button
        {SDL_GAMEPAD_BUTTON_TOUCHPAD, PAD_BACK},   // touchpad click = Back/Create
        // Face buttons by position, as XInput does
        {SDL_GAMEPAD_BUTTON_SOUTH, PAD_A},
        {SDL_GAMEPAD_BUTTON_EAST, PAD_B},
        {SDL_GAMEPAD_BUTTON_WEST, PAD_X},
        {SDL_GAMEPAD_BUTTON_NORTH, PAD_Y},
    };
    for (const auto& m : map)
        if (SDL_GetGamepadButton(pad, m.sdl))
            out.buttons |= m.bit;

    // X is copied; Y is flipped (SDL: down positive). -y-1 maps the whole int16 range onto itself.
    out.lx = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX);
    out.ly = (int16_t)(-SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY) - 1);
    out.rx = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX);
    out.ry = (int16_t)(-SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY) - 1);

    // Triggers: SDL 0..32767 -> 0..255
    auto trigger = [pad](SDL_GamepadAxis axis) -> uint8_t {
        int v = SDL_GetGamepadAxis(pad, axis);
        return v <= 0 ? 0 : (uint8_t)(v * 255 / 32767);
    };
    out.lt = trigger(SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
    out.rt = trigger(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
}
