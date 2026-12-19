// SPDX-License-Identifier: GPL-3.0-or-later
// The Classic Controller (classic_mapping.h).
//
// WPAD_CL button bits: the Classic Controller's two button bytes (WiiBrew, "Classic
// Controller", data format 1: bytes 4 and 5, active low) as one 16-bit value, so they match
// both what a real controller sends and what games test.
#include "classic_mapping.h"
#include "gamepad.h"
#include "mapping.h"
#include "devices.h"
#include "wii_mapping.h"
#include "../kernel/memory.h"

#include <algorithm>
#include <cmath>

namespace
{
enum : uint16_t
{
    CL_UP = 0x0001, CL_LEFT = 0x0002, CL_ZR = 0x0004, CL_X = 0x0008, CL_A = 0x0010, CL_Y = 0x0020, CL_B = 0x0040,
    CL_ZL = 0x0080, CL_R = 0x0200, CL_PLUS = 0x0400, CL_HOME = 0x0800, CL_MINUS = 0x1000, CL_L = 0x2000,
    CL_DOWN = 0x4000, CL_RIGHT = 0x8000,
};

// A PC controller by position, as a Classic Controller Pro lies in the hands: the right face
// button is a, the bottom one b, the top one x, the left one y; bumpers ZL / ZR, triggers L / R
// (analog). The keyboard: Dolphin-like letters around the GameCube keyboard layout.
void Defaults(Mapping& m, int)
{
    const ControllerKind& k = Classic_Kind();
    auto set = [&](const char* key, const char* input) { m.bind[Mapping_Control(k, key)] = { input }; };
    if (m.device == "Keyboard")
    {
        set("a", "X");
        set("b", "Z");
        set("x", "C");
        set("y", "S");
        set("zl", "1");
        set("zr", "2");
        set("minus", "Q");
        set("plus", "E");
        set("home", "ENTER");
        set("dpad_up", "T");
        set("dpad_down", "G");
        set("dpad_left", "F");
        set("dpad_right", "H");
        set("l_up", "UP");
        set("l_down", "DOWN");
        set("l_left", "LEFT");
        set("l_right", "RIGHT");
        set("r_up", "I");
        set("r_down", "K");
        set("r_left", "J");
        set("r_right", "L");
        set("l", "A");
        set("r", "D");
        return;
    }
    set("a", "B");
    set("b", "A");
    set("x", "Y");
    set("y", "X");
    set("zl", "LB");
    set("zr", "RB");
    set("minus", "Back");
    set("plus", "Start");
    set("home", "Home");
    set("dpad_up", "Up");
    set("dpad_down", "Down");
    set("dpad_left", "Left");
    set("dpad_right", "Right");
    set("l_up", "Left Y+");
    set("l_down", "Left Y-");
    set("l_left", "Left X-");
    set("l_right", "Left X+");
    set("r_up", "Right Y+");
    set("r_down", "Right Y-");
    set("r_left", "Right X-");
    set("r_right", "Right X+");
    set("l_analog", "LT");
    set("r_analog", "RT");
}
}   // namespace

const ControllerKind& Classic_Kind()
{
    static const ControllerKind k = {
        "Classic",
        "Classic Controller",
        {
            { "a", "a", "Buttons" }, { "b", "b", "Buttons" }, { "x", "x", "Buttons" }, { "y", "y", "Buttons" },
            { "ZL", "zl", "Buttons" }, { "ZR", "zr", "Buttons" }, { "-", "minus", "Buttons" }, { "+", "plus", "Buttons" },
            { "Home", "home", "Buttons" },
            { "Up", "dpad_up", "D-Pad" }, { "Down", "dpad_down", "D-Pad" }, { "Left", "dpad_left", "D-Pad" },
            { "Right", "dpad_right", "D-Pad" },
            { "Up", "l_up", "Left Stick" }, { "Down", "l_down", "Left Stick" }, { "Left", "l_left", "Left Stick" },
            { "Right", "l_right", "Left Stick" },
            { "Up", "r_up", "Right Stick" }, { "Down", "r_down", "Right Stick" }, { "Left", "r_left", "Right Stick" },
            { "Right", "r_right", "Right Stick" },
            { "L", "l", "Triggers" }, { "R", "r", "Triggers" }, { "L-Analog", "l_analog", "Triggers" },
            { "R-Analog", "r_analog", "Triggers" },
        },
        {
            { "l_dead_zone", "Dead zone", 15, 0, 50, "Left Stick", "%d%%" },
            { "r_dead_zone", "Dead zone", 15, 0, 50, "Right Stick", "%d%%" },
            { "trigger_click", "L/R click at", 90, 50, 100, "Triggers", "%d%%" },
        },
        { { "Buttons", "D-Pad" }, { "Left Stick", "Right Stick" }, { "Triggers" } },
        Defaults,
    };
    return k;
}

WiiExtChoice WiiExt_Choice(int chan)
{
    const ControllerKind& k = Wiimote_Kind();
    int v = Mapping_Setting(k, Mapping_InUse(k, chan & 3), "extension");
    return (WiiExtChoice)std::clamp(v, 0, 3);
}

void Classic_Read(int chan, const GamepadState& p, ClassicState& out)
{
    out = ClassicState{};
    const ControllerKind& k = Classic_Kind();
    const Mapping& m = Mapping_InUse(k, chan & 3);
    if (m.custom && Mapping_InputActive())
    {
        Devices_Update();
        struct Btn { const char* key; uint16_t bit; };
        static const Btn kButtons[] = {
            { "a", CL_A }, { "b", CL_B }, { "x", CL_X }, { "y", CL_Y }, { "zl", CL_ZL }, { "zr", CL_ZR },
            { "minus", CL_MINUS }, { "plus", CL_PLUS }, { "home", CL_HOME }, { "dpad_up", CL_UP },
            { "dpad_down", CL_DOWN }, { "dpad_left", CL_LEFT }, { "dpad_right", CL_RIGHT },
            { "l", CL_L }, { "r", CL_R },
        };
        for (const Btn& b : kButtons)
            if (Mapping_Value(k, m, b.key) > 0.5f) out.buttons |= b.bit;
        Mapping_Stick(k, m, "Left Stick", Mapping_Setting(k, m, "l_dead_zone"), out.lx, out.ly);
        Mapping_Stick(k, m, "Right Stick", Mapping_Setting(k, m, "r_dead_zone"), out.rx, out.ry);
        out.lt = Mapping_Value(k, m, "l_analog");
        out.rt = Mapping_Value(k, m, "r_analog");
        // a digital L / R is the trigger at the end of its travel; an analog one clicks there
        if (out.buttons & CL_L) out.lt = 1.0f;
        if (out.buttons & CL_R) out.rt = 1.0f;
        int click = Mapping_Setting(k, m, "trigger_click");
        if (out.lt * 100.0f >= click) out.buttons |= CL_L;
        if (out.rt * 100.0f >= click) out.buttons |= CL_R;
        return;
    }
    // built-in: the PC controller by position (as Defaults)
    struct Pb { uint16_t pad, cl; };
    static const Pb kPad[] = {
        { PAD_B, CL_A }, { PAD_A, CL_B }, { PAD_Y, CL_X }, { PAD_X, CL_Y }, { PAD_LB, CL_ZL }, { PAD_RB, CL_ZR },
        { PAD_BACK, CL_MINUS }, { PAD_START, CL_PLUS }, { PAD_HOME, CL_HOME }, { PAD_DPAD_UP, CL_UP },
        { PAD_DPAD_DOWN, CL_DOWN }, { PAD_DPAD_LEFT, CL_LEFT }, { PAD_DPAD_RIGHT, CL_RIGHT },
    };
    for (const Pb& b : kPad)
        if (p.buttons & b.pad) out.buttons |= b.cl;
    out.lx = p.lx;
    out.ly = p.ly;
    out.rx = p.rx;
    out.ry = p.ry;
    out.lt = p.lt;
    out.rt = p.rt;
    if (out.lt >= 0.9f) out.buttons |= CL_L;
    if (out.rt >= 0.9f) out.buttons |= CL_R;
}

void Classic_Write(uint32_t st, const ClassicState& c)
{
    // sticks: a real controller's full throw is about +-440 of the SDK's +-512 range (6-bit
    // left / 5-bit right stick values scaled to 10 bits around the middle); triggers 5-bit
    // scaled to 8 (0..248)
    auto stick = [](float v) { return (uint16_t)(int16_t)std::clamp((int)std::lround(v * 440.0f), -512, 511); };
    auto trig = [](float v) { return (uint8_t)std::clamp((int)std::lround(v * 248.0f), 0, 255); };
    Write16(st + 0x2A, c.buttons);
    Write16(st + 0x2C, stick(c.lx));
    Write16(st + 0x2E, stick(c.ly));
    Write16(st + 0x30, stick(c.rx));
    Write16(st + 0x32, stick(c.ry));
    Write8(st + 0x34, trig(c.lt));
    Write8(st + 0x35, trig(c.rt));
}
