// SPDX-License-Identifier: GPL-2.0-or-later
// The emulated Wii Remote (motion.h): a PC controller, a Wii Remote mapping or the phone's
// sensors turned into the remote's tilt, swings, shakes and pointer, and written out as the
// WPADStatus sample games read.
#include "motion.h"
#include "../game.h"
#include "gamepad.h"
#include "wii_mapping.h"
#include "classic_mapping.h"
#include "../kernel/memory.h"
#include "../platform/window.h"
#include <algorithm>
#include <cmath>
#include <cstring>

#ifdef __ANDROID__
// The phone's accelerometer (g) and gyroscope (degrees per second); false while it has none
// to give (the Android glue defines it).
bool Android_Motion(float accel[3], float gyro[3]);
#endif

namespace
{
// The remote's button bits in WPADStatus (the SDK's values; the Nunchuk's C and Z share them).
enum : uint16_t
{
    REMOTE_DPAD_LEFT = 0x0001,
    REMOTE_DPAD_RIGHT = 0x0002,
    REMOTE_DPAD_DOWN = 0x0004,
    REMOTE_DPAD_UP = 0x0008,
    REMOTE_PLUS_KEY = 0x0010,
    REMOTE_TWO_KEY = 0x0100,
    REMOTE_ONE_KEY = 0x0200,
    REMOTE_TRIGGER_B = 0x0400,
    REMOTE_FACE_A = 0x0800,
    REMOTE_MINUS_KEY = 0x1000,
    REMOTE_NUNCHUK_Z = 0x2000,
    REMOTE_NUNCHUK_C = 0x4000,
    REMOTE_HOME_KEY = 0x8000,
};

// Accelerometer counts for 1 g.
constexpr int kGravity = 100;
constexpr float kPi = 3.14159265358979f;

// A short burst of acceleration: a swing of the remote or a shake of the Nunchuk.
struct Pulse
{
    float t = -1;                  // seconds since it started; below 0 when none is running
    float length = 0;              // seconds
    float x = 0, y = 0, z = 0;     // strongest acceleration, in g

    bool Idle() const { return t < 0; }
    void Start(float px, float py, float pz, float seconds)
    {
        t = 0;
        length = seconds;
        x = px; y = py; z = pz;
    }
    // How much of the peak acts now: a push forward, then a smaller pull back to rest.
    float Shape() const
    {
        if (t < 0 || length <= 0 || t > length) return 0.0f;
        float u = t / length;
        // (in float, in this order: the share of the lobe first, then times pi)
        if (u < 0.6f) return std::sin((u / 0.6f) * kPi);
        return -0.6f * std::sin(((u - 0.6f) / 0.4f) * kPi);
    }
    void Advance(float dt)
    {
        if (t < 0) return;
        t += dt;
        if (t > length) t = -1;
    }
};

// Everything one player's emulated remote remembers between samples.
struct Remote
{
    GamepadState pad, padOneUpdateAgo;
    Pulse swing, nunShake;
    float slashDir = 1;            // side the next sword slash or shake goes to (+1 / -1)
    float nunDir = 1;              // side of the next Nunchuk shake
    bool flickArmed = true;        // the right stick came back near the middle since the last flick
    float prevRt = 0;
    float xHeld = 0;               // how long X has been held, in s; keeps re-slashing while held
    float ptrX = 0.5f, ptrY = 0.5f;
    int mouseX = -1, mouseY = -1;  // window cursor position last seen
    float pitch = 0, roll = 0;     // radians
    bool mapped = false;
    WiiMapped map, prevMap;
    bool phone = false;            // the phone's sensors drive it (Android)
    float phoneAccel[3] = {};
};
Remote s_remotes[4];

float Clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }

// Moves the remote's pitch and roll part of the way to where they should be.
void EaseTilt(Remote& r, float targetPitch, float targetRoll, float dt)
{
    float ease = 1.0f - std::exp(-dt / 0.05f);
    r.pitch += (targetPitch - r.pitch) * ease;
    r.roll += (targetRoll - r.roll) * ease;
}

// A swing of the remote in the direction of the right stick at full strength.
void StickSwing(Remote& r, float rx, float ry, float mag)
{
    r.swing.Start(rx * 3.5f / mag, 0, ry * 3.5f / mag, 0.18f);
}

// A remote driven by its Wii Remote mapping.
void StepMapped(Remote& r, float dt)
{
    const WiiMapped& w = r.map;
    float s = std::sqrt(w.swingX * w.swingX + w.swingY * w.swingY + w.swingZ * w.swingZ);
    const WiiMapped& p = r.prevMap;
    float prevS = std::sqrt(p.swingX * p.swingX + p.swingY * p.swingY + p.swingZ * p.swingZ);
    if (s > 0.5f && prevS <= 0.5f) r.swing.Start(w.swingX * 3.5f / s, w.swingY * 3.5f / s, w.swingZ * 3.5f / s, 0.18f);
    if (w.shake && r.swing.Idle())
    {
        r.slashDir = -r.slashDir;
        r.swing.Start(3.0f * r.slashDir, 0, 1.5f, 0.2f);
    }
    if (w.nunShake && r.nunShake.Idle())
    {
        // shaken together with the remote: the same side, which games read as one shake
        r.nunDir = w.shake ? r.slashDir : -r.nunDir;
        r.nunShake.Start(-3.0f * r.nunDir, 0, -3.0f, 0.2f);
    }
    float most = (float)w.tiltMax * kPi / 180.0f;
    EaseTilt(r, w.tiltY * most, w.tiltX * most, dt);
    float speed = 0.9f * (float)w.pointSpeed / 100.0f;
    r.ptrX = Clamp01(r.ptrX + w.pointX * dt * speed);
    r.ptrY = Clamp01(r.ptrY - w.pointY * dt * speed);
    if (w.gyro && w.imuPoint)
    {
        float range = (float)std::max(10, w.imuRange);
        r.ptrX = Clamp01(r.ptrX + w.gyroYaw * dt / range);
        r.ptrY = Clamp01(r.ptrY - w.gyroPitch * dt / (0.75f * range));
    }
    if (w.recenter)
    {
        r.ptrX = 0.5f;
        r.ptrY = 0.5f;
    }
}

// The "sword" motion profile: buttons, triggers and the right stick as swings and shakes.
void StepSword(Remote& r, float dt)
{
    const GamepadState& pad = r.pad;
    const GamepadState& prev = r.padOneUpdateAgo;
    bool xNow = pad.buttons & PAD_X;
    bool xNew = xNow && !(prev.buttons & PAD_X);
    bool slash = xNew;
    if (xNow)
    {
        r.xHeld += dt;
        // held on: another slash every 0.22 s once the last one has finished
        if (!xNew && r.xHeld >= 0.22f && r.swing.Idle())
        {
            r.xHeld = 0;
            slash = true;
        }
    }
    else
    {
        r.xHeld = 0;
    }
    float mag = std::sqrt(pad.rx * pad.rx + pad.ry * pad.ry);
    if (slash)
    {
        if (mag > 0.5f)
            StickSwing(r, pad.rx, pad.ry, mag);
        else
        {
            r.slashDir = -r.slashDir;
            r.swing.Start(3.5f * r.slashDir, 0, 0, 0.18f);
        }
    }
    // a quick push of the right stick to its edge swings that way once
    if (mag > 0.85f && r.flickArmed)
    {
        r.flickArmed = false;
        StickSwing(r, pad.rx, pad.ry, mag);
    }
    else if (mag < 0.3f)
    {
        r.flickArmed = true;
    }
    if (pad.rt > 0.6f && r.prevRt <= 0.6f) r.swing.Start(0, 3.5f, 0, 0.2f);
    if (pad.lt > 0.6f && !(prev.lt > 0.6f)) r.swing.Start(0, -3.0f, 0, 0.2f);
    r.prevRt = pad.rt;
    if ((pad.buttons & PAD_Y) && !(prev.buttons & PAD_Y)) r.nunShake.Start(3.0f, 0, 3.0f, 0.2f);
}
}   // namespace

void Motion_Step(int chan, float dt)
{
    chan &= 3;
    Remote& r = s_remotes[chan];
    r.padOneUpdateAgo = r.pad;
    Gamepad_Poll(chan, r.pad);
    r.prevMap = r.map;
    r.mapped = WiiMapping_Read(chan, r.map);

    if (r.mapped) StepMapped(r, dt);

    bool classic = Motion_DeviceType(chan) == 2;
    bool builtIn = !r.mapped && !classic;
    if (builtIn)
    {
        const GameInfo* game = Game_Current();
        if (game && game->motionProfile && strcmp(game->motionProfile, "sword") == 0) StepSword(r, dt);
        // the right stick tilts the remote and moves its pointer
        float most = 85.0f * kPi / 180.0f;
        EaseTilt(r, -r.pad.ry * most, r.pad.rx * most, dt);
        r.ptrX = Clamp01(r.ptrX + r.pad.rx * dt * 0.9f);
        r.ptrY = Clamp01(r.ptrY - r.pad.ry * dt * 0.9f);
    }

    r.phone = false;
#ifdef __ANDROID__
    if (chan == 0 && builtIn)
    {
        float a[3] = {}, g[3] = {};
        r.phone = Android_Motion(a, g);
        if (r.phone)
        {
            // phone axes to the remote's: x stays, the screen's normal is forward, up is -y
            r.phoneAccel[0] = a[0];
            r.phoneAccel[1] = a[2];
            r.phoneAccel[2] = -a[1];
            r.ptrX = Clamp01(r.ptrX + g[1] * dt / 40.0f);
            r.ptrY = Clamp01(r.ptrY - g[0] * dt / 30.0f);
        }
    }
#endif

    // player 1's mouse in the game window aims the pointer once it moves
    if (chan == 0 && Window_Handle())
    {
        int mx, my;
        if (Window_Cursor(mx, my) && (mx != r.mouseX || my != r.mouseY))
        {
            r.mouseX = mx;
            r.mouseY = my;
            float u, v;
            if (Window_CursorInClient(mx, my, u, v))
            {
                r.ptrX = u;
                r.ptrY = v;
            }
        }
    }
    // an input script's absolute pointer wins
    if (r.pad.px >= 0) r.ptrX = r.pad.px;
    if (r.pad.py >= 0) r.ptrY = r.pad.py;

    r.swing.Advance(dt);
    r.nunShake.Advance(dt);
}

int Motion_GravityUnit(uint32_t)
{
    return kGravity;
}

// Games played with the Wii Remote held sideways and no Nunchuk (motion profile "sideways",
// Super Paper Mario): the D-pad then points the other way round (the remote's "up" is the
// screen's left) and there is no stick.
bool Motion_Sideways()
{
    const GameInfo* game = Game_Current();
    return game && strcmp(game->motionProfile, "sideways") == 0;
}

uint32_t Motion_DeviceType(int chan)
{
    switch (WiiExt_Choice(chan))
    {
    case WiiExtChoice::Nunchuk: return 1;
    case WiiExtChoice::Classic: return 2;
    case WiiExtChoice::None: return 0;
    default: return Motion_Sideways() ? 0 : 1;
    }
}

// Buttons of a sideways remote: the left stick and the D-pad give the direction on screen,
// turned into the remote's own D-pad (held sideways, D-pad on the left: screen up = remote
// right, screen right = remote down); the bindings' logical A/X/Y/B become 2/1/A/B (the usual
// layout of sideways games: 2 jumps, 1 acts), Start/Back +/-, the stick clicks 1/2.
static uint16_t SidewaysButtons(const GamepadState& p)
{
    bool up = (p.buttons & PAD_DPAD_UP) || p.ly > 0.5f, down = (p.buttons & PAD_DPAD_DOWN) || p.ly < -0.5f;
    bool left = (p.buttons & PAD_DPAD_LEFT) || p.lx < -0.5f, right = (p.buttons & PAD_DPAD_RIGHT) || p.lx > 0.5f;
    uint16_t b = 0;
    if (up) b |= REMOTE_DPAD_RIGHT;
    if (down) b |= REMOTE_DPAD_LEFT;
    if (left) b |= REMOTE_DPAD_UP;
    if (right) b |= REMOTE_DPAD_DOWN;
    if (p.buttons & PAD_A) b |= REMOTE_TWO_KEY;
    if (p.buttons & PAD_X) b |= REMOTE_ONE_KEY;
    if (p.buttons & PAD_Y) b |= REMOTE_FACE_A;
    if (p.buttons & PAD_B) b |= REMOTE_TRIGGER_B;
    if (p.buttons & PAD_START) b |= REMOTE_PLUS_KEY;
    if (p.buttons & PAD_BACK) b |= REMOTE_MINUS_KEY;
    if (p.buttons & PAD_HOME) b |= REMOTE_HOME_KEY;
    if (p.buttons & PAD_LTHUMB) b |= REMOTE_ONE_KEY;
    if (p.buttons & PAD_RTHUMB) b |= REMOTE_TWO_KEY;
    return b;
}

void Motion_FillStatus(int chan, uint32_t st, bool connected)
{
    chan &= 3;
    const Remote& r = s_remotes[chan];
    std::memset(GuestPtr(st), 0, 0x36);
    if (!connected)
    {
        Write8(st + 0x28, 253);    // no device
        Write8(st + 0x29, 0xFF);   // error: no controller (-1)
        return;
    }
    uint32_t type = Motion_DeviceType(chan);

    // buttons
    const GamepadState& pad = r.pad;
    uint16_t buttons = 0;
    struct Pair { uint16_t pad, wpad; };
    static const Pair kPairs[] = {
        { PAD_A, REMOTE_FACE_A }, { PAD_B, REMOTE_TRIGGER_B }, { PAD_RB, REMOTE_NUNCHUK_Z }, { PAD_LB, REMOTE_NUNCHUK_C },
        { PAD_START, REMOTE_PLUS_KEY }, { PAD_BACK, REMOTE_MINUS_KEY }, { PAD_HOME, REMOTE_HOME_KEY },
        { PAD_LTHUMB, REMOTE_ONE_KEY }, { PAD_RTHUMB, REMOTE_TWO_KEY },
        { PAD_DPAD_UP, REMOTE_DPAD_UP }, { PAD_DPAD_DOWN, REMOTE_DPAD_DOWN }, { PAD_DPAD_LEFT, REMOTE_DPAD_LEFT }, { PAD_DPAD_RIGHT, REMOTE_DPAD_RIGHT },
    };
    for (const Pair& p : kPairs)
        if (pad.buttons & p.pad) buttons |= p.wpad;
    if (Motion_Sideways()) buttons = SidewaysButtons(pad);
    if (type == 2) buttons = 0;   // the Classic Controller carries the buttons
    if (r.mapped) buttons = r.map.buttons;
    Write16(st + 0x00, buttons);

    // acceleration: gravity from the tilt, plus the running swing
    float k = r.swing.Shape();
    float up = std::cos(r.pitch);
    float acc[3] = {
        up * std::sin(r.roll) + r.swing.x * k,
        std::sin(r.pitch) + r.swing.y * k,
        up * std::cos(r.roll) + r.swing.z * k,
    };
    if (r.mapped && r.map.imu)
    {
        acc[0] = r.map.accelX;
        acc[1] = r.map.accelY;
        acc[2] = r.map.accelZ;
    }
    else if (r.phone)
    {
        acc[0] = r.phoneAccel[0] + r.swing.x * k;
        acc[1] = r.phoneAccel[1] + r.swing.y * k;
        acc[2] = r.phoneAccel[2] + r.swing.z * k;
    }
    for (int i = 0; i < 3; i++)
    {
        int counts = std::clamp((int)(acc[i] * kGravity), -511, 511);
        Write16(st + 0x02 + 2 * i, (uint16_t)(int16_t)counts);
    }

    // pointer: two dots 360 counts apart around the aimed spot, while the camera is on
    if (WPAD_PointerOn(chan))
    {
        int cx = (int)(512 + (0.5f - r.ptrX) * 460);
        int cy = (int)(486 + (0.5f - r.ptrY) * 452);
        for (int i = 0; i < 2; i++)
        {
            uint32_t dot = st + 0x08 + 8 * i;
            Write16(dot + 0, (uint16_t)(int16_t)(i == 0 ? cx - 180 : cx + 180));
            Write16(dot + 2, (uint16_t)(int16_t)cy);
            Write16(dot + 4, 3);
            Write8(dot + 6, (uint8_t)i);
        }
    }

    Write8(st + 0x28, (uint8_t)type);
    Write8(st + 0x29, 0);
    if (type == 2)
    {
        ClassicState cs;
        Classic_Read(chan, pad, cs);
        Classic_Write(st, cs);
        return;
    }
    if (type != 1) return;

    // Nunchuk: its own shake on top of 1 g along z, and its stick
    float nk = r.nunShake.Shape();
    Write16(st + 0x2A, (uint16_t)(int16_t)(int)(r.nunShake.x * nk * kGravity));
    Write16(st + 0x2C, 0);
    Write16(st + 0x2E, (uint16_t)(int16_t)(kGravity + (int)(r.nunShake.z * nk * kGravity)));
    float sx = r.mapped ? r.map.nunX : pad.lx;
    float sy = r.mapped ? r.map.nunY : pad.ly;
    auto stick = [](float v) { return (uint8_t)(int8_t)std::clamp((int)std::lround(v * 100.0f), -127, 127); };
    Write8(st + 0x30, stick(sx));
    Write8(st + 0x31, stick(sy));
}
