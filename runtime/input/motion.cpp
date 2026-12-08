// SPDX-License-Identifier: GPL-2.0-only
// Gamepad -> Wii Remote/Nunchuk sample synthesis.
//
// Accelerometer convention (raw WPAD axes, counts): at rest, Wii Remote pointing at
// the screen with the buttons up reads (0, 0, +G). Sword swings are produced as
// short acceleration pulses so the game's own motion detection recognises them.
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

namespace
{
constexpr int G = 100;   // counts per 1 g (matches the reported gravity unit)

enum : uint16_t
{
    WPB_LEFT = 0x0001, WPB_RIGHT = 0x0002, WPB_DOWN = 0x0004, WPB_UP = 0x0008, WPB_PLUS = 0x0010,
    WPB_TWO = 0x0100, WPB_ONE = 0x0200, WPB_B = 0x0400, WPB_A = 0x0800, WPB_MINUS = 0x1000,
    WPB_Z = 0x2000, WPB_C = 0x4000, WPB_HOME = 0x8000,
};

struct Pulse
{
    float t = -1.0f;        // time since start (s), <0 = inactive
    float dur = 0.0f;
    float ax = 0, ay = 0, az = 0;   // peak acceleration (g)
};

struct State
{
    GamepadState pad;
    GamepadState prevPad;
    Pulse remote;
    Pulse nunchuk;
    int lastSlashDir = 1;
    int nunSlashDir = 1;     // the Nunchuk shake's, the same way (Motion_Step)
    bool rstickArmed = true;
    float rtPrev = 0.0f;
    float xHeld = 0.0f;     // seconds X has been held (auto-repeat slashes)
    float ptrX = 0.5f, ptrY = 0.5f;   // pointer position 0..1 (right stick / mouse)
    int lastMouseX = -1, lastMouseY = -1;
    float pitch = 0.0f, roll = 0.0f;   // Remote tilt (radians, forward / right), follows the right stick
    // a remote the player mapped (Options > Controllers, wii_mapping.h): what it does now,
    // and whether a swing / shake was already under way last step (a new one starts a pulse)
    bool mapped = false;
    WiiMapped wm, prevWm;
    // the phone's motion sensors (Android, the app's Motion controls) for player 1's remote
    // without a mapping: what its accelerometer reads, in the remote's axes
    bool phone = false;
    float phoneAccel[3] = {};
};

State s_state[4];

void StartPulse(Pulse& p, float ax, float ay, float az, float dur)
{
    p.t = 0.0f;
    p.dur = dur;
    p.ax = ax;
    p.ay = ay;
    p.az = az;
}

// Smooth out-and-back profile: positive lobe then a smaller negative lobe
float PulseShape(const Pulse& p)
{
    if (p.t < 0.0f || p.t > p.dur) return 0.0f;
    float u = p.t / p.dur;
    if (u < 0.6f) return std::sin(u / 0.6f * 3.14159265f);
    return -0.6f * std::sin((u - 0.6f) / 0.4f * 3.14159265f);
}
}   // namespace

void Motion_Step(int chan, float dt)
{
    State& s = s_state[chan & 3];
    s.prevPad = s.pad;
    Gamepad_Poll(chan, s.pad);
    const GamepadState& p = s.pad;

    // a mapped remote: its swing, shake, tilt and pointer come from its mapping (the built-in
    // sword gestures and right-stick tilt below are for remotes without one)
    s.prevWm = s.wm;
    s.mapped = WiiMapping_Read(chan, s.wm);
    if (s.mapped)
    {
        const WiiMapped& w = s.wm;
        // a swing: an acceleration pulse in the direction held, when it starts
        float sw = std::sqrt(w.swingX * w.swingX + w.swingY * w.swingY + w.swingZ * w.swingZ);
        float prevSw = std::sqrt(s.prevWm.swingX * s.prevWm.swingX + s.prevWm.swingY * s.prevWm.swingY +
                                 s.prevWm.swingZ * s.prevWm.swingZ);
        if (sw > 0.5f && prevSw <= 0.5f)
            StartPulse(s.remote, w.swingX * 3.5f / sw, w.swingY * 3.5f / sw, w.swingZ * 3.5f / sw, 0.18f);
        // a shake: side to side pulses while it is held (one every 0.2 s)
        if (w.shake && s.remote.t < 0.0f)
        {
            s.lastSlashDir = -s.lastSlashDir;
            StartPulse(s.remote, 3.0f * s.lastSlashDir, 0.0f, 1.5f, 0.2f);
        }
        // the Nunchuk's shake goes the opposite way to the remote's (Dolphin's Nunchuk: its Shake
        // has a negative intensity "so shake is opposite that of wiimote", which Donkey Kong
        // Country Returns needs to see a shake of both as one); alternating like the remote's,
        // in step with it while both are shaken
        if (w.nunShake && s.nunchuk.t < 0.0f)
        {
            s.nunSlashDir = w.shake ? s.lastSlashDir : -s.nunSlashDir;
            StartPulse(s.nunchuk, -3.0f * s.nunSlashDir, 0.0f, -3.0f, 0.2f);
        }
        // tilt towards what is held, eased as the built-in tilt
        float maxTilt = w.tiltMax * 3.14159265f / 180.0f;
        float ease = 1.0f - std::exp(-dt / 0.05f);
        s.pitch += (w.tiltY * maxTilt - s.pitch) * ease;
        s.roll += (w.tiltX * maxTilt - s.roll) * ease;
        // the pointer moves with the Point controls (the mouse below still takes over)
        float speed = 0.9f * w.pointSpeed / 100.0f;
        s.ptrX = std::clamp(s.ptrX + w.pointX * dt * speed, 0.0f, 1.0f);
        s.ptrY = std::clamp(s.ptrY - w.pointY * dt * speed, 0.0f, 1.0f);
        // real motion (a DSU controller in the IMU groups): its gyroscope aims the pointer, as
        // Dolphin's IMU Point: turning the controller by imuRange degrees crosses the screen
        // (vertically 3/4 of that, the screen's shape); Recenter puts it back in the middle
        if (w.gyro && w.imuPoint)
        {
            float range = (float)std::max(10, w.imuRange);
            s.ptrX = std::clamp(s.ptrX + w.gyroYaw * dt / range, 0.0f, 1.0f);
            s.ptrY = std::clamp(s.ptrY - w.gyroPitch * dt / (range * 0.75f), 0.0f, 1.0f);
        }
        if (w.recenter) s.ptrX = s.ptrY = 0.5f;
    }

    // Sword gestures as acceleration pulses, for games with the "sword" motion profile
    // (recipes/<console>/<game>/recipe.json, Black Knight); other games get only tilt and the pointer
    const GameInfo* game = Game_Current();
    // (a Classic Controller takes the whole PC controller: no gestures, tilt or stick pointer)
    bool classic = Motion_DeviceType(chan) == 2;
    if (!s.mapped && !classic && game && strcmp(game->motionProfile, "sword") == 0)
    {
        // X: slash, alternating direction, or follow the right stick if it is held
        bool xPressed = (p.buttons & PAD_X) && !(s.prevPad.buttons & PAD_X);
        // holding X keeps slashing (one swing every 0.22 s after the first)
        if (p.buttons & PAD_X)
        {
            s.xHeld += dt;
            if (!xPressed && s.xHeld >= 0.22f && s.remote.t < 0.0f)
            {
                s.xHeld = 0.0f;
                xPressed = true;
            }
        }
        else
            s.xHeld = 0.0f;
        float rmag = std::sqrt(p.rx * p.rx + p.ry * p.ry);
        if (xPressed)
        {
            if (rmag > 0.5f)
                StartPulse(s.remote, p.rx * 3.5f / rmag, 0.0f, p.ry * 3.5f / rmag, 0.18f);
            else
            {
                s.lastSlashDir = -s.lastSlashDir;
                StartPulse(s.remote, 3.5f * s.lastSlashDir, 0.0f, 0.0f, 0.18f);
            }
        }
        // Right stick flick: directional slash
        if (rmag > 0.85f && s.rstickArmed)
        {
            s.rstickArmed = false;
            StartPulse(s.remote, p.rx * 3.5f / rmag, 0.0f, p.ry * 3.5f / rmag, 0.18f);
        }
        if (rmag < 0.3f) s.rstickArmed = true;
        // Right trigger: thrust forward; left trigger: pull back
        if (p.rt > 0.6f && s.rtPrev <= 0.6f) StartPulse(s.remote, 0.0f, 3.5f, 0.0f, 0.2f);
        if (p.lt > 0.6f && !(s.prevPad.lt > 0.6f)) StartPulse(s.remote, 0.0f, -3.0f, 0.0f, 0.2f);
        s.rtPrev = p.rt;
        // Y: shake the Nunchuk
        if ((p.buttons & PAD_Y) && !(s.prevPad.buttons & PAD_Y)) StartPulse(s.nunchuk, 3.0f, 0.0f, 3.0f, 0.2f);
    }

    // Right stick held: tilt the Remote (like Dolphin's Tilt input: up to 85 degrees,
    // eased towards the stick so it does not snap); levels out when released.
    // Same directions as the usual Dolphin profile: stick down tilts forward.
    if (!s.mapped && !classic)
    {
        constexpr float kMaxTilt = 85.0f * 3.14159265f / 180.0f;
        float ease = 1.0f - std::exp(-dt / 0.05f);
        s.pitch += (-p.ry * kMaxTilt - s.pitch) * ease;
        s.roll += (p.rx * kMaxTilt - s.roll) * ease;

        // Pointer: the right stick moves it; moving the mouse inside the window takes over.
        s.ptrX = std::clamp(s.ptrX + p.rx * dt * 0.9f, 0.0f, 1.0f);
        s.ptrY = std::clamp(s.ptrY - p.ry * dt * 0.9f, 0.0f, 1.0f);
    }
#ifdef __ANDROID__
    // the phone as the remote (the app's Motion controls): its gravity and swings, and its
    // gyroscope aiming the pointer as a mapped DSU controller's does (40 degrees across)
    s.phone = false;
    if (chan == 0 && !s.mapped && !classic)
    {
        bool Android_Motion(float accel[3], float gyro[3]);
        float a[3], g[3];
        if (Android_Motion(a, g))
        {
            // (a DSU controller's axes, as wii_mapping.cpp reads them: left = +x, forward = +z,
            // up = -y)
            s.phone = true;
            s.phoneAccel[0] = a[0];
            s.phoneAccel[1] = a[2];
            s.phoneAccel[2] = -a[1];
            constexpr float kRange = 40.0f;
            s.ptrX = std::clamp(s.ptrX + g[1] * dt / kRange, 0.0f, 1.0f);
            s.ptrY = std::clamp(s.ptrY - g[0] * dt / (kRange * 0.75f), 0.0f, 1.0f);
        }
    }
#endif
    if (chan == 0)
    {
        int mx, my;
        if (Window_Handle() && Window_Cursor(mx, my) && (mx != s.lastMouseX || my != s.lastMouseY))
        {
            s.lastMouseX = mx;
            s.lastMouseY = my;
            float u, v;
            if (Window_CursorInClient(mx, my, u, v))
            {
                s.ptrX = u;
                s.ptrY = v;
            }
        }
    }
    if (p.px >= 0) s.ptrX = p.px;
    if (p.py >= 0) s.ptrY = p.py;

    if (s.remote.t >= 0.0f) { s.remote.t += dt; if (s.remote.t > s.remote.dur) s.remote.t = -1.0f; }
    if (s.nunchuk.t >= 0.0f) { s.nunchuk.t += dt; if (s.nunchuk.t > s.nunchuk.dur) s.nunchuk.t = -1.0f; }
}

int Motion_GravityUnit(uint32_t) { return G; }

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
    if (up) b |= WPB_RIGHT;
    if (down) b |= WPB_LEFT;
    if (left) b |= WPB_UP;
    if (right) b |= WPB_DOWN;
    if (p.buttons & PAD_A) b |= WPB_TWO;
    if (p.buttons & PAD_X) b |= WPB_ONE;
    if (p.buttons & PAD_Y) b |= WPB_A;
    if (p.buttons & PAD_B) b |= WPB_B;
    if (p.buttons & PAD_START) b |= WPB_PLUS;
    if (p.buttons & PAD_BACK) b |= WPB_MINUS;
    if (p.buttons & PAD_HOME) b |= WPB_HOME;
    if (p.buttons & PAD_LTHUMB) b |= WPB_ONE;
    if (p.buttons & PAD_RTHUMB) b |= WPB_TWO;
    return b;
}

void Motion_FillStatus(int chan, uint32_t st, bool connected)
{
    State& s = s_state[chan & 3];
    const GamepadState& p = s.pad;
    memset(GuestPtr(st), 0, 0x36);
    if (!connected)
    {
        Write8(st + 0x28, 253);
        Write8(st + 0x29, (uint8_t)-1);
        return;
    }
    uint16_t b = 0;
    if (p.buttons & PAD_A) b |= WPB_A;
    if (p.buttons & PAD_B) b |= WPB_B;
    if (p.buttons & PAD_RB) b |= WPB_Z;
    if (p.buttons & PAD_LB) b |= WPB_C;
    if (p.buttons & PAD_START) b |= WPB_PLUS;
    if (p.buttons & PAD_BACK) b |= WPB_MINUS;
    if (p.buttons & PAD_HOME) b |= WPB_HOME;
    if (p.buttons & PAD_LTHUMB) b |= WPB_ONE;
    if (p.buttons & PAD_RTHUMB) b |= WPB_TWO;
    if (p.buttons & PAD_DPAD_UP) b |= WPB_UP;
    if (p.buttons & PAD_DPAD_DOWN) b |= WPB_DOWN;
    if (p.buttons & PAD_DPAD_LEFT) b |= WPB_LEFT;
    if (p.buttons & PAD_DPAD_RIGHT) b |= WPB_RIGHT;
    bool sideways = Motion_Sideways();
    uint32_t dev = Motion_DeviceType(chan);
    if (sideways) b = SidewaysButtons(p);
    // a Classic Controller takes the PC controller's buttons (the remote's own stay unpressed)
    if (dev == 2) b = 0;
    // a mapped remote: its own buttons (already the remote's: a sideways game's D-pad is the
    // remote's D-pad, as on Dolphin)
    if (s.mapped) b = s.wm.buttons;
    Write16(st + 0x00, b);

    // gravity as seen by the tilted Remote (as Dolphin computes it): forward tilt moves
    // it into +Y, a roll to the right into +X
    float up = std::cos(s.pitch);
    float gx = up * std::sin(s.roll), gy = std::sin(s.pitch), gz = up * std::cos(s.roll);
    float k = PulseShape(s.remote);
    int ax = (int)((gx + s.remote.ax * k) * G);
    int ay = (int)((gy + s.remote.ay * k) * G);
    int az = (int)((gz + s.remote.az * k) * G);
    // a real accelerometer (a DSU controller in the remote's IMU Accelerometer group): what it
    // reads, gravity and swings included, instead of the made-up tilt and pulses
    if (s.mapped && s.wm.imu)
    {
        ax = (int)(s.wm.accelX * G);
        ay = (int)(s.wm.accelY * G);
        az = (int)(s.wm.accelZ * G);
    }
    else if (s.phone)
    {
        // (the made-up swing pulses still add on: the sword buttons keep working)
        ax = (int)((s.phoneAccel[0] + s.remote.ax * k) * G);
        ay = (int)((s.phoneAccel[1] + s.remote.ay * k) * G);
        az = (int)((s.phoneAccel[2] + s.remote.az * k) * G);
    }
    Write16(st + 0x02, (uint16_t)(int16_t)std::clamp(ax, -511, 511));
    Write16(st + 0x04, (uint16_t)(int16_t)std::clamp(ay, -511, 511));
    Write16(st + 0x06, (uint16_t)(int16_t)std::clamp(az, -511, 511));

    // IR: two sensor bar dots. The mouse (inside the window) aims the pointer;
    // the camera sees the bar move opposite to where the remote points.
    float px = s.ptrX, py = s.ptrY;
    // Dot spacing sets KPAD's distance estimate (interval / spacing); the game
    // only accepts roughly 0.52..1.0, so 360 counts (~0.74) keeps it in range.
    // Calibrated against KPAD's output so the window maps onto pos -1..1
    // (the +102 cancels KPAD's sensor-bar-above offset).
    int cx = (int)(512 + (0.5f - px) * 460.0f);
    int cy = (int)(486 + (0.5f - py) * 452.0f);
    struct Dot { int x, y; } dots[2] = { { cx - 180, cy }, { cx + 180, cy } };
    // camera off (the game never asked for the pointer, or turned it off): no dots, so a menu
    // that follows the pointer (Brawl's) doesn't see one resting mid-screen
    for (int i = 0; i < 4 && WPAD_PointerOn(chan); i++)
    {
        uint32_t o = st + 0x08 + i * 8;
        if (i < 2)
        {
            Write16(o + 0, (uint16_t)dots[i].x);
            Write16(o + 2, (uint16_t)dots[i].y);
            Write16(o + 4, 3);
            Write8(o + 6, (uint8_t)i);
        }
    }
    Write8(st + 0x28, (uint8_t)dev);   // WPAD_DEV_CORE (remote alone) / FREESTYLE (+ Nunchuk) / CLASSIC
    Write8(st + 0x29, 0);
    if (dev == 2)
    {
        ClassicState c;
        Classic_Read(chan, p, c);
        Classic_Write(st, c);
        return;
    }
    if (dev != 1) return;   // no Nunchuk

    // Nunchuk
    float nk = PulseShape(s.nunchuk);
    Write16(st + 0x2A, (uint16_t)(int16_t)(int)(s.nunchuk.ax * nk * G));
    Write16(st + 0x2C, (uint16_t)(int16_t)0);
    Write16(st + 0x2E, (uint16_t)(int16_t)(G + (int)(s.nunchuk.az * nk * G)));
    float nx = s.mapped ? s.wm.nunX : p.lx, ny = s.mapped ? s.wm.nunY : p.ly;
    Write8(st + 0x30, (uint8_t)(int8_t)std::clamp((int)std::lround(nx * 100.0f), -127, 127));
    Write8(st + 0x31, (uint8_t)(int8_t)std::clamp((int)std::lround(ny * 100.0f), -127, 127));
}
