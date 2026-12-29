// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "input.h"
#include "../input/gamepad.h"
#include "../input/pad_ports.h"
#include <SDL3/SDL.h>
#include <string>

// Shared by the Linux backend and the Windows path that does not use XInput:
// turns an SDL gamepad into the XInput-style PadState / checks its brand.

// True for the Sony models SDL knows (PS5, PS4 and PS3 controllers), false for anything else.
inline bool SdlGamepad_PlayStation(SDL_Gamepad* device)
{
    const auto reportedType = SDL_GetGamepadType(device);
    return reportedType == SDL_GAMEPAD_TYPE_PS5 || reportedType == SDL_GAMEPAD_TYPE_PS4 ||
           reportedType == SDL_GAMEPAD_TYPE_PS3;
}

// What `ports` knows an SDL pad by: its model's name, then its serial number, or where it is
// plugged in when it doesn't tell one. Never one that a pad there has now (some models give every
// pad the same number).
inline std::string SdlGamepad_Id(SDL_Gamepad* device, const PadPorts& ports)
{
    const auto text = [](const char* s) { return std::string(s ? s : ""); };
    const std::string serial = text(SDL_GetGamepadSerial(device));
    std::string id = text(SDL_GetGamepadName(device)) + "\n" + (serial.empty() ? text(SDL_GetGamepadPath(device)) : serial);
    while (ports.PortOf(id) >= 0) id += '+';
    return id;
}

// Takes a fresh reading of device into target, in XInput's layout and ranges.
inline void SdlGamepad_Read(SDL_Gamepad* device, PadState& target)
{
    target = PadState{};

    // Which PAD bit each SDL button lights; the face buttons follow their position, as on XInput,
    // and two SDL buttons (back, touchpad press) share one bit.
    struct ButtonBitPair
    {
        SDL_GamepadButton sdlButton;
        uint16_t padBit;
    };
    static constexpr ButtonBitPair buttonBits[] = {
        { SDL_GAMEPAD_BUTTON_SOUTH, PAD_A },          { SDL_GAMEPAD_BUTTON_EAST, PAD_B },
        { SDL_GAMEPAD_BUTTON_WEST, PAD_X },           { SDL_GAMEPAD_BUTTON_NORTH, PAD_Y },
        { SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, PAD_LB }, { SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, PAD_RB },
        { SDL_GAMEPAD_BUTTON_LEFT_STICK, PAD_LTHUMB }, { SDL_GAMEPAD_BUTTON_RIGHT_STICK, PAD_RTHUMB },
        { SDL_GAMEPAD_BUTTON_START, PAD_START },      { SDL_GAMEPAD_BUTTON_GUIDE, PAD_HOME },
        { SDL_GAMEPAD_BUTTON_BACK, PAD_BACK },        { SDL_GAMEPAD_BUTTON_TOUCHPAD, PAD_BACK },
        { SDL_GAMEPAD_BUTTON_DPAD_UP, PAD_DPAD_UP },  { SDL_GAMEPAD_BUTTON_DPAD_DOWN, PAD_DPAD_DOWN },
        { SDL_GAMEPAD_BUTTON_DPAD_LEFT, PAD_DPAD_LEFT }, { SDL_GAMEPAD_BUTTON_DPAD_RIGHT, PAD_DPAD_RIGHT },
    };
    for (const ButtonBitPair& mapping : buttonBits)
    {
        if (SDL_GetGamepadButton(device, mapping.sdlButton))
            target.buttons = static_cast<uint16_t>(target.buttons | mapping.padBit);
    }

    const auto readAxis = [device](SDL_GamepadAxis axis) { return static_cast<int>(SDL_GetGamepadAxis(device, axis)); };
    // SDL counts downward as positive; -value - 1 flips that and keeps -32768..32767 inside itself.
    target.lx = static_cast<int16_t>(readAxis(SDL_GAMEPAD_AXIS_LEFTX));
    target.ly = static_cast<int16_t>(-1 - readAxis(SDL_GAMEPAD_AXIS_LEFTY));
    target.rx = static_cast<int16_t>(readAxis(SDL_GAMEPAD_AXIS_RIGHTX));
    target.ry = static_cast<int16_t>(-1 - readAxis(SDL_GAMEPAD_AXIS_RIGHTY));

    // Triggers arrive as 0..32767 and are scaled to a byte with integer math.
    const auto triggerToByte = [&readAxis](SDL_GamepadAxis trigger) -> uint8_t {
        const int axisValue = readAxis(trigger);
        if (axisValue <= 0) return 0;
        return static_cast<uint8_t>(axisValue * 255 / 32767);
    };
    target.lt = triggerToByte(SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
    target.rt = triggerToByte(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
}
