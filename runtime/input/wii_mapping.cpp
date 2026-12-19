// SPDX-License-Identifier: GPL-3.0-or-later
// Wii Remote mappings (wii_mapping.h): the remote's controls, its defaults, and what a
// mapped remote does.
#include "wii_mapping.h"
#include "mapping.h"
#include "devices.h"

#include <string>

namespace
{
// The remote's button bits in a WPAD sample (the SDK's values, which are the hardware's);
// the Nunchuk's C and Z share the word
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

// A PC controller laid out as the built-in controls (motion.cpp: A B, RB = Z, LB = C, Start +,
// Back -, stick clicks 1 / 2, left stick = Nunchuk, right stick = pointer and tilt, Y shakes
// the Nunchuk); the keyboard as Dolphin's keyboard defaults for an emulated Wii Remote
// (clicks for A / B, 1 2, Q -, E +, Enter Home, arrows, WASD Nunchuk stick, Ctrl C, Shift Z)
void Defaults(Mapping& m, int port)
{
    const ControllerKind& k = Wiimote_Kind();
    auto set = [&](const char* key, const char* input) { m.bind[Mapping_Control(k, key)] = { input }; };
    // real motion from the DSU controller of the same number ("DSU 1" for Wii Remote 1), as
    // Dolphin's DSU devices map onto its IMU groups; nothing reads there without a DSU server,
    // and the remote then keeps the tilt / swing / shake controls
    {
        std::string dsu = "DSU " + std::to_string(port + 1) + ":";
        auto imu = [&](const char* key, const char* input) {
            m.bind[Mapping_Control(k, key)] = { dsu + input };
#ifdef __ANDROID__
            // (the phone's own sensors too, for the first remote: nothing reads there while the
            // app's Motion controls are off)
            if (port == 0) m.bind[Mapping_Control(k, key)].push_back(std::string("Phone:") + input);
#endif
        };
        imu("imu_accel_up", "Accel Up");
        imu("imu_accel_down", "Accel Down");
        imu("imu_accel_left", "Accel Left");
        imu("imu_accel_right", "Accel Right");
        imu("imu_accel_forward", "Accel Forward");
        imu("imu_accel_backward", "Accel Backward");
        imu("imu_gyro_pitch_up", "Gyro Pitch Up");
        imu("imu_gyro_pitch_down", "Gyro Pitch Down");
        imu("imu_gyro_yaw_left", "Gyro Yaw Left");
        imu("imu_gyro_yaw_right", "Gyro Yaw Right");
    }
    if (m.device == "Keyboard")
    {
        set("a", "MOUSE1");
        set("b", "MOUSE2");
        set("one", "1");
        set("two", "2");
        set("minus", "Q");
        set("plus", "E");
        set("home", "ENTER");
        set("dpad_up", "UP");
        set("dpad_down", "DOWN");
        set("dpad_left", "LEFT");
        set("dpad_right", "RIGHT");
        set("shake", "MOUSE3");
        set("nun_up", "W");
        set("nun_down", "S");
        set("nun_left", "A");
        set("nun_right", "D");
        set("nun_c", "LCTRL");
        set("nun_z", "LSHIFT");
        return;
    }
    set("a", "A");
    set("b", "B");
    set("one", "LS");
    set("two", "RS");
    set("minus", "Back");
    set("plus", "Start");
    set("home", "Home");
    set("dpad_up", "Up");
    set("dpad_down", "Down");
    set("dpad_left", "Left");
    set("dpad_right", "Right");
    set("point_up", "Right Y+");
    set("point_down", "Right Y-");
    set("point_left", "Right X-");
    set("point_right", "Right X+");
    set("tilt_forward", "Right Y-");
    set("tilt_backward", "Right Y+");
    set("tilt_left", "Right X-");
    set("tilt_right", "Right X+");
    set("swing_left", "X");
    set("swing_forward", "RT");
    set("swing_backward", "LT");
    set("nun_up", "Left Y+");
    set("nun_down", "Left Y-");
    set("nun_left", "Left X-");
    set("nun_right", "Left X+");
    set("nun_c", "LB");
    set("nun_z", "RB");
    set("nun_shake", "Y");
}
}   // namespace

const ControllerKind& Wiimote_Kind()
{
    static const ControllerKind k = {
        "Wiimote",
        "Wii Remote",
        {
            { "A", "a", "Buttons" }, { "B", "b", "Buttons" }, { "1", "one", "Buttons" }, { "2", "two", "Buttons" },
            { "-", "minus", "Buttons" }, { "+", "plus", "Buttons" }, { "Home", "home", "Buttons" },
            { "Up", "dpad_up", "D-Pad" }, { "Down", "dpad_down", "D-Pad" }, { "Left", "dpad_left", "D-Pad" },
            { "Right", "dpad_right", "D-Pad" },
            { "Up", "point_up", "Point" }, { "Down", "point_down", "Point" }, { "Left", "point_left", "Point" },
            { "Right", "point_right", "Point" },
            { "Forward", "tilt_forward", "Tilt" }, { "Backward", "tilt_backward", "Tilt" }, { "Left", "tilt_left", "Tilt" },
            { "Right", "tilt_right", "Tilt" },
            { "Up", "swing_up", "Swing" }, { "Down", "swing_down", "Swing" }, { "Left", "swing_left", "Swing" },
            { "Right", "swing_right", "Swing" }, { "Forward", "swing_forward", "Swing" },
            { "Backward", "swing_backward", "Swing" },
            { "Shake", "shake", "Shake" },
            { "Up", "nun_up", "Nunchuk Stick" }, { "Down", "nun_down", "Nunchuk Stick" },
            { "Left", "nun_left", "Nunchuk Stick" }, { "Right", "nun_right", "Nunchuk Stick" },
            { "C", "nun_c", "Nunchuk" }, { "Z", "nun_z", "Nunchuk" }, { "Shake", "nun_shake", "Nunchuk" },
            // real motion, as Dolphin's IMU groups (bound to a DSU controller's Accel / Gyro inputs)
            { "Up", "imu_accel_up", "IMU Accelerometer" }, { "Down", "imu_accel_down", "IMU Accelerometer" },
            { "Left", "imu_accel_left", "IMU Accelerometer" }, { "Right", "imu_accel_right", "IMU Accelerometer" },
            { "Forward", "imu_accel_forward", "IMU Accelerometer" }, { "Backward", "imu_accel_backward", "IMU Accelerometer" },
            { "Pitch Up", "imu_gyro_pitch_up", "IMU Gyroscope" }, { "Pitch Down", "imu_gyro_pitch_down", "IMU Gyroscope" },
            { "Yaw Left", "imu_gyro_yaw_left", "IMU Gyroscope" }, { "Yaw Right", "imu_gyro_yaw_right", "IMU Gyroscope" },
            { "Recenter", "imu_recenter", "IMU Gyroscope" },
        },
        {
            { "point_speed", "Speed", 100, 20, 300, "Point", "%d%%" },
            { "tilt_max", "Most tilt", 85, 10, 90, "Tilt", "%d deg" },
            { "nun_dead_zone", "Dead zone", 15, 0, 50, "Nunchuk Stick", "%d%%" },
            // what is plugged into the remote (classic_mapping.h WiiExtChoice); Auto: a Nunchuk,
            // or nothing in games played with the remote held sideways
            { "extension", "Extension", 0, 0, 3, "", "", "Auto (by game)\0Nunchuk\0Classic Controller\0None\0\0" },
            // the gyroscope aims the pointer (Dolphin's "IMU Point"), this many degrees across
            { "imu_point", "Aim with gyro", 1, 0, 1, "IMU Gyroscope", "", "Off\0On\0\0" },
            { "imu_range", "Turn across", 40, 10, 120, "IMU Gyroscope", "%d deg" },
        },
        { { "Buttons", "D-Pad", "Shake" }, { "Point", "Tilt" }, { "Swing", "Nunchuk Stick", "Nunchuk" },
          { "IMU Accelerometer", "IMU Gyroscope" } },
        Defaults,
    };
    return k;
}

bool WiiMapping_Read(int chan, WiiMapped& out)
{
    const ControllerKind& k = Wiimote_Kind();
    const Mapping& m = Mapping_InUse(k, chan);
    if (!m.custom || !Mapping_InputActive()) return false;
    Devices_Update();
    out = WiiMapped{};
    struct Btn { const char* key; uint16_t bit; };
    static const Btn kButtons[] = {
        { "a", REMOTE_FACE_A }, { "b", REMOTE_TRIGGER_B }, { "one", REMOTE_ONE_KEY }, { "two", REMOTE_TWO_KEY }, { "minus", REMOTE_MINUS_KEY },
        { "plus", REMOTE_PLUS_KEY }, { "home", REMOTE_HOME_KEY }, { "dpad_up", REMOTE_DPAD_UP }, { "dpad_down", REMOTE_DPAD_DOWN },
        { "dpad_left", REMOTE_DPAD_LEFT }, { "dpad_right", REMOTE_DPAD_RIGHT }, { "nun_c", REMOTE_NUNCHUK_C }, { "nun_z", REMOTE_NUNCHUK_Z },
    };
    for (const Btn& b : kButtons)
        if (Mapping_Value(k, m, b.key) > 0.5f) out.buttons |= b.bit;
    auto v = [&](const char* key) { return Mapping_Value(k, m, key); };
    Mapping_Stick(k, m, "Nunchuk Stick", Mapping_Setting(k, m, "nun_dead_zone"), out.nunX, out.nunY);
    Mapping_Stick(k, m, "Point", 10, out.pointX, out.pointY);
    out.tiltX = v("tilt_right") - v("tilt_left");
    out.tiltY = v("tilt_forward") - v("tilt_backward");
    out.swingX = v("swing_right") - v("swing_left");
    out.swingY = v("swing_forward") - v("swing_backward");
    out.swingZ = v("swing_up") - v("swing_down");
    out.shake = v("shake") > 0.5f;
    out.nunShake = v("nun_shake") > 0.5f;
    out.pointSpeed = Mapping_Setting(k, m, "point_speed");
    out.tiltMax = Mapping_Setting(k, m, "tilt_max");
    // real motion: a real accelerometer always reads about 1 g (gravity), so anything well
    // above nothing means one is there. In the remote's own axes: +X is its left side (a
    // remote rolled to the right reads +X, as the built-in tilt makes it), +Y where it points,
    // +Z out of its buttons (1 g lying still)
    out.accelX = v("imu_accel_left") - v("imu_accel_right");
    out.accelY = v("imu_accel_forward") - v("imu_accel_backward");
    out.accelZ = v("imu_accel_up") - v("imu_accel_down");
    out.imu = out.accelX * out.accelX + out.accelY * out.accelY + out.accelZ * out.accelZ > 0.3f * 0.3f;
    out.gyroPitch = v("imu_gyro_pitch_up") - v("imu_gyro_pitch_down");
    out.gyroYaw = v("imu_gyro_yaw_right") - v("imu_gyro_yaw_left");
    // (a gyroscope reads 0 while it's still, so it can't tell it's there: it counts along with
    // the accelerometer, which comes from the same controller)
    out.gyro = out.imu;
    out.imuPoint = Mapping_Setting(k, m, "imu_point") != 0;
    out.imuRange = Mapping_Setting(k, m, "imu_range");
    out.recenter = v("imu_recenter") > 0.5f;
    return true;
}
