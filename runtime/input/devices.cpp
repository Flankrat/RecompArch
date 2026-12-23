// SPDX-License-Identifier: GPL-3.0-or-later
// Input devices for the controller mappings (devices.h).
#include "devices.h"
#include "dsu_client.h"
#include "gamepad.h"
#include "../platform/input.h"
#include "../platform/window.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <format>
#include <mutex>
#include <vector>

namespace
{
// A PC controller's inputs: its buttons (PAD_* bits, XInput layout), then stick halves and
// triggers, read from PadState
struct PadButton { const char* name; uint16_t bit; };
const PadButton kPadButtons[] = {
    { "A", PAD_A }, { "B", PAD_B }, { "X", PAD_X }, { "Y", PAD_Y }, { "LB", PAD_LB }, { "RB", PAD_RB },
    { "Back", PAD_BACK }, { "Start", PAD_START }, { "LS", PAD_LTHUMB }, { "RS", PAD_RTHUMB },
    { "Up", PAD_DPAD_UP }, { "Down", PAD_DPAD_DOWN }, { "Left", PAD_DPAD_LEFT }, { "Right", PAD_DPAD_RIGHT },
    { "Home", PAD_HOME },
};
const char* const kPadAxes[] = { "Left X-", "Left X+", "Left Y-", "Left Y+", "Right X-", "Right X+",
                                 "Right Y-", "Right Y+", "LT", "RT" };

std::mutex s_mutex;
PadState s_pad[4];
bool s_padOn[4] = {};
// DSU controllers (dsu_client.h): "DSU 1".. one per server slot, as read at Devices_Update
std::vector<DsuPad> s_dsu;
std::vector<bool> s_dsuOn;
// the phone's own motion sensors ("Phone", Android: the app's Motion controls), read as a DSU
// controller's motion inputs (platform/android/android.h Android_Motion)
DsuPad s_phone;
bool s_phoneOn = false;

// A DSU controller's inputs, as Dolphin names them on its DSU devices: buttons (cemuhook's
// two button bytes: 1 = Share L3 R3 Options Up Right Down Left, 2 = L2 R2 L1 R1 Triangle
// Circle Cross Square), sticks, triggers, and the motion: acceleration in g and rotation in
// degrees per second, each direction as its own input (signs as Dolphin's: "Accel Up" is
// -y, so a controller lying still reads about 1 there)
struct DsuButton { const char* name; int byte; uint8_t bit; };
const DsuButton kDsuButtons[] = {
    { "Cross", 2, 0x40 }, { "Circle", 2, 0x20 }, { "Square", 2, 0x80 }, { "Triangle", 2, 0x10 },
    { "L1", 2, 0x04 }, { "R1", 2, 0x08 }, { "L3", 1, 0x02 }, { "R3", 1, 0x04 }, { "Share", 1, 0x01 },
    { "Options", 1, 0x08 }, { "Up", 1, 0x10 }, { "Down", 1, 0x40 }, { "Left", 1, 0x80 }, { "Right", 1, 0x20 },
    { "PS", 3, 1 }, { "Touch Button", 4, 1 },
};
const char* const kDsuAxes[] = { "Left X-", "Left X+", "Left Y-", "Left Y+", "Right X-", "Right X+", "Right Y-", "Right Y+",
                                 "L2", "R2" };
const char* const kDsuMotion[] = { "Accel Up", "Accel Down", "Accel Left", "Accel Right", "Accel Forward", "Accel Backward",
                                   "Gyro Pitch Up", "Gyro Pitch Down", "Gyro Roll Left", "Gyro Roll Right",
                                   "Gyro Yaw Left", "Gyro Yaw Right" };

// "DSU 3" -> 2, else -1
int DsuSlot(const std::string& device)
{
    if (device.compare(0, 4, "DSU ") != 0) return -1;
    int n = atoi(device.c_str() + 4);
    return n >= 1 ? n - 1 : -1;
}

float DsuValue(const DsuPad& p, const std::string& in)
{
    for (const DsuButton& b : kDsuButtons)
        if (in == b.name)
        {
            uint8_t v = b.byte == 1 ? p.buttons1 : b.byte == 2 ? p.buttons2 : b.byte == 3 ? p.ps : p.touch;
            return (v & b.bit) ? 1.0f : 0.0f;
        }
    auto half = [](uint8_t v, bool positive) {
        float f = ((int)v - 128) / 127.0f;
        return std::clamp(positive ? f : -f, 0.0f, 1.0f);
    };
    if (in == "Left X-") return half(p.lx, false);
    if (in == "Left X+") return half(p.lx, true);
    if (in == "Left Y-") return half(p.ly, false);
    if (in == "Left Y+") return half(p.ly, true);
    if (in == "Right X-") return half(p.rx, false);
    if (in == "Right X+") return half(p.rx, true);
    if (in == "Right Y-") return half(p.ry, false);
    if (in == "Right Y+") return half(p.ry, true);
    if (in == "L2") return p.l2 / 255.0f;
    if (in == "R2") return p.r2 / 255.0f;
    // motion: not limited to 0..1 (g and degrees per second)
    auto pos = [](float v) { return std::max(0.0f, v); };
    if (in == "Accel Up") return pos(-p.accel[1]);
    if (in == "Accel Down") return pos(p.accel[1]);
    if (in == "Accel Left") return pos(p.accel[0]);
    if (in == "Accel Right") return pos(-p.accel[0]);
    if (in == "Accel Forward") return pos(p.accel[2]);
    if (in == "Accel Backward") return pos(-p.accel[2]);
    if (in == "Gyro Pitch Up") return pos(p.gyro[0]);
    if (in == "Gyro Pitch Down") return pos(-p.gyro[0]);
    if (in == "Gyro Yaw Left") return pos(-p.gyro[1]);
    if (in == "Gyro Yaw Right") return pos(p.gyro[1]);
    if (in == "Gyro Roll Left") return pos(-p.gyro[2]);
    if (in == "Gyro Roll Right") return pos(p.gyro[2]);
    return 0.0f;
}

// motion inputs read something while the controller lies still (gravity), so "press an
// input" leaves them out (they're bound with the Default button or typed in)
bool IsMotionInput(const std::string& in) { return in.compare(0, 6, "Accel ") == 0 || in.compare(0, 5, "Gyro ") == 0; }
std::atomic<bool> s_launcherFocused{ false };

// "Pad 3" -> 2, else -1
int PadSlot(const std::string& device)
{
    if (device.size() == 5 && device.compare(0, 4, "Pad ") == 0 && device[4] >= '1' && device[4] <= '4') return device[4] - '1';
    return -1;
}

float Axis(int16_t v, bool positive)
{
    float f = v / 32767.0f;
    return std::clamp(positive ? f : -f, 0.0f, 1.0f);
}

float PadValue(const PadState& p, const std::string& input)
{
    for (const PadButton& b : kPadButtons)
        if (input == b.name) return (p.buttons & b.bit) ? 1.0f : 0.0f;
    if (input == "Left X-") return Axis(p.lx, false);
    if (input == "Left X+") return Axis(p.lx, true);
    if (input == "Left Y-") return Axis(p.ly, false);
    if (input == "Left Y+") return Axis(p.ly, true);
    if (input == "Right X-") return Axis(p.rx, false);
    if (input == "Right X+") return Axis(p.rx, true);
    if (input == "Right Y-") return Axis(p.ry, false);
    if (input == "Right Y+") return Axis(p.ry, true);
    if (input == "LT") return p.lt / 255.0f;
    if (input == "RT") return p.rt / 255.0f;
    return 0.0f;
}

// (s_otherFocused: an Xbox game's own window, in front while this process bridges its
// controllers: runtime/external.cpp)
std::atomic<bool> s_otherFocused{ false };
bool KeyboardActive() { return Window_Focused() || s_launcherFocused || s_otherFocused; }

// the keyboard's inputs: letters, digits and the named keys of config.ini [Keyboard]
const std::vector<std::string>& KeyNames()
{
    static std::vector<std::string> names = [] {
        std::vector<std::string> v;
        for (char c = 'A'; c <= 'Z'; c++) v.push_back(std::string(1, c));
        for (char c = '0'; c <= '9'; c++) v.push_back(std::string(1, c));
        for (int vk = 1; vk < 256; vk++)
        {
            std::string n = Gamepad_KeyName(vk);
            if (n != "NONE" && n.size() > 1) v.push_back(n);
        }
        return v;
    }();
    return names;
}

// detection (Devices_DetectStart / Poll): the devices listened to, whether everything has been
// let go yet, what has been pressed so far and when the first press came
std::vector<std::string> s_detectDevices;
bool s_detectArmed = false;
std::vector<DetectedInput> s_detected;
double s_detectFirst = 0;
constexpr float kDetectThreshold = 0.55f;   // Dolphin's INPUT_DETECT_THRESHOLD
}   // namespace

void Devices_Update()
{
    std::lock_guard lk(s_mutex);
    for (int i = 0; i < 4; i++)
    {
        PadState st;
        s_padOn[i] = Pad_Read(i, st);
        s_pad[i] = s_padOn[i] ? st : PadState{};
    }
    int slots = DsuClient_Slots();
    s_dsu.assign(slots, DsuPad{});
    s_dsuOn.assign(slots, false);
    for (int i = 0; i < slots; i++) s_dsuOn[i] = DsuClient_Pad(i, s_dsu[i]);
#ifdef __ANDROID__
    {
        bool Android_Motion(float accel[3], float gyro[3]);
        s_phone = DsuPad{};
        s_phoneOn = Android_Motion(s_phone.accel, s_phone.gyro);
    }
#endif
}

std::vector<std::string> Devices_List()
{
    std::vector<std::string> out;
    std::lock_guard lk(s_mutex);
    for (int i = 0; i < 4; i++)
        if (s_padOn[i]) out.push_back(std::format("Pad {}", i + 1));
    out.push_back("Keyboard");
    for (size_t i = 0; i < s_dsuOn.size(); i++)
        if (s_dsuOn[i]) out.push_back(std::format("DSU {}", i + 1));
    if (s_phoneOn) out.push_back("Phone");
    return out;
}

std::vector<std::string> Devices_Inputs(const std::string& device)
{
    std::vector<std::string> out;
    if (PadSlot(device) >= 0)
    {
        for (const PadButton& b : kPadButtons) out.push_back(b.name);
        for (const char* a : kPadAxes) out.push_back(a);
    }
    else if (device == "Keyboard")
        out = KeyNames();
    else if (DsuSlot(device) >= 0)
    {
        for (const DsuButton& b : kDsuButtons) out.push_back(b.name);
        for (const char* a : kDsuAxes) out.push_back(a);
        for (const char* m : kDsuMotion) out.push_back(m);
    }
    else if (device == "Phone")
        for (const char* m : kDsuMotion) out.push_back(m);
    return out;
}

float Devices_Read(const std::string& device, const std::string& input)
{
    int slot = PadSlot(device);
    if (slot >= 0)
    {
        std::lock_guard lk(s_mutex);
        return s_padOn[slot] ? PadValue(s_pad[slot], input) : 0.0f;
    }
    if (device == "Keyboard" && KeyboardActive())
    {
        int vk = Gamepad_KeyCode(input);
        return vk && Key_Down(vk) ? 1.0f : 0.0f;
    }
    int dsu = DsuSlot(device);
    if (dsu >= 0)
    {
        std::lock_guard lk(s_mutex);
        return dsu < (int)s_dsuOn.size() && s_dsuOn[dsu] ? DsuValue(s_dsu[dsu], input) : 0.0f;
    }
    if (device == "Phone")
    {
        std::lock_guard lk(s_mutex);
        return s_phoneOn ? DsuValue(s_phone, input) : 0.0f;
    }
    return 0.0f;
}

bool Devices_Reachable(const std::string& device)
{
    if (device == "Keyboard") return KeyboardActive();
    const int slot = PadSlot(device), dsu = DsuSlot(device);
    std::lock_guard lk(s_mutex);
    if (slot >= 0) return s_padOn[slot];
    if (dsu >= 0) return dsu < (int)s_dsuOn.size() && s_dsuOn[dsu];
    return device == "Phone" && s_phoneOn;
}

std::string Devices_Describe(const std::string& device)
{
    int slot = PadSlot(device);
    if (slot >= 0)
    {
        bool on;
        {
            std::lock_guard lk(s_mutex);
            on = s_padOn[slot];
        }
        if (!on) return device + " (not connected)";
        return device + (Pad_PlayStation(slot) ? ": PlayStation controller" : ": controller");
    }
    if (device == "Keyboard") return "Keyboard and mouse";
    int dsu = DsuSlot(device);
    if (dsu >= 0)
    {
        std::lock_guard lk(s_mutex);
        bool on = dsu < (int)s_dsuOn.size() && s_dsuOn[dsu];
        return device + (on ? ": motion controller (DSU)" : " (not connected)");
    }
    if (device == "Phone") return "Phone: its motion sensors";
    return device;
}

void Devices_SetLauncherFocused(bool focused) { s_launcherFocused = focused; }
void Devices_SetOtherProgramFocused(bool focused) { s_otherFocused = focused; }

void Devices_DetectStart(const std::vector<std::string>& devices)
{
    s_detectDevices = devices;
    s_detectArmed = false;
    s_detected.clear();
    s_detectFirst = 0;
}

bool Devices_DetectPoll(std::vector<DetectedInput>& found)
{
    Devices_Update();
    double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    float any = 0.0f;
    bool heldDetected = false;
    for (const std::string& d : s_detectDevices)
        for (const std::string& in : Devices_Inputs(d))
        {
            if (IsMotionInput(in)) continue;
            float v = Devices_Read(d, in);
            any = std::max(any, v);
            if (!s_detectArmed || v < kDetectThreshold) continue;
            bool known = std::any_of(s_detected.begin(), s_detected.end(),
                                     [&](const DetectedInput& x) { return x.device == d && x.input == in; });
            if (!known)
            {
                if (s_detected.empty()) s_detectFirst = now;
                s_detected.push_back({ d, in });
            }
            heldDetected = true;
        }
    // first everything has to be let go (the button or click that started detecting)
    if (!s_detectArmed)
    {
        s_detectArmed = any < 0.3f;
        return false;
    }
    if (s_detected.empty()) return false;
    // done when what was pressed is let go again, or a second after the first press (a held
    // stick or trigger)
    for (const DetectedInput& x : s_detected)
        if (Devices_Read(x.device, x.input) >= 0.3f) heldDetected = true;
    if (heldDetected && now - s_detectFirst < 1.0) return false;
    found = s_detected;
    return true;
}
