// SPDX-License-Identifier: GPL-3.0-or-later
// The layout of VPADStatus and what a GamePad that lies still answers follow Cemu (vpad.h, vpad.cpp).
#include "cafe_pad.h"

#include <mutex>

#include "cafe_legacy.h"
#include "cafe_threads.h"

namespace cafe
{
static std::mutex s_lock;
static PadState s_state;
static uint32 s_pressed;             // since the last look
static bool s_touched;               // the same; where: in s_state, the last place

void SetPad(const PadState& state)
{
    std::lock_guard lock(s_lock);
    const PadState before = s_state;
    s_state = state;
    if (!state.touched) s_state.touchX = before.touchX, s_state.touchY = before.touchY;
    // (only what is new: what is held is in s_state, and would be told once more after it was let go)
    s_pressed |= state.buttons & ~before.buttons;
    s_touched |= state.touched && !before.touched;
}
PadState TakePad()
{
    std::lock_guard lock(s_lock);
    PadState seen = s_state;
    seen.buttons |= s_pressed;
    seen.touched |= s_touched;
    s_pressed = 0;
    s_touched = false;
    return seen;
}
void ForgetPad()
{
    std::lock_guard lock(s_lock);
    s_pressed = 0;
    s_touched = false;
}
}

namespace vpad
{
namespace
{
struct Touch { uint16be x, y, touched, invalid; };
struct Status
{
    /* +0x00 */ uint32be hold, pressed, released;
    /* +0x0C */ float32be leftX, leftY, rightX, rightY;
    /* +0x1C */ float32be acceleration[3], accelerationLength, accelerationChange, tilt[2];
    /* +0x38 */ float32be turning[3], angle[3];
    /* +0x50 */ sint8 error;
    /* +0x51 */ uint8 unused1;
    /* +0x52 */ Touch touch, touchFiltered1, touchFiltered2;
    /* +0x6A */ uint8 unused2[2];
    /* +0x6C */ float32be direction[9];
    /* +0x90 */ uint8 headphones, unused3[3];
    /* +0x94 */ float32be magnet[3];
    /* +0xA0 */ uint8 volume, battery, microphone, volume2, unused4[8];
};
static_assert(sizeof(Status) == 0xAC);

constexpr uint32 kReadNothingNew = (uint32)-1, kReadNoPad = (uint32)-2;
constexpr uint64 kEachSample = Espresso::TIMER_CLOCK / 180;      // (the GamePad answers about 180 times a second)
constexpr float kStickAsButton = 0.5f;
constexpr float kTouchWidth = 3883, kTouchHeight = 3694, kTouchLeft = 92, kTouchTop = 254;   // the raw range (Cemu's numbers, vpad.cpp):
                                                                                             // only its being undone below counts
uint64 s_lastSample;
uint32 s_lastButtons;
float s_angle[3];                    // how far it was turned; no motion yet, so only what the game sets

uint32 Buttons(const cafe::PadState& pad)
{
    uint32 b = pad.buttons;
    const auto stick = [&](float x, float y, uint32 left, uint32 right, uint32 up, uint32 down) {
        if (x < -kStickAsButton) b |= left;
        if (x > kStickAsButton) b |= right;
        if (y > kStickAsButton) b |= up;
        if (y < -kStickAsButton) b |= down;
    };
    stick(pad.leftX, pad.leftY, 0x40000000, 0x20000000, 0x10000000, 0x08000000);
    stick(pad.rightX, pad.rightY, 0x04000000, 0x02000000, 0x01000000, 0x00800000);
    return b;
}

void VPADInit() {}
void VPADShutdown() {}
uint32 VPADRead(uint32 channel, Status* status, uint32 count, uint32be* error)
{
    if (error) *error = channel ? kReadNoPad : 0;
    if (!count) return 0;
    memset(status, 0, sizeof *status);
    status->touch.invalid = status->touchFiltered1.invalid = status->touchFiltered2.invalid = 3;
    if (channel)
    {
        status->error = -1;
        return 0;
    }
    const uint64 now = cafe::Ticks();
    if (now - s_lastSample < kEachSample)
    {
        if (error) *error = kReadNothingNew;
        return 0;
    }
    s_lastSample = now;
    const cafe::PadState pad = cafe::TakePad();
    const uint32 buttons = Buttons(pad);
    status->hold = buttons;
    status->pressed = buttons & ~s_lastButtons;
    status->released = s_lastButtons & ~buttons;
    s_lastButtons = buttons;
    status->leftX = pad.leftX;
    status->leftY = pad.leftY;
    status->rightX = pad.rightX;
    status->rightY = pad.rightY;
    if (pad.touched)
    {
        Touch touch;
        touch.x = (uint16)(kTouchLeft + pad.touchX * kTouchWidth);
        touch.y = (uint16)(kTouchTop + (1 - pad.touchY) * kTouchHeight);     // (counted from below)
        touch.touched = 1;
        touch.invalid = 0;
        status->touch = status->touchFiltered1 = status->touchFiltered2 = touch;
    }
    // lying still, its screen up
    status->acceleration[1] = -1.0f;
    status->accelerationLength = 1.0f;
    status->tilt[0] = 1.0f;
    for (int i = 0; i < 3; i++) status->angle[i] = s_angle[i];
    status->direction[0] = status->direction[4] = status->direction[8] = 1.0f;
    status->battery = 0xC0;                                                   // full
    status->volume = status->volume2 = 0xFF;
    return 1;
}
void VPADGetTPCalibratedPoint(uint32, Touch* into, const Touch* raw)
{
    // the raw point as one on the GamePad's picture as games count it
    const Touch from = *raw;
    const auto within = [](float v, float most) { return (uint16)std::clamp(v, 0.0f, most); };
    into->x = within(((float)(uint16)from.x - kTouchLeft) / kTouchWidth * 1280, 1279);
    into->y = within((1 - ((float)(uint16)from.y - kTouchTop) / kTouchHeight) * 720, 719);
    into->touched = from.touched;
    into->invalid = from.invalid;
}
void VPADGetTPCalibratedPointEx(uint32 channel, uint32, Touch* into, const Touch* raw) { VPADGetTPCalibratedPoint(channel, into, raw); }
void VPADSetTVMenuInvalid(uint32, bool) {}
uint32 VPADGetTVMenuStatus(uint32) { return 0; }
uint32 VPADControlMotor(uint32, const uint8*, uint8) { return 0; }
void VPADStopMotor(uint32) {}
void VPADSetGyroAngle(uint32 channel, float x, float y, float z)
{
    if (channel) return;
    s_angle[0] = x;
    s_angle[1] = y;
    s_angle[2] = z;
}
}

void Initialize()
{
    s_lastSample = 0;
    s_lastButtons = 0;
    cafe::ForgetPad();
    for (float& a : s_angle) a = 0;
    cafeExportRegister("vpad", VPADInit, 0);
    cafeExportRegister("vpad", VPADShutdown, 0);
    cafeExportRegister("vpad", VPADRead, 0);
    cafeExportRegister("vpad", VPADGetTPCalibratedPoint, 0);
    cafeExportRegister("vpad", VPADGetTPCalibratedPointEx, 0);
    cafeExportRegister("vpad", VPADSetTVMenuInvalid, 0);
    cafeExportRegister("vpad", VPADGetTVMenuStatus, 0);
    cafeExportRegister("vpad", VPADControlMotor, 0);
    cafeExportRegister("vpad", VPADStopMotor, 0);
    cafeExportRegister("vpad", VPADSetGyroAngle, 0);
}
}
