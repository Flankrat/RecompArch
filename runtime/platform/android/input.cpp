// SPDX-License-Identifier: GPL-2.0-or-later
// Controllers on Android (platform/input.h): the app reads them (Android's InputDevice
// gamepads, and its on-screen controls) and gives their state to NativeLibrary.setPad; the
// game's input code (input/gamepad.cpp) reads it here as on the other platforms.
#include "android.h"
#include "../input.h"

#include <algorithm>
#include <atomic>
#include <jni.h>
#include <mutex>

namespace
{
std::mutex s_lock;
PadState s_controllerSlots[4];
bool s_connected[4] = {};
}   // namespace

void Android_SetPad(int index, bool connected, uint16_t buttons, int16_t lx, int16_t ly, int16_t rx, int16_t ry, uint8_t lt,
                    uint8_t rt)
{
    if (index < 0 || index >= 4) return;
    std::lock_guard lk(s_lock);
    s_connected[index] = connected;
    s_controllerSlots[index] = { buttons, lx, ly, rx, ry, lt, rt };
}

bool Pad_Read(int index, PadState& out)
{
    if (index < 0 || index >= 4) return false;
    std::lock_guard lk(s_lock);
    out = s_controllerSlots[index];
    return s_connected[index];
}

namespace
{
bool s_pointerDown = false;
float s_pointerX = 0.5f, s_pointerY = 0.5f;
bool s_motionOn = false;
float s_accel[3] = {}, s_gyro[3] = {};
}   // namespace

void Android_SetPointer(float x, float y, bool down)
{
    std::lock_guard lk(s_lock);
    s_pointerDown = down;
    s_pointerX = x;
    s_pointerY = y;
}

bool Android_Pointer(float& x, float& y)
{
    std::lock_guard lk(s_lock);
    x = s_pointerX;
    y = s_pointerY;
    return s_pointerDown;
}

void Android_SetMotion(bool on, const float accel[3], const float gyro[3])
{
    std::lock_guard lk(s_lock);
    s_motionOn = on;
    for (int i = 0; i < 3; i++)
    {
        s_accel[i] = on ? accel[i] : 0.0f;
        s_gyro[i] = on ? gyro[i] : 0.0f;
    }
}

bool Android_Motion(float accel[3], float gyro[3])
{
    std::lock_guard lk(s_lock);
    for (int i = 0; i < 3; i++)
    {
        accel[i] = s_accel[i];
        gyro[i] = s_gyro[i];
    }
    return s_motionOn;
}

// A controller's motors: the app runs them (NativeLibrary.padRumble: the controller's own
// vibrator, Android's InputDevice vibrators), only when the strength changes
void Pad_SetRumble(int index, uint16_t low, uint16_t high)
{
    if (index < 0 || index >= 4) return;
    static std::atomic<int> last[4] = { -1, -1, -1, -1 };
    int strength = std::max(low, high);
    if (last[index].exchange(strength) == strength) return;
    JNIEnv* env = Android_Env();
    jclass cls = Android_NativeClass();
    static jmethodID m = nullptr;
    if (env && cls && !m) m = env->GetStaticMethodID(cls, "padRumble", "(II)V");
    if (!env || !cls || !m)
    {
        if (env && env->ExceptionCheck()) env->ExceptionClear();
        return;
    }
    env->CallStaticVoidMethod(cls, m, (jint)index, (jint)strength);
    if (env->ExceptionCheck()) env->ExceptionClear();
}
bool Pad_PlayStation(int) { return false; }
// A keyboard or mouse connected to the phone: the app tells which keys and buttons are down,
// as Windows virtual-key codes (platform/keys.h; UsbKeys in the app turns Android's into them)
namespace
{
std::atomic<bool> s_keys[256];
}

void Android_SetKey(int vk, bool down)
{
    if (vk > 0 && vk < 256) s_keys[vk] = down;
}

bool Key_Down(int vk) { return vk > 0 && vk < 256 && s_keys[vk].load(); }
