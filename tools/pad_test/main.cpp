// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_pad_test: checks the GameCube controller status the PAD HLE hands the game
// (runtime/input/pad_status.cpp), byte by byte, for a few host gamepad states.
//   recomparch_pad_test        prints PASS/FAIL per check; exit code 1 if any failed
#include "input/pad_status.h"

#include <cstdio>

static int s_failed = 0;
#define CHECK(c) do { bool ok_ = (c); printf("%s %s\n", ok_ ? "PASS" : "FAIL", #c); if (!ok_) s_failed++; } while (0)

static uint16_t Buttons(const uint8_t* s) { return (uint16_t)(s[PADST_BUTTON] << 8 | s[PADST_BUTTON + 1]); }

int main()
{
    uint8_t s[PADST_SIZE];

    // empty port: zeros and "no controller"
    PadStatus_Fill(GamepadState{}, false, s);
    CHECK((int8_t)s[PADST_ERR] == GCPAD_ERR_NO_CONTROLLER);
    CHECK(Buttons(s) == 0 && s[PADST_STICK_X] == 0 && s[PADST_TRIGGER_L] == 0);

    // centred pad, nothing pressed
    GamepadState idle;
    idle.connected = true;
    PadStatus_Fill(idle, true, s);
    CHECK((int8_t)s[PADST_ERR] == GCPAD_ERR_NONE);
    CHECK(Buttons(s) == 0);
    CHECK((int8_t)s[PADST_STICK_X] == 0 && (int8_t)s[PADST_STICK_Y] == 0);

    // buttons by name, Start, RB = Z, D-pad; big-endian halfword
    GamepadState b = idle;
    b.buttons = PAD_A | PAD_B | PAD_X | PAD_Y | PAD_START | PAD_RB | PAD_DPAD_UP | PAD_DPAD_LEFT;
    PadStatus_Fill(b, true, s);
    CHECK(Buttons(s) == (GCPAD_A | GCPAD_B | GCPAD_X | GCPAD_Y | GCPAD_START | GCPAD_Z | GCPAD_UP | GCPAD_LEFT));
    CHECK(s[PADST_BUTTON] == 0x1F && s[PADST_BUTTON + 1] == 0x19);
    CHECK(s[PADST_ANALOG_A] == 0xFF && s[PADST_ANALOG_B] == 0xFF);
    // LB, Back and the stick clicks have no GameCube button
    b.buttons = PAD_LB | PAD_BACK | PAD_LTHUMB | PAD_RTHUMB;
    PadStatus_Fill(b, true, s);
    CHECK(Buttons(s) == 0);

    // sticks: full tilt is +-100, up is positive (as the host reports it)
    GamepadState st = idle;
    st.lx = 1.0f; st.ly = -1.0f; st.rx = -0.5f; st.ry = 0.25f;
    PadStatus_Fill(st, true, s);
    CHECK((int8_t)s[PADST_STICK_X] == 100 && (int8_t)s[PADST_STICK_Y] == -100);
    CHECK((int8_t)s[PADST_SUBSTICK_X] == -50 && (int8_t)s[PADST_SUBSTICK_Y] == 25);
    // out-of-range input is clamped, not wrapped
    st.lx = 3.0f; st.ly = -3.0f;
    PadStatus_Fill(st, true, s);
    CHECK((int8_t)s[PADST_STICK_X] == 127 && (int8_t)s[PADST_STICK_Y] == -128);

    // triggers: analog 0..255, digital L/R only past 90%
    GamepadState t = idle;
    t.lt = 0.5f; t.rt = 1.0f;
    PadStatus_Fill(t, true, s);
    CHECK(s[PADST_TRIGGER_L] == 128 && s[PADST_TRIGGER_R] == 255);
    CHECK(!(Buttons(s) & GCPAD_L) && (Buttons(s) & GCPAD_R));

    printf(s_failed ? "%d FAILED\n" : "ALL PASSED (0 failed)\n", s_failed);
    return s_failed ? 1 : 0;
}
