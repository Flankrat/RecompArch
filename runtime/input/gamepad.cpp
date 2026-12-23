// SPDX-License-Identifier: GPL-3.0-or-later
// The PC side of every player's controller (gamepad.h): XInput-style pads with the
// config.ini bindings, keyboard and mouse for player 1, input scripts, --autopress and TAS.
#include "gamepad.h"
#include "../config.h"
#include "../tas/tas.h"
#include "../platform/input.h"
#include "../platform/platform.h"
#include "../platform/window.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

// Set by main.cpp for --autopress: player 1's A is tapped on its own every few seconds.
bool g_autoPress = false;

namespace
{
// Extra physical inputs past the 16 pad bits: the triggers held past their threshold.
constexpr uint32_t RAW_LT = 1u << 16;
constexpr uint32_t RAW_RT = 1u << 17;
// How far a trigger must go down to count as a held button.
constexpr float kTriggerPress = 0.6f;

// --- key names ------------------------------------------------------------------------------

struct NamedKey
{
    const char* name;
    int vk;
};
// Named keys of config.ini [Keyboard]. The order matters: Gamepad_HeldKey looks through it in
// this order, and a code listed twice is named by its first entry.
const NamedKey kNamedKeys[] = {
    { "SPACE", VK_SPACE },       { "ENTER", VK_RETURN },      { "BACKSPACE", VK_BACK },
    { "TAB", VK_TAB },           { "LSHIFT", VK_LSHIFT },     { "RSHIFT", VK_RSHIFT },
    { "LCTRL", VK_LCONTROL },    { "RCTRL", VK_RCONTROL },    { "LALT", VK_LMENU },
    { "RALT", VK_RMENU },        { "UP", VK_UP },             { "DOWN", VK_DOWN },
    { "LEFT", VK_LEFT },         { "RIGHT", VK_RIGHT },       { "INSERT", VK_INSERT },
    { "DELETE", VK_DELETE },     { "HOME_KEY", VK_HOME },     { "END", VK_END },
    { "PAGEUP", VK_PRIOR },      { "PAGEDOWN", VK_NEXT },     { "MOUSE1", VK_LBUTTON },
    { "MOUSE2", VK_RBUTTON },    { "MOUSE3", VK_MBUTTON },    { "MOUSE4", VK_XBUTTON1 },
    { "MOUSE5", VK_XBUTTON2 },   { "F1", VK_F1 },             { "F11", VK_F11 },
    { "F2", VK_F2 },             { "F3", VK_F3 },             { "F4", VK_F4 },
    { "F5", VK_F5 },             { "F6", VK_F6 },             { "F7", VK_F7 },
    { "F8", VK_F8 },             { "F9", VK_F9 },             { "F10", VK_F10 },
    { "F12", VK_F12 },           { "NUMPAD0", VK_NUMPAD0 },   { "NUMPAD1", VK_NUMPAD1 },
    { "NUMPAD2", VK_NUMPAD2 },   { "NUMPAD3", VK_NUMPAD3 },   { "NUMPAD4", VK_NUMPAD4 },
    { "NUMPAD5", VK_NUMPAD5 },   { "NUMPAD6", VK_NUMPAD6 },   { "NUMPAD7", VK_NUMPAD7 },
    { "NUMPAD8", VK_NUMPAD8 },   { "NUMPAD9", VK_NUMPAD9 },
};

// Upper-case copy of s without any whitespace (names are matched that way).
std::string Normalise(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    for (char c : s)
        if (!std::isspace((unsigned char)c)) out.push_back((char)std::toupper((unsigned char)c));
    return out;
}

// --- bindings -------------------------------------------------------------------------------

// A physical controller input by its config.ini name: the pad bits, or a trigger's extra bit.
uint32_t InputMaskForName(const std::string& text)
{
    struct Phys { const char* name; uint32_t bit; };
    static const Phys kPhys[] = {
        { "A", PAD_A },         { "B", PAD_B },         { "X", PAD_X },          { "Y", PAD_Y },
        { "LB", PAD_LB },       { "RB", PAD_RB },       { "START", PAD_START },  { "BACK", PAD_BACK },
        { "LS", PAD_LTHUMB },   { "RS", PAD_RTHUMB },   { "UP", PAD_DPAD_UP },   { "DOWN", PAD_DPAD_DOWN },
        { "LEFT", PAD_DPAD_LEFT }, { "RIGHT", PAD_DPAD_RIGHT }, { "LT", RAW_LT }, { "RT", RAW_RT },
    };
    std::string n = Normalise(text);
    for (const Phys& p : kPhys)
        if (n == p.name) return p.bit;
    return 0;
}

// The ten logical buttons that g_config.bind[0..9] and g_config.keys[0..9] stand for.
const uint16_t kActionButtons[10] = { PAD_A, PAD_X, PAD_B, PAD_Y, PAD_RB, PAD_LB, PAD_START, PAD_BACK, PAD_LTHUMB, PAD_RTHUMB };

// The parsed bindings; rebuilt from g_config on the next poll after a reload request.
std::mutex s_bindLock;                       // held while g_config.bind / keys are written or parsed
std::atomic<bool> s_reload{ true };          // bindings must be parsed again
uint32_t s_bindMask[12] = {};                // physical input of each bind entry
std::vector<int> s_keyLists[21];             // virtual keys of each keys entry

void ReloadIfAsked()
{
    if (!s_reload.exchange(false)) return;
    std::lock_guard<std::mutex> lock(s_bindLock);
    for (int i = 0; i < 12; i++) s_bindMask[i] = InputMaskForName(g_config.bind[i]);
    for (int i = 0; i < 21; i++) s_keyLists[i] = Gamepad_ParseKeys(g_config.keys[i]);
}

// One analog axis (-32768..32767) to -1..1 with its dead zone cut out and the rest rescaled.
float StickAxis(int16_t raw, int deadZone)
{
    int mag = std::abs((int)raw);
    if (mag < deadZone) return 0.0f;
    float v = std::min(1.0f, (float)(mag - deadZone) / (float)(32767 - deadZone));
    return raw < 0 ? -v : v;
}

// --- presence of the other players' pads ----------------------------------------------------

struct SlotCache
{
    bool known = false;      // asked at least once
    bool present = false;    // answer of the last ask
    uint64_t askedMs = 0;    // when it was asked
};
SlotCache s_slots[4];

// --- input script ---------------------------------------------------------------------------

struct TimedInput
{
    double start = 0, length = 0;   // seconds from the script's load
    uint16_t buttons = 0;
    bool sticks = false;            // the event sets lx, ly, rx, ry and rt
    float lx = 0, ly = 0, rx = 0, ry = 0, rt = 0;
    float px = -1, py = -1;         // absolute pointer, -1 = not set by this event
};
std::vector<TimedInput> s_timedInputs;
bool s_scriptLoaded = false;
uint64_t s_scriptStartMs = 0;

// A button name of an input script to its logical bit (0 if it isn't one).
uint16_t ScriptButton(const std::string& name)
{
    struct Btn { const char* name; uint16_t bit; };
    static const Btn kButtons[] = {
        { "A", PAD_A },         { "B", PAD_B },         { "X", PAD_X },          { "Y", PAD_Y },
        { "LB", PAD_LB },       { "RB", PAD_RB },       { "START", PAD_START },  { "BACK", PAD_BACK },
        { "UP", PAD_DPAD_UP },  { "DOWN", PAD_DPAD_DOWN }, { "LEFT", PAD_DPAD_LEFT }, { "RIGHT", PAD_DPAD_RIGHT },
        { "HOME", PAD_HOME },
    };
    for (const Btn& b : kButtons)
        if (name == b.name) return b.bit;
    return 0;
}

// One token of an event: NAME=value or a button name. Names are compared as written, so only
// the upper-case spellings count: "a" is no button, and "lx=" is not the LX axis.
void ScriptToken(const std::string& tok, TimedInput& ev)
{
    if (tok.empty()) return;
    size_t eq = tok.find('=');
    if (eq == std::string::npos)
    {
        ev.buttons |= ScriptButton(tok);
        return;
    }
    std::string key = tok.substr(0, eq);
    float value = std::strtof(tok.c_str() + eq + 1, nullptr);
    if (key == "PX") { ev.px = value; return; }
    if (key == "PY") { ev.py = value; return; }
    // any other NAME=value, known or not, makes this event own the sticks and the right
    // trigger; the axes it does not name stay 0
    ev.sticks = true;
    if (key == "LX") ev.lx = value;
    else if (key == "LY") ev.ly = value;
    else if (key == "RX") ev.rx = value;
    else if (key == "RY") ev.ry = value;
    else if (key == "RT") ev.rt = value;
}

// Player 1's state from the script at its current time.
void ScriptPoll(GamepadState& out)
{
    double now = (double)(Platform_TickMs() - s_scriptStartMs) / 1000.0;
    for (const TimedInput& ev : s_timedInputs)
    {
        if (now < ev.start || now >= ev.start + ev.length) continue;
        out.buttons |= ev.buttons;
        if (ev.sticks)
        {
            out.lx = ev.lx; out.ly = ev.ly;
            out.rx = ev.rx; out.ry = ev.ry;
            out.rt = ev.rt;
        }
        if (ev.px >= 0) out.px = ev.px;
        if (ev.py >= 0) out.py = ev.py;
    }
    out.connected = true;
}

// Whether any key of a parsed list is held.
bool AnyHeld(const std::vector<int>& keys)
{
    for (int vk : keys)
        if (Key_Down(vk)) return true;
    return false;
}

// The PC controller in slot i folded into out (bindings, triggers, sticks).
void ReadPad(int i, GamepadState& out)
{
    PadState pad;
    if (!Pad_Read(i, pad)) return;
    out.connected = true;
    float leftAnalog = pad.lt / 255.0f, rightAnalog = pad.rt / 255.0f;

    // Physical inputs: the pad's bits without its own home button, plus the trigger bits.
    uint32_t raw = pad.buttons & ~(uint32_t)PAD_HOME;
    if (pad.buttons & PAD_HOME) out.buttons |= PAD_HOME;
    if (leftAnalog > kTriggerPress) raw |= RAW_LT;
    if (rightAnalog > kTriggerPress) raw |= RAW_RT;
    // Back + Start together is Home rather than either button.
    if ((raw & PAD_BACK) && (raw & PAD_START))
    {
        raw &= ~(uint32_t)(PAD_BACK | PAD_START);
        out.buttons |= PAD_HOME;
    }

    // D-pad passes through; the ten actions follow their bindings.
    out.buttons |= raw & (PAD_DPAD_UP | PAD_DPAD_DOWN | PAD_DPAD_LEFT | PAD_DPAD_RIGHT);
    for (int a = 0; a < 10; a++)
        if (s_bindMask[a] && (raw & s_bindMask[a])) out.buttons |= kActionButtons[a];
    // Entry 10 drives the right trigger, 11 the left: analog when bound to that same trigger.
    out.rt = s_bindMask[10] == RAW_RT ? rightAnalog : ((s_bindMask[10] & raw) ? 1.0f : 0.0f);
    out.lt = s_bindMask[11] == RAW_LT ? leftAnalog : ((s_bindMask[11] & raw) ? 1.0f : 0.0f);

    out.lx = StickAxis(pad.lx, PAD_LEFT_THUMB_DEADZONE);
    out.ly = StickAxis(pad.ly, PAD_LEFT_THUMB_DEADZONE);
    out.rx = StickAxis(pad.rx, PAD_RIGHT_THUMB_DEADZONE);
    out.ry = StickAxis(pad.ry, PAD_RIGHT_THUMB_DEADZONE);
}

// Player 1's keyboard and mouse folded into out.
void ReadKeyboard(GamepadState& out)
{
    bool any = false;
    auto held = [&](int entry) {
        bool on = AnyHeld(s_keyLists[entry]);
        any = any || on;
        return on;
    };
    for (int a = 0; a < 10; a++)
        if (held(a)) out.buttons |= kActionButtons[a];
    if (held(10)) out.rt = 1.0f;   // thrust
    if (held(11)) out.lt = 1.0f;   // pull back
    if (held(12)) out.buttons |= PAD_HOME;
    if (held(13)) out.buttons |= PAD_DPAD_UP;
    if (held(14)) out.buttons |= PAD_DPAD_DOWN;
    if (held(15)) out.buttons |= PAD_DPAD_LEFT;
    if (held(16)) out.buttons |= PAD_DPAD_RIGHT;
    float up = held(17) ? 1.0f : 0.0f, down = held(18) ? 1.0f : 0.0f;
    float left = held(19) ? 1.0f : 0.0f, right = held(20) ? 1.0f : 0.0f;
    float x = right - left, y = up - down;
    if (x != 0 || y != 0)
    {
        out.lx = x;
        out.ly = y;
    }
    if (any) out.connected = true;
}
}   // namespace

int Gamepad_HeldKey()
{
    for (int c = 'A'; c <= 'Z'; c++)
        if (Key_Down(c)) return c;
    for (int c = '0'; c <= '9'; c++)
        if (Key_Down(c)) return c;
    for (const NamedKey& k : kNamedKeys)
        if (Key_Down(k.vk)) return k.vk;
    return 0;
}

bool Gamepad_IsConnected(int index)
{
    if (Tas_Active()) return index < Tas_Players();
    if (index == 0) return true;
    if (index < 0 || index > 3) return false;
    SlotCache& slot = s_slots[index];
    uint64_t now = Platform_TickMs();
    // An empty slot is slow to ask, so a missing pad is asked again only once a second.
    if (slot.known && !slot.present && now - slot.askedMs < 1000) return false;
    PadState unused;
    slot.present = Pad_Read(index, unused);
    slot.known = true;
    slot.askedMs = now;
    return slot.present;
}

int Gamepad_KeyCode(const std::string& name)
{
    std::string n = Normalise(name);
    if (n.size() == 1 && ((n[0] >= 'A' && n[0] <= 'Z') || (n[0] >= '0' && n[0] <= '9'))) return n[0];
    for (const NamedKey& k : kNamedKeys)
        if (n == k.name) return k.vk;
    return 0;
}

std::string Gamepad_KeyName(int vk)
{
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::string(1, (char)vk);
    for (const NamedKey& k : kNamedKeys)
        if (k.vk == vk) return k.name;
    return "NONE";
}

void Gamepad_LoadScript(const char* path)
{
    std::ifstream file(path);
    s_timedInputs.clear();
    std::string line;
    while (std::getline(file, line))
    {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        std::istringstream words(line);
        TimedInput ev;
        if (!(words >> ev.start >> ev.length)) continue;
        std::string group;
        while (words >> group)
        {
            // a group is tokens joined by '+'
            size_t from = 0;
            for (;;)
            {
                size_t plus = group.find('+', from);
                ScriptToken(group.substr(from, plus == std::string::npos ? std::string::npos : plus - from), ev);
                if (plus == std::string::npos) break;
                from = plus + 1;
            }
        }
        s_timedInputs.push_back(ev);
    }
    // script mode only with at least one event: a missing file or one without event lines
    // leaves normal input (pads, keyboard, mouse and rumble) as it is
    s_scriptLoaded = !s_timedInputs.empty();
    s_scriptStartMs = Platform_TickMs();
}

std::vector<int> Gamepad_ParseKeys(const std::string& list)
{
    std::vector<int> codes;
    size_t from = 0;
    for (;;)
    {
        size_t comma = list.find(',', from);
        int vk = Gamepad_KeyCode(list.substr(from, comma == std::string::npos ? std::string::npos : comma - from));
        if (vk) codes.push_back(vk);
        if (comma == std::string::npos) break;
        from = comma + 1;
    }
    return codes;
}

void Gamepad_Poll(int index, GamepadState& out)
{
    out = GamepadState{};
    if (Tas_Poll(index, out)) return;
    if (s_scriptLoaded && index == 0)
    {
        ScriptPoll(out);
        return;
    }
    ReloadIfAsked();
    if (g_autoPress && index == 0)
    {
        if (Platform_TickMs() % 3000 < 150) out.buttons |= PAD_A;
        out.connected = true;
    }
    if (index == 0 || Gamepad_IsConnected(index)) ReadPad(index, out);
    if (index == 0 && Window_Focused()) ReadKeyboard(out);
}

uint16_t Gamepad_RumbleStrength(int motor)
{
    return (uint16_t)(motor * std::clamp(g_config.rumbleStrength, 10, 100) / 100);
}

bool Gamepad_RumbleAllowed()
{
    return !Gamepad_Scripted() && Window_Handle() != nullptr && Window_Focused();
}

void Gamepad_ReloadBindings()
{
    s_reload = true;
}

bool Gamepad_Scripted()
{
    return s_scriptLoaded || g_autoPress || Tas_Active();
}

void Gamepad_SetBindings(const std::string (&bind)[12], const std::string (&keys)[21])
{
    {
        std::lock_guard<std::mutex> lock(s_bindLock);
        for (int i = 0; i < 12; i++) g_config.bind[i] = bind[i];
        for (int i = 0; i < 21; i++) g_config.keys[i] = keys[i];
    }
    Gamepad_ReloadBindings();
}

void Gamepad_StopRumble()
{
    for (int i = 0; i < 4; i++) Pad_SetRumble(i, 0, 0);
}
