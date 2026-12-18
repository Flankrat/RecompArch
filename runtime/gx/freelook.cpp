// SPDX-License-Identifier: GPL-2.0-or-later
// Free Look (freelook.h): Dolphin's camera controllers (VideoCommon/FreeLookCamera.cpp) and the
// input that drives them (Core/FreeLookManager.cpp FreeLookController::UpdateInput), with the
// little matrix and quaternion maths they use (Common/Matrix.cpp) written out here.
#include "freelook.h"
#include "../config.h"
#include "../input/mapping.h"
#include "../log.h"
#include "../platform/window.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>

namespace
{
// ---- maths, as Dolphin's Common::Vec3 / Quaternion / Matrix44 ----

struct Vec3
{
    float x = 0, y = 0, z = 0;
    Vec3 operator+(const Vec3& o) const { return { x + o.x, y + o.y, z + o.z }; }
    Vec3 operator*(float s) const { return { x * s, y * s, z * s }; }
    Vec3& operator+=(const Vec3& o) { return *this = *this + o; }
    float Length() const { return std::sqrt(x * x + y * y + z * z); }
};

// w + xi + yj + zk
struct Quat
{
    float w = 1, x = 0, y = 0, z = 0;
    static Quat Identity() { return {}; }
    // a turn of angle radians about a unit axis
    static Quat RotateAxis(const Vec3& axis, float angle)
    {
        float s = std::sin(angle / 2);
        return { std::cos(angle / 2), axis.x * s, axis.y * s, axis.z * s };
    }
    static Quat RotateX(float a) { return RotateAxis({ 1, 0, 0 }, a); }
    static Quat RotateY(float a) { return RotateAxis({ 0, 1, 0 }, a); }
    // a rotation vector: about its direction, by its length (Dolphin's RotateXYZ)
    static Quat RotateXYZ(const Vec3& r)
    {
        float len = r.Length();
        if (len == 0) return Identity();
        return RotateAxis(r * (1.0f / len), len);
    }
    // the Hamilton product: this rotation after o
    Quat operator*(const Quat& o) const
    {
        return { w * o.w - x * o.x - y * o.y - z * o.z, w * o.x + x * o.w + y * o.z - z * o.y,
                 w * o.y - x * o.z + y * o.w + z * o.x, w * o.z + x * o.y - y * o.x + z * o.w };
    }
    Quat Conjugate() const { return { w, -x, -y, -z }; }
    Quat Normalized() const
    {
        float n = std::sqrt(w * w + x * x + y * y + z * z);
        return n == 0 ? Identity() : Quat{ w / n, x / n, y / n, z / n };
    }
    // a vector turned by this rotation (q * v * q')
    Vec3 operator*(const Vec3& v) const
    {
        Quat r = *this * Quat{ 0, v.x, v.y, v.z } * Conjugate();
        return { r.x, r.y, r.z };
    }
};

// Dolphin's FromQuaternionToEuler: roll (x), pitch (y), yaw (z) of a rotation
Vec3 ToEuler(const Quat& q)
{
    Vec3 r;
    r.x = std::atan2(2 * (q.w * q.x + q.y * q.z), 1 - 2 * (q.x * q.x + q.y * q.y));
    float sinp = 2 * (q.w * q.y - q.z * q.x);
    r.y = std::abs(sinp) >= 1 ? std::copysign(3.14159265f / 2, sinp) : std::asin(sinp);
    r.z = std::atan2(2 * (q.w * q.z + q.x * q.y), 1 - 2 * (q.y * q.y + q.z * q.z));
    return r;
}

// 4x4, row-major, for column vectors (m * v): as the vertex shader's projection
struct Mat4
{
    float m[4][4] = { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 } };
    static Mat4 Identity() { return {}; }
    static Mat4 Translate(const Vec3& t)
    {
        Mat4 r;
        r.m[0][3] = t.x;
        r.m[1][3] = t.y;
        r.m[2][3] = t.z;
        return r;
    }
    // Dolphin's Matrix33::FromQuaternion in the top-left 3x3
    static Mat4 FromQuaternion(const Quat& q)
    {
        Mat4 r;
        r.m[0][0] = 1 - 2 * q.y * q.y - 2 * q.z * q.z;
        r.m[0][1] = 2 * q.x * q.y - 2 * q.z * q.w;
        r.m[0][2] = 2 * q.x * q.z + 2 * q.y * q.w;
        r.m[1][0] = 2 * q.x * q.y + 2 * q.z * q.w;
        r.m[1][1] = 1 - 2 * q.x * q.x - 2 * q.z * q.z;
        r.m[1][2] = 2 * q.y * q.z - 2 * q.x * q.w;
        r.m[2][0] = 2 * q.x * q.z - 2 * q.y * q.w;
        r.m[2][1] = 2 * q.y * q.z + 2 * q.x * q.w;
        r.m[2][2] = 1 - 2 * q.x * q.x - 2 * q.y * q.y;
        return r;
    }
    Mat4 operator*(const Mat4& o) const
    {
        Mat4 r;
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++)
            {
                float s = 0;
                for (int k = 0; k < 4; k++) s += m[i][k] * o.m[k][j];
                r.m[i][j] = s;
            }
        return r;
    }
};

// ---- the camera controllers, as Dolphin's (FreeLookCamera.cpp) ----

constexpr float kDefaultSpeed = 60.0f;      // world units a second
constexpr float kDefaultFov = 1.0f;
constexpr float kMinFov = 0.025f;           // (Dolphin's MIN_FOV_MULTIPLIER)
constexpr float kFovStep = 1.5f;            // a second's change of the multipliers

struct Camera
{
    float speed = kDefaultSpeed;
    float fovX = kDefaultFov, fovY = kDefaultFov;
    virtual ~Camera() = default;
    virtual Mat4 View() const = 0;
    virtual void MoveVertical(float amt) = 0;
    virtual void MoveHorizontal(float amt) = 0;
    virtual void MoveForward(float amt) = 0;
    virtual void Rotate(const Vec3& amt) = 0;
    virtual void Rotate(const Quat& q) = 0;
    // Reset View: the camera back where the game's is, the field of view too (not the speed)
    virtual void Reset() { fovX = fovY = kDefaultFov; }
    void IncreaseFovX(float f) { fovX = std::max(fovX + f, kMinFov); }
    void IncreaseFovY(float f) { fovY = std::max(fovY + f, kMinFov); }
    void ModifySpeed(float a) { speed = std::max(speed + a, 0.0f); }
};

// Six Axis: one matrix every move and turn is put in front of, so each is relative to the
// camera as it is then
struct SixAxis final : Camera
{
    Mat4 mat;
    Mat4 View() const override { return mat; }
    void MoveVertical(float a) override { mat = Mat4::Translate({ 0, a, 0 }) * mat; }
    void MoveHorizontal(float a) override { mat = Mat4::Translate({ a, 0, 0 }) * mat; }
    void MoveForward(float a) override { mat = Mat4::Translate({ 0, 0, a }) * mat; }
    void Rotate(const Vec3& a) override { Rotate(Quat::RotateXYZ(a)); }
    void Rotate(const Quat& q) override { mat = Mat4::FromQuaternion(q) * mat; }
    void Reset() override
    {
        Camera::Reset();
        mat = Mat4::Identity();
    }
};

// First Person: a position and pitch / yaw angles; moves go along the turned axes
struct FPS final : Camera
{
    Vec3 rotation, position;
    Quat rot;
    Mat4 View() const override { return Mat4::FromQuaternion(rot) * Mat4::Translate(position); }
    void MoveVertical(float a) override { position += (rot.Conjugate() * Vec3{ 0, 1, 0 }) * a; }
    void MoveHorizontal(float a) override { position += (rot.Conjugate() * Vec3{ 1, 0, 0 }) * a; }
    void MoveForward(float a) override { position += (rot.Conjugate() * Vec3{ 0, 0, 1 }) * a; }
    void Rotate(const Vec3& a) override
    {
        if (a.Length() == 0) return;
        rotation += a;
        rot = (Quat::RotateX(rotation.x) * Quat::RotateY(rotation.y)).Normalized();
    }
    void Rotate(const Quat& q) override { Rotate(ToEuler(q)); }
    void Reset() override
    {
        Camera::Reset();
        rotation = position = Vec3{};
        rot = Quat::Identity();
    }
};

// Orbital: the world turned about its centre, seen from a distance
struct Orbital final : Camera
{
    Vec3 rotation;
    Quat rot;
    float distance = 0;
    Mat4 View() const override { return Mat4::Translate({ 0, 0, -distance }) * Mat4::FromQuaternion(rot); }
    void MoveVertical(float) override {}
    void MoveHorizontal(float) override {}
    void MoveForward(float a) override { distance = std::max(distance - a, 0.0f); }
    void Rotate(const Vec3& a) override
    {
        if (a.Length() == 0) return;
        rotation += a;
        rot = (Quat::RotateX(rotation.x) * Quat::RotateY(rotation.y)).Normalized();
    }
    void Rotate(const Quat& q) override { Rotate(ToEuler(q)); }
    void Reset() override
    {
        Camera::Reset();
        rotation = Vec3{};
        rot = Quat::Identity();
        distance = 0;
    }
};

std::unique_ptr<Camera> s_camera;
int s_cameraType = -1;
std::optional<std::chrono::steady_clock::time_point> s_lastUpdate;
// the cursor while a mouse-look control was held (Window_Cursor; screen pixels)
bool s_dragging = false;
int s_lastX = 0, s_lastY = 0;
// RECOMP_FREELOOK, applied once
bool s_testDone = false;

// Dolphin's RefreshConfig: a new camera when the type setting changes
Camera& Cam()
{
    int type = std::clamp(g_config.freeLookControl, 0, 2);
    if (!s_camera || type != s_cameraType)
    {
        if (type == 2) s_camera = std::make_unique<Orbital>();
        else if (type == 1) s_camera = std::make_unique<FPS>();
        else s_camera = std::make_unique<SixAxis>();
        s_cameraType = type;
    }
    return *s_camera;
}

// Dolphin's default bindings (FreeLookController::LoadDefaults): Shift with a key. Its mouse
// look ("if(`Click 1`, `RelativeMouse Y-` * 0.10, 0)" and so on) is a hold-to-drag control
// here, since bindings can't read how far the mouse moved: the right button turns pitch and
// yaw, the middle one roll, as Dolphin's. Its field of view keys are Shift with the mouse
// wheel, which the keyboard device has none of, so those start unbound.
void Defaults(Mapping& m, int)
{
    const ControllerKind& k = FreeLook_Kind();
    auto set = [&](const char* key, const char* input) {
        // (the keyboard's own inputs, also when another device is the mapping's)
        m.bind[Mapping_Control(k, key)] = { m.device == "Keyboard" ? std::string(input) : std::string("Keyboard:") + input };
    };
    set("up", "LSHIFT & E");
    set("down", "LSHIFT & Q");
    set("left", "LSHIFT & A");
    set("right", "LSHIFT & D");
    set("forward", "LSHIFT & W");
    set("backward", "LSHIFT & S");
    set("speed_down", "LSHIFT & 1");
    set("speed_up", "LSHIFT & 2");
    set("speed_reset", "LSHIFT & F");
    set("reset_view", "LSHIFT & R");
    set("mouse_look", "MOUSE2");
    set("mouse_roll", "MOUSE3");
}

bool Held(const Mapping& m, const char* key) { return Mapping_Value(FreeLook_Kind(), m, key) > 0.5f; }
}   // namespace

const ControllerKind& FreeLook_Kind()
{
    static const ControllerKind k = [] {
        ControllerKind c{
            "FreeLook",
            "Free Look",
            {
                // (Dolphin's Move group)
                { "Up", "up", "Move" },
                { "Down", "down", "Move" },
                { "Left", "left", "Move" },
                { "Right", "right", "Move" },
                { "Forward", "forward", "Move" },
                { "Backward", "backward", "Move" },
                { "Decrease", "speed_down", "Speed" },
                { "Increase", "speed_up", "Speed" },
                { "Reset Speed", "speed_reset", "Speed" },
                { "Reset View", "reset_view", "Other" },
                { "Increase X", "fov_x_up", "Field of View" },
                { "Decrease X", "fov_x_down", "Field of View" },
                { "Increase Y", "fov_y_up", "Field of View" },
                { "Decrease Y", "fov_y_down", "Field of View" },
                // (Dolphin's Incremental Rotation, a gyroscope: each in radians a second, so a
                // stick pushed all the way turns about 57 degrees a second)
                { "Pitch Up", "pitch_up", "Incremental Rotation" },
                { "Pitch Down", "pitch_down", "Incremental Rotation" },
                { "Roll Left", "roll_left", "Incremental Rotation" },
                { "Roll Right", "roll_right", "Incremental Rotation" },
                { "Yaw Left", "yaw_left", "Incremental Rotation" },
                { "Yaw Right", "yaw_right", "Incremental Rotation" },
                // (held: the mouse's movement turns the camera; see Defaults)
                { "Mouse Look (hold)", "mouse_look", "Mouse" },
                { "Mouse Roll (hold)", "mouse_roll", "Mouse" },
            },
            {
                // (Dolphin's gyroscope Dead Zone: turns slower than this are ignored, so a stick
                // resting a little off centre doesn't spin the camera)
                { "rotation_dead_zone", "Dead Zone", 2, 0, 180, "Incremental Rotation", "%d deg/s" },
                // how far the camera turns for the mouse moving one pixel (hundredths of a degree)
                { "mouse_sensitivity", "Sensitivity", 25, 1, 200, "Mouse", "%d" },
            },
            // (two columns: a third doesn't fit the hub's mapping window)
            { { "Move", "Speed", "Other" }, { "Field of View", "Incremental Rotation", "Mouse" } },
            Defaults,
        };
        c.alwaysUsed = true;
        c.defaultDevice = "Keyboard";
        c.ports = 1;
        return c;
    }();
    return k;
}

bool FreeLook_Active() { return g_config.freeLook; }

void FreeLook_Toggle()
{
    g_config.freeLook = !g_config.freeLook;
    LOG_INFO("Free Look {}", g_config.freeLook ? "on" : "off");
}

void FreeLook_FovMultiplier(float& x, float& y)
{
    x = y = 1.0f;
    if (!FreeLook_Active()) return;
    Camera& c = Cam();
    x = c.fovX;
    y = c.fovY;
}

void FreeLook_ApplyView(float proj[4][4])
{
    if (!FreeLook_Active()) return;
    Mat4 p;
    memcpy(p.m, proj, sizeof(p.m));
    Mat4 r = p * Cam().View();   // (Dolphin: corrected_matrix *= GetView())
    memcpy(proj, r.m, sizeof(r.m));
}

void FreeLook_Update()
{
    // the test aid: Free Look on, and the camera moved once
    if (!s_testDone)
    {
        s_testDone = true;
        if (const char* v = getenv("RECOMP_FREELOOK"))
        {
            float t[6] = {};
            sscanf(v, "%f,%f,%f,%f,%f,%f", &t[0], &t[1], &t[2], &t[3], &t[4], &t[5]);
            g_config.freeLook = true;
            Camera& c = Cam();
            c.MoveHorizontal(t[0]);
            c.MoveVertical(t[1]);
            c.MoveForward(t[2]);
            c.Rotate(Vec3{ t[3], t[4], t[5] });
            LOG_INFO("Free Look test: moved {},{},{} turned {},{},{}", t[0], t[1], t[2], t[3], t[4], t[5]);
        }
    }
    if (!FreeLook_Active() || !Mapping_InputActive())
    {
        s_lastUpdate.reset();
        s_dragging = false;
        return;
    }
    // the time since the last update, in seconds (Dolphin: 1 the first time)
    auto now = std::chrono::steady_clock::now();
    float dt = s_lastUpdate ? std::chrono::duration<float>(now - *s_lastUpdate).count() : 1.0f;
    s_lastUpdate = now;
    dt = std::min(dt, 1.0f);   // (after a pause: no sudden jump)

    const ControllerKind& k = FreeLook_Kind();
    const Mapping m = Mapping_InUse(k, 0);
    Camera& c = Cam();

    // the gyroscope controls: pitch, roll, yaw in radians a second, as Dolphin's
    // IMUGyroscope::GetRawState, each ignored under the dead zone
    auto v = [&](const char* key) { return Mapping_Value(k, m, key); };
    float dead = Mapping_Setting(k, m, "rotation_dead_zone") * 3.14159265f / 180.0f;
    float g[3] = { v("pitch_down") - v("pitch_up"), v("roll_left") - v("roll_right"), v("yaw_left") - v("yaw_right") };
    for (float& a : g) a *= std::abs(a) > dead;
    // the mouse, while one of its controls is held: what it moved since the last frame
    bool look = Held(m, "mouse_look"), roll = Held(m, "mouse_roll");
    int mx = 0, my = 0;
    if ((look || roll) && Window_Cursor(mx, my))
    {
        if (s_dragging)
        {
            // (a turn, not a rate: divided by dt so the conversion below gives it back)
            float perPixel = Mapping_Setting(k, m, "mouse_sensitivity") / 100.0f * 3.14159265f / 180.0f / std::max(dt, 1e-4f);
            float dx = float(mx - s_lastX) * perPixel, dy = float(my - s_lastY) * perPixel;
            if (look)
            {
                g[0] += dy;   // (Dolphin's pitch: RelativeMouse Y+ is Pitch Down)
                g[2] -= dx;   // (RelativeMouse X+ is Yaw Right)
            }
            else g[1] -= dx;  // (RelativeMouse X+ is Roll Right)
        }
        s_dragging = true;
        s_lastX = mx;
        s_lastY = my;
    }
    else s_dragging = false;
    // "Due to gyroscope implementation we need to swap the yaw and roll values" (Dolphin)
    Vec3 turn{ g[0], -g[2], -g[1] };
    c.Rotate(Quat::RotateXYZ(turn * dt));

    float s = c.speed * dt;
    if (Held(m, "up")) c.MoveVertical(-s);
    if (Held(m, "down")) c.MoveVertical(s);
    if (Held(m, "left")) c.MoveHorizontal(s);
    if (Held(m, "right")) c.MoveHorizontal(-s);
    if (Held(m, "forward")) c.MoveForward(s);
    if (Held(m, "backward")) c.MoveForward(-s);
    if (Held(m, "fov_x_up")) c.IncreaseFovX(kFovStep * dt);
    if (Held(m, "fov_x_down")) c.IncreaseFovX(-kFovStep * dt);
    if (Held(m, "fov_y_up")) c.IncreaseFovY(kFovStep * dt);
    if (Held(m, "fov_y_down")) c.IncreaseFovY(-kFovStep * dt);
    if (Held(m, "speed_down")) c.ModifySpeed(c.speed * -0.9f * dt);
    if (Held(m, "speed_up")) c.ModifySpeed(c.speed * 1.1f * dt);
    if (Held(m, "speed_reset")) c.speed = kDefaultSpeed;
    if (Held(m, "reset_view")) c.Reset();
}
