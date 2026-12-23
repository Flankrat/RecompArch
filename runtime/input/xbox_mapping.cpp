// SPDX-License-Identifier: GPL-3.0-or-later
// Xbox controller mappings (xbox_mapping.h): the controller's controls, its defaults, and its
// state from a mapping.
#include "xbox_mapping.h"
#include "mapping.h"
#include "devices.h"
#include "gamepad.h"
#include "../config.h"
#include "../platform/input.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace
{
// A PC controller: every control to the same one (an Xbox controller's layout is the PC
// controllers' own). The keyboard: the GameCube controller's keys where the two have the same
// control (Dolphin's GCPad defaults), the rest next to them.
void Defaults(Mapping& m, int)
{
    const ControllerKind& k = XboxPad_Kind();
    auto set = [&](const char* key, const char* input) { m.bind[Mapping_Control(k, key)] = { input }; };
    if (m.device == "Keyboard")
    {
        set("a", "X");
        set("b", "Z");
        set("x", "C");
        set("y", "S");
        set("lb", "Q");
        set("rb", "W");
        set("back", "BACKSPACE");
        set("start", "ENTER");
        set("ls", "V");
        set("rs", "B");
        set("dpad_up", "T");
        set("dpad_down", "G");
        set("dpad_left", "F");
        set("dpad_right", "H");
        set("left_up", "UP");
        set("left_down", "DOWN");
        set("left_left", "LEFT");
        set("left_right", "RIGHT");
        set("right_up", "I");
        set("right_down", "K");
        set("right_left", "J");
        set("right_right", "L");
        set("lt", "A");
        set("rt", "D");
        return;
    }
    set("a", "A");
    set("b", "B");
    set("x", "X");
    set("y", "Y");
    set("lb", "LB");
    set("rb", "RB");
    set("back", "Back");
    set("start", "Start");
    set("guide", "Home");
    set("ls", "LS");
    set("rs", "RS");
    set("dpad_up", "Up");
    set("dpad_down", "Down");
    set("dpad_left", "Left");
    set("dpad_right", "Right");
    set("left_up", "Left Y+");
    set("left_down", "Left Y-");
    set("left_left", "Left X-");
    set("left_right", "Left X+");
    set("right_up", "Right Y+");
    set("right_down", "Right Y-");
    set("right_left", "Right X-");
    set("right_right", "Right X+");
    set("lt", "LT");
    set("rt", "RT");
}

int16_t Axis(float v) { return (int16_t)std::clamp((int)std::lround(v * 32767.0f), -32768, 32767); }
uint8_t Trigger(float v) { return (uint8_t)std::clamp((int)std::lround(v * 255.0f), 0, 255); }

// "Pad 3" -> 2; -1 for any other device
int PadSlot(const std::string& device)
{
    if (device.size() == 5 && device.rfind("Pad ", 0) == 0 && device[4] >= '1' && device[4] <= '4') return device[4] - '1';
    return -1;
}
}   // namespace

const ControllerKind& XboxPad_Kind()
{
    static const ControllerKind k = {
        "XboxPad",
        "Xbox Controller",
        {
            { "A", "a", "Buttons" }, { "B", "b", "Buttons" }, { "X", "x", "Buttons" }, { "Y", "y", "Buttons" },
            // (the original Xbox's Black and White buttons: its program reads them from these)
            { "LB (Xbox: Black)", "lb", "Buttons" }, { "RB (Xbox: White)", "rb", "Buttons" },
            { "Back", "back", "Buttons" }, { "Start", "start", "Buttons" }, { "Guide", "guide", "Buttons" },
            { "Left Stick Press", "ls", "Buttons" }, { "Right Stick Press", "rs", "Buttons" },
            { "Up", "dpad_up", "D-Pad" }, { "Down", "dpad_down", "D-Pad" }, { "Left", "dpad_left", "D-Pad" },
            { "Right", "dpad_right", "D-Pad" },
            { "Up", "left_up", "Left Stick" }, { "Down", "left_down", "Left Stick" }, { "Left", "left_left", "Left Stick" },
            { "Right", "left_right", "Left Stick" },
            { "Up", "right_up", "Right Stick" }, { "Down", "right_down", "Right Stick" },
            { "Left", "right_left", "Right Stick" }, { "Right", "right_right", "Right Stick" },
            { "LT", "lt", "Triggers" }, { "RT", "rt", "Triggers" },
        },
        {
            // (none by default: Xbox games have their own dead zones, as on the console)
            { "left_dead_zone", "Dead zone", 0, 0, 50, "Left Stick", "%d%%" },
            { "right_dead_zone", "Dead zone", 0, 0, 50, "Right Stick", "%d%%" },
        },
        { { "Buttons", "D-Pad", "Triggers" }, { "Left Stick", "Right Stick" } },
        Defaults,
    };
    return k;
}

XboxPadState XboxMapping_Read(int port)
{
    XboxPadState s;
    port &= 3;
    const ControllerKind& k = XboxPad_Kind();
    const Mapping m = Mapping_InUse(k, port);   // (a copy: the hub may reload the mappings)
    Devices_Update();
    if (!m.custom)
    {
        // the player slot's PC controller as it is (None: the game sees no controller)
        if (g_config.controllerType[port] == 4) return s;
        PadState p;
        if (!Pad_Read(port, p)) return s;
        s.connected = true;
        s.buttons = p.buttons;
        s.lt = p.lt;
        s.rt = p.rt;
        s.lx = p.lx;
        s.ly = p.ly;
        s.rx = p.rx;
        s.ry = p.ry;
        return s;
    }
    struct Btn { const char* key; uint16_t bit; };
    static const Btn kButtons[] = {
        { "a", PAD_A }, { "b", PAD_B }, { "x", PAD_X }, { "y", PAD_Y }, { "lb", PAD_LB }, { "rb", PAD_RB },
        { "back", PAD_BACK }, { "start", PAD_START }, { "guide", PAD_HOME }, { "ls", PAD_LTHUMB }, { "rs", PAD_RTHUMB },
        { "dpad_up", PAD_DPAD_UP }, { "dpad_down", PAD_DPAD_DOWN }, { "dpad_left", PAD_DPAD_LEFT },
        { "dpad_right", PAD_DPAD_RIGHT },
    };
    s.connected = true;
    for (const Btn& b : kButtons)
        if (Mapping_Value(k, m, b.key) > 0.5f) s.buttons |= b.bit;
    float x, y;
    Mapping_Stick(k, m, "Left Stick", Mapping_Setting(k, m, "left_dead_zone"), x, y);
    s.lx = Axis(x);
    s.ly = Axis(y);
    Mapping_Stick(k, m, "Right Stick", Mapping_Setting(k, m, "right_dead_zone"), x, y);
    s.rx = Axis(x);
    s.ry = Axis(y);
    s.lt = Trigger(Mapping_Value(k, m, "lt"));
    s.rt = Trigger(Mapping_Value(k, m, "rt"));
    return s;
}

void XboxMapping_Rumble(int port, uint16_t low, uint16_t high)
{
    port &= 3;
    if (!g_config.rumble) low = high = 0;
    const Mapping m = Mapping_InUse(XboxPad_Kind(), port);
    int slot = m.custom ? PadSlot(m.device) : port;
    if (slot >= 0) Pad_SetRumble(slot, Gamepad_RumbleStrength(low), Gamepad_RumbleStrength(high));
}
