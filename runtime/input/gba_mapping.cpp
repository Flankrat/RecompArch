// SPDX-License-Identifier: GPL-3.0-or-later
// The integrated GBA's buttons (gba_mapping.h), as Dolphin's GBAPadEmu (GPL-2.0-or-later).
#include "gba_mapping.h"
#include "mapping.h"
#include "devices.h"
#include "gamepad.h"

namespace
{
// mGBA's key bits (mgba/internal/gba/input.h GBAKey)
enum : uint16_t
{
    KEY_A = 1 << 0, KEY_B = 1 << 1, KEY_SELECT = 1 << 2, KEY_START = 1 << 3, KEY_RIGHT = 1 << 4,
    KEY_LEFT = 1 << 5, KEY_UP = 1 << 6, KEY_DOWN = 1 << 7, KEY_R = 1 << 8, KEY_L = 1 << 9,
};

// Dolphin's keyboard defaults (GBAPad::LoadDefaults), and a PC controller laid out as a GBA
void Defaults(Mapping& m, int)
{
    const ControllerKind& k = GbaPad_Kind();
    auto set = [&](const char* key, const char* input) { m.bind[Mapping_Control(k, key)] = { input }; };
    if (m.device == "Keyboard")
    {
        set("b", "Z");
        set("a", "X");
        set("l", "Q");
        set("r", "W");
        set("select", "BACKSPACE");
        set("start", "ENTER");
        set("up", "T");
        set("down", "G");
        set("left", "F");
        set("right", "H");
        return;
    }
    set("b", "B");
    set("a", "A");
    set("l", "LB");
    set("r", "RB");
    set("select", "Back");
    set("start", "Start");
    set("up", "Up");
    set("down", "Down");
    set("left", "Left");
    set("right", "Right");
}
}   // namespace

const ControllerKind& GbaPad_Kind()
{
    static const ControllerKind k = {
        "GBA",
        "GBA (Integrated)",
        {
            { "B", "b", "Buttons" }, { "A", "a", "Buttons" }, { "L", "l", "Buttons" }, { "R", "r", "Buttons" },
            { "SELECT", "select", "Buttons" }, { "START", "start", "Buttons" },
            { "Up", "up", "D-Pad" }, { "Down", "down", "D-Pad" }, { "Left", "left", "D-Pad" }, { "Right", "right", "D-Pad" },
        },
        {},
        { { "Buttons" }, { "D-Pad" } },
        Defaults,
    };
    return k;
}

uint16_t GbaPad_Keys(int port)
{
    const ControllerKind& k = GbaPad_Kind();
    struct Key { const char* key; uint16_t bit; };
    static const Key kKeys[] = {
        { "a", KEY_A }, { "b", KEY_B }, { "select", KEY_SELECT }, { "start", KEY_START }, { "right", KEY_RIGHT },
        { "left", KEY_LEFT }, { "up", KEY_UP }, { "down", KEY_DOWN }, { "r", KEY_R }, { "l", KEY_L },
    };
    uint16_t keys = 0;
    const Mapping m = Mapping_InUse(k, port);
    if (m.custom && Mapping_InputActive())
    {
        // the port's own mapping
        Devices_Update();
        for (const Key& kk : kKeys)
            if (Mapping_Value(k, m, kk.key) > 0.5f) keys |= kk.bit;
        return keys;
    }
    // the port's PC controller as a GBA: its face buttons, shoulders, Back / Start, and the
    // D-pad or the left stick pushed past halfway (input scripts included)
    GamepadState pad;
    Gamepad_Poll(port, pad);
    struct Btn { uint16_t pad, key; };
    static const Btn kBtns[] = {
        { PAD_A, KEY_A }, { PAD_B, KEY_B }, { PAD_LB, KEY_L }, { PAD_RB, KEY_R }, { PAD_BACK, KEY_SELECT },
        { PAD_START, KEY_START }, { PAD_DPAD_UP, KEY_UP }, { PAD_DPAD_DOWN, KEY_DOWN }, { PAD_DPAD_LEFT, KEY_LEFT },
        { PAD_DPAD_RIGHT, KEY_RIGHT },
    };
    for (const Btn& b : kBtns)
        if (pad.buttons & b.pad) keys |= b.key;
    if (pad.lx < -0.5f) keys |= KEY_LEFT;
    if (pad.lx > 0.5f) keys |= KEY_RIGHT;
    if (pad.ly > 0.5f) keys |= KEY_UP;
    if (pad.ly < -0.5f) keys |= KEY_DOWN;
    return keys;
}
