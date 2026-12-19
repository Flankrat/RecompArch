// SPDX-License-Identifier: GPL-3.0-or-later
#include "pad_status.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace
{
// stick: -1..1 -> the SDK's signed range (about +-100 at full tilt on a real controller)
int8_t Stick(float v) { return (int8_t)std::clamp((int)std::lround(v * 100.0f), -128, 127); }
// trigger: 0..1 -> 0..255
uint8_t Trigger(float v) { return (uint8_t)std::clamp((int)std::lround(v * 255.0f), 0, 255); }
}   // namespace

void PadStatus_Fill(const GamepadState& pad, bool connected, uint8_t out[PADST_SIZE])
{
    std::memset(out, 0, PADST_SIZE);
    if (!connected)
    {
        out[PADST_ERR] = (uint8_t)GCPAD_ERR_NO_CONTROLLER;
        return;
    }
    // host buttons -> GameCube buttons
    struct Map { uint16_t host, gc; };
    static const Map kMap[] = {
        { PAD_A, GCPAD_A }, { PAD_B, GCPAD_B }, { PAD_X, GCPAD_X }, { PAD_Y, GCPAD_Y },
        { PAD_START, GCPAD_START }, { PAD_RB, GCPAD_Z },
        { PAD_DPAD_LEFT, GCPAD_LEFT }, { PAD_DPAD_RIGHT, GCPAD_RIGHT },
        { PAD_DPAD_DOWN, GCPAD_DOWN }, { PAD_DPAD_UP, GCPAD_UP },
    };
    uint16_t buttons = 0;
    for (const Map& m : kMap)
        if (pad.buttons & m.host) buttons |= m.gc;
    // the triggers also click at the end of their travel
    if (pad.lt > 0.9f) buttons |= GCPAD_L;
    if (pad.rt > 0.9f) buttons |= GCPAD_R;
    out[PADST_BUTTON] = (uint8_t)(buttons >> 8);   // big-endian
    out[PADST_BUTTON + 1] = (uint8_t)buttons;
    out[PADST_STICK_X] = (uint8_t)Stick(pad.lx);
    out[PADST_STICK_Y] = (uint8_t)Stick(pad.ly);
    out[PADST_SUBSTICK_X] = (uint8_t)Stick(pad.rx);
    out[PADST_SUBSTICK_Y] = (uint8_t)Stick(pad.ry);
    out[PADST_TRIGGER_L] = Trigger(pad.lt);
    out[PADST_TRIGGER_R] = Trigger(pad.rt);
    // the analog A/B pressure that some controllers report: full when pressed
    out[PADST_ANALOG_A] = (buttons & GCPAD_A) ? 0xFF : 0;
    out[PADST_ANALOG_B] = (buttons & GCPAD_B) ? 0xFF : 0;
    out[PADST_ERR] = (uint8_t)GCPAD_ERR_NONE;
}
