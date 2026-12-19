// SPDX-License-Identifier: GPL-3.0-or-later
// GameCube controller mappings (gc_mapping.h): the controller's controls, its defaults, and
// its PADStatus from a mapping.
#include "gc_mapping.h"
#include "mapping.h"
#include "devices.h"
#include "gamepad.h"
#include "pad_status.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace
{
// Dolphin's keyboard defaults for a GameCube controller (GCPadEmu LoadDefaults), and a PC
// controller laid out as the built-in mapping (pad_status.cpp)
void Defaults(Mapping& m, int)
{
    const ControllerKind& k = GcPad_Kind();
    auto set = [&](const char* key, const char* input) { m.bind[Mapping_Control(k, key)] = { input }; };
    if (m.device == "Keyboard")
    {
        set("a", "X");
        set("b", "Z");
        set("x", "C");
        set("y", "S");
        set("z", "D");
        set("start", "ENTER");
        set("dpad_up", "T");
        set("dpad_down", "G");
        set("dpad_left", "F");
        set("dpad_right", "H");
        set("main_up", "UP");
        set("main_down", "DOWN");
        set("main_left", "LEFT");
        set("main_right", "RIGHT");
        set("c_up", "I");
        set("c_down", "K");
        set("c_left", "J");
        set("c_right", "L");
        set("l", "Q");
        set("r", "W");
        return;
    }
    set("a", "A");
    set("b", "B");
    set("x", "X");
    set("y", "Y");
    set("z", "RB");
    set("start", "Start");
    set("dpad_up", "Up");
    set("dpad_down", "Down");
    set("dpad_left", "Left");
    set("dpad_right", "Right");
    set("main_up", "Left Y+");
    set("main_down", "Left Y-");
    set("main_left", "Left X-");
    set("main_right", "Left X+");
    set("c_up", "Right Y+");
    set("c_down", "Right Y-");
    set("c_left", "Right X-");
    set("c_right", "Right X+");
    set("l_analog", "LT");
    set("r_analog", "RT");
    // (digital L/R: the analog triggers pressed past trigger_click, as the built-in mapping)
}
}   // namespace

const ControllerKind& GcPad_Kind()
{
    static const ControllerKind k = {
        "GCPad",
        "GameCube Controller",
        {
            { "A", "a", "Buttons" }, { "B", "b", "Buttons" }, { "X", "x", "Buttons" }, { "Y", "y", "Buttons" },
            { "Z", "z", "Buttons" }, { "Start", "start", "Buttons" },
            { "Up", "dpad_up", "D-Pad" }, { "Down", "dpad_down", "D-Pad" }, { "Left", "dpad_left", "D-Pad" },
            { "Right", "dpad_right", "D-Pad" },
            { "Up", "main_up", "Main Stick" }, { "Down", "main_down", "Main Stick" }, { "Left", "main_left", "Main Stick" },
            { "Right", "main_right", "Main Stick" },
            { "Up", "c_up", "C-Stick" }, { "Down", "c_down", "C-Stick" }, { "Left", "c_left", "C-Stick" },
            { "Right", "c_right", "C-Stick" },
            { "L", "l", "Triggers" }, { "R", "r", "Triggers" }, { "L-Analog", "l_analog", "Triggers" },
            { "R-Analog", "r_analog", "Triggers" },
            // the GameCube Microphone's button, for the microphone in the slot with this port's
            // number (Dolphin's GCPad "Microphone" group; hw/exi.cpp)
            { "Button", "mic", "Microphone" },
        },
        {
            { "main_dead_zone", "Dead zone", 15, 0, 50, "Main Stick", "%d%%" },
            { "c_dead_zone", "Dead zone", 15, 0, 50, "C-Stick", "%d%%" },
            { "trigger_click", "L/R click at", 90, 50, 100, "Triggers", "%d%%" },
        },
        { { "Buttons", "D-Pad", "Triggers" }, { "Main Stick", "C-Stick", "Microphone" } },
        Defaults,
    };
    return k;
}

bool GcMapping_Override(int port, uint8_t out[12])
{
    const ControllerKind& k = GcPad_Kind();
    const Mapping& m = Mapping_InUse(k, port);
    if (!m.custom || !Mapping_InputActive()) return false;
    Devices_Update();
    struct Btn { const char* key; uint16_t bit; };
    static const Btn kButtons[] = {
        { "a", GCPAD_A }, { "b", GCPAD_B }, { "x", GCPAD_X }, { "y", GCPAD_Y }, { "z", GCPAD_Z }, { "start", GCPAD_START },
        { "dpad_up", GCPAD_UP }, { "dpad_down", GCPAD_DOWN }, { "dpad_left", GCPAD_LEFT }, { "dpad_right", GCPAD_RIGHT },
        { "l", GCPAD_L }, { "r", GCPAD_R },
    };
    uint16_t buttons = 0;
    for (const Btn& b : kButtons)
        if (Mapping_Value(k, m, b.key) > 0.5f) buttons |= b.bit;
    float l = Mapping_Value(k, m, "l_analog"), r = Mapping_Value(k, m, "r_analog");
    // a digital L/R press is the trigger at the end of its travel; an analog one clicks there too
    if (buttons & GCPAD_L) l = 1.0f;
    if (buttons & GCPAD_R) r = 1.0f;
    int click = Mapping_Setting(k, m, "trigger_click");
    if (l * 100.0f >= click) buttons |= GCPAD_L;
    if (r * 100.0f >= click) buttons |= GCPAD_R;
    float mx, my, cx, cy;
    Mapping_Stick(k, m, "Main Stick", Mapping_Setting(k, m, "main_dead_zone"), mx, my);
    Mapping_Stick(k, m, "C-Stick", Mapping_Setting(k, m, "c_dead_zone"), cx, cy);
    auto stick = [](float v) { return (uint8_t)(int8_t)std::clamp((int)std::lround(v * 100.0f), -128, 127); };
    auto trig = [](float v) { return (uint8_t)std::clamp((int)std::lround(v * 255.0f), 0, 255); };
    std::memset(out, 0, PADST_SIZE);
    out[PADST_BUTTON] = (uint8_t)(buttons >> 8);
    out[PADST_BUTTON + 1] = (uint8_t)buttons;
    out[PADST_STICK_X] = stick(mx);
    out[PADST_STICK_Y] = stick(my);
    out[PADST_SUBSTICK_X] = stick(cx);
    out[PADST_SUBSTICK_Y] = stick(cy);
    out[PADST_TRIGGER_L] = trig(l);
    out[PADST_TRIGGER_R] = trig(r);
    out[PADST_ANALOG_A] = (buttons & GCPAD_A) ? 0xFF : 0;
    out[PADST_ANALOG_B] = (buttons & GCPAD_B) ? 0xFF : 0;
    out[PADST_ERR] = (uint8_t)GCPAD_ERR_NONE;
    return true;
}

bool GcMapping_PortConnected(int port)
{
    return Mapping_InUse(GcPad_Kind(), port).custom || Gamepad_IsConnected(port);
}
