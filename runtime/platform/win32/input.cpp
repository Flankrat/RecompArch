// SPDX-License-Identifier: GPL-3.0-or-later
#include "../input.h"
#include "../sdl_gamepad.h"
#include "../../input/gamepad.h"
#include "../../input/pad_ports.h"
#include "../../log.h"
#include <atomic>
#include <cstdlib>
#include <imgui.h>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include <windows.h>
#include <Xinput.h>
// Controllers on Windows. XInput has Xbox pads and anything else that presents itself as one; every
// other controller (PlayStation, Switch, generic HID pads) is opened through SDL3. Each gets the
// lowest free player slot, XInput's first and in the order of its own numbers, and keeps it until
// it is unplugged (input/pad_ports.h). The keyboard is read with GetAsyncKeyState.

namespace
{
// ---------------------------------------------------------------- XInput

// What we last learned about one XInput user
struct XInputSlot
{
    ULONGLONG checkedAt = 0;   // GetTickCount64 of the last XInputGetState call
    bool connected = false;    // that call found a controller
    bool checked = false;      // the slot has been asked at least once
};
XInputSlot s_xinput[4];

// Reads XInput user `slot` into `state`. Asking XInput about a slot with nothing in it takes
// a long time, so a slot that was empty last time is asked again only after a second has
// passed, unless `force` is set. True when a controller answered.
bool QuerySlotState(int slot, XINPUT_STATE& state, bool force)
{
    XInputSlot& s = s_xinput[slot];
    ULONGLONG now = GetTickCount64();
    // (empty last time and asked less than 1000 ms ago: assume it is still empty)
    if (!force && s.checked && !s.connected && now - s.checkedAt < 1000) return false;
    ZeroMemory(&state, sizeof(state));
    bool connected = XInputGetState((DWORD)slot, &state) == ERROR_SUCCESS;
    s.connected = connected;
    s.checkedAt = now;
    s.checked = true;
    return connected;
}

std::recursive_mutex s_sdlLock;              // guards everything below, and who has which player slot
std::atomic<int> s_userIn[4] = { -1, -1, -1, -1 };   // the XInput user in each player slot, -1: none
std::atomic<ULONGLONG> s_xinputNextScan{ 0 };
bool s_xinputWaits = false;                  // one of its pads has no slot: all are taken, or it has to wait
// What input/pad_ports.h knows an XInput pad by: XInput's number is all that it says about one
std::string XInputId(int user) { return "XInput\n" + std::to_string(user) + "\n"; }
void TakeMoves();

// Gives XInput's pads their player slots, at most every 250 ms. User 0 is always asked, so that
// player 1's pad is found soon.
void XInputScan()
{
    const ULONGLONG now = GetTickCount64();
    if (now < s_xinputNextScan) return;   // (most reads don't wait for the lock: opening an SDL pad takes a while)
    std::lock_guard<std::recursive_mutex> lock(s_sdlLock);
    if (now < s_xinputNextScan) return;
    s_xinputNextScan = now + 250;
    TakeMoves();
    s_xinputWaits = false;
    for (int user = 0; user < 4; user++)
    {
        const std::string id = XInputId(user);
        XINPUT_STATE state;
        const bool there = QuerySlotState(user, state, user == 0);
        const int had = g_padPorts.PortOf(id);
        if (there == (had >= 0)) continue;
        if (there)
        {
            const int slot = g_padPorts.Arrive(id);
            if (slot < 0)
            {
                s_xinputWaits = true;
                continue;
            }
            s_userIn[slot] = user;
            LOG_INFO("Controller {} connected through XInput (its number {})", slot + 1, user + 1);
        }
        else
        {
            g_padPorts.Leave(id);
            s_userIn[had] = -1;
            LOG_INFO("Controller {} removed (XInput's number {})", had + 1, user + 1);
        }
    }
}

// ---------------------------------------------------------------- SDL3 (non-XInput pads)

bool s_sdlReady = false;                     // SDL's gamepad subsystem is running
bool s_sdlFailed = false;                    // starting it failed (or is not wanted): don't retry
SDL_Gamepad* s_sdlSlot[4] = {};              // the SDL pad given to each player slot
std::string s_sdlId[4];                      // SdlGamepad_Id of each
std::vector<SDL_Gamepad*> s_sdlWaiting;      // opened pads that have no slot yet (all were taken)
ULONGLONG s_sdlUpdatedAt = 0;                // last SDL_UpdateGamepads
ULONGLONG s_sdlScannedAt = 0;   // when we last looked for pads being plugged in or out
bool s_sdlScannedOnce = false;

// Starts SDL's gamepad support the first time it is needed. A failure is remembered so it is
// not tried again on every read.
bool SdlStart()
{
    if (s_sdlReady) return true;
    if (s_sdlFailed) return false;
    // Automated runs (scripted input, UI screenshots) leave real controllers alone: just
    // opening a PlayStation pad through SDL changes the colour of its light bar.
    if (Gamepad_Scripted() || std::getenv("RECOMP_UI_SHOT"))
    {
        s_sdlFailed = true;
        return false;
    }
    // keep reading the pads even while some other window has the focus
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    // Xbox pads are XInput's; SDL must not open them a second time
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_XBOX, "0");
    // real Wii Remotes have their own driver (input/wiimote_real.cpp)
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_WII, "0");
    // the GameCube controller adapter has its own driver (input/gc_adapter.cpp)
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_GAMECUBE, "0");
    // no Raw Input, Windows.Gaming.Input or GameInput back ends: they would show XInput pads again
    SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, "0");
    SDL_SetHint(SDL_HINT_JOYSTICK_WGI, "0");
    SDL_SetHint(SDL_HINT_JOYSTICK_GAMEINPUT, "0");
    if (!SDL_Init(SDL_INIT_GAMEPAD))
    {
        LOG_WARN("SDL could not start its controller support, only XInput controllers will work: {}", SDL_GetError());
        s_sdlFailed = true;
        return false;
    }
    // pads are read by polling (SDL_UpdateGamepads), so no event queue is filled
    SDL_SetGamepadEventsEnabled(false);
    SDL_SetJoystickEventsEnabled(false);
    s_sdlReady = true;
    return true;
}

// SDL's own XInput driver marks its pads with an 'x' in byte 14 of the GUID. Those are left
// to XInput (we read them there) and never opened through SDL.
bool SdlIsXInputPad(SDL_JoystickID id)
{
    SDL_GUID guid = SDL_GetGamepadGUIDForID(id);
    return guid.data[14] == 'x';
}

// Whether the pad with this instance id is already open (in a slot or waiting for one)
bool SdlAlreadyOpen(SDL_JoystickID id)
{
    for (SDL_Gamepad* p : s_sdlSlot)
        if (p && SDL_GetGamepadID(p) == id) return true;
    for (SDL_Gamepad* p : s_sdlWaiting)
        if (SDL_GetGamepadID(p) == id) return true;
    return false;
}

// A pad's name for the log
const char* SdlName(SDL_Gamepad* pad)
{
    const char* name = SDL_GetGamepadName(pad);
    return name ? name : "?";
}

// Closes a pad; one that had a player slot (slot >= 0) is logged as gone
void SdlClose(SDL_Gamepad* pad, int slot)
{
    if (slot >= 0) LOG_INFO("Controller {} removed: {}", slot + 1, SdlName(pad));
    SDL_CloseGamepad(pad);
}

// The hub took its game's numbers (PadPorts::Take): everybody goes to the slot they say
// (s_sdlLock held)
void TakeMoves()
{
    static unsigned seen = 0;
    const unsigned moves = g_padPorts.Moves();
    if (seen == moves) return;
    seen = moves;
    for (auto& user : s_userIn) user = -1;
    for (int user = 0; user < 4; user++)
        if (const int slot = g_padPorts.PortOf(XInputId(user)); slot >= 0) s_userIn[slot] = user;
    SDL_Gamepad* pads[4];
    std::string ids[4];
    for (int i = 0; i < 4; i++) pads[i] = std::exchange(s_sdlSlot[i], nullptr), ids[i].swap(s_sdlId[i]);
    for (int i = 0; i < 4; i++)
    {
        if (!pads[i]) continue;
        const int slot = g_padPorts.PortOf(ids[i]);
        if (slot < 0)
        {
            s_sdlWaiting.push_back(pads[i]);
            continue;
        }
        s_sdlSlot[slot] = pads[i];
        s_sdlId[slot] = ids[i];
        if (slot == i) continue;
        SDL_SetGamepadPlayerIndex(pads[i], slot);
        LOG_INFO("Controller {} is controller {} in the game, and here now: {}", i + 1, slot + 1, SdlName(pads[i]));
    }
}

// Looks for pads that were plugged in or pulled out, and gives the player slots that are free
// to SDL pads.
void SdlScan()
{
    XInputScan();   // (its pads first)
    TakeMoves();

    // drop pads that are no longer there
    for (int i = 0; i < 4; i++)
        if (s_sdlSlot[i] && !SDL_GamepadConnected(s_sdlSlot[i]))
        {
            SdlClose(s_sdlSlot[i], i);
            s_sdlSlot[i] = nullptr;
            g_padPorts.Leave(s_sdlId[i]);
        }
    for (size_t k = 0; k < s_sdlWaiting.size();)
    {
        if (!SDL_GamepadConnected(s_sdlWaiting[k]))
        {
            SdlClose(s_sdlWaiting[k], -1);   // (it never had a slot: nothing to log)
            s_sdlWaiting.erase(s_sdlWaiting.begin() + (std::ptrdiff_t)k);
        }
        else
            k++;
    }

    // open new pads (not XInput's, not open yet); they wait at the back of the list
    int count = 0;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&count))
    {
        for (int k = 0; k < count; k++)
        {
            if (SdlIsXInputPad(ids[k]) || SdlAlreadyOpen(ids[k])) continue;
            if (SDL_Gamepad* pad = SDL_OpenGamepad(ids[k])) s_sdlWaiting.push_back(pad);
        }
        SDL_free(ids);
    }

    // fill the free slots from the front of the waiting list (one that has to wait doesn't hold up
    // the others: they may be the ones it waits for)
    for (size_t k = 0; k < s_sdlWaiting.size();)
    {
        SDL_Gamepad* pad = s_sdlWaiting[k];
        const std::string id = SdlGamepad_Id(pad);
        const int i = g_padPorts.Arrive(id);
        if (i < 0)
        {
            k++;
            continue;
        }
        s_sdlWaiting.erase(s_sdlWaiting.begin() + (std::ptrdiff_t)k);
        k = 0;   // (and those that waited for it)
        s_sdlSlot[i] = pad;
        s_sdlId[i] = id;
        SDL_SetGamepadPlayerIndex(pad, i);   // (lights the matching player LED, where the pad has them)
        LOG_INFO("Controller {} connected through SDL: {}", i + 1, SdlName(pad));
    }
    g_padPorts.Looked();
    if (s_xinputWaits)   // (whom it waited for may have been found just now)
    {
        s_xinputNextScan = 0;
        XInputScan();
    }
}

// Brings SDL's pad state up to date (caller holds s_sdlLock): reads the pads at most every
// 2 ms and looks for added/removed pads at most every 250 ms. False when SDL isn't available.
bool SdlUpdate()
{
    if (!SdlStart())
    {
        g_padPorts.Looked();   // (XInput's are all there are)
        return false;
    }
    ULONGLONG now = GetTickCount64();
    if (now - s_sdlUpdatedAt >= 2)
    {
        SDL_UpdateGamepads();
        s_sdlUpdatedAt = now;
    }
    if (!s_sdlScannedOnce || now - s_sdlScannedAt >= 250)
    {
        SdlScan();
        s_sdlScannedAt = now;
        s_sdlScannedOnce = true;
    }
    return true;
}

// The SDL pad ImGui should follow: the one in the lowest slot, else the first waiting one
SDL_Gamepad* SdlPadForUi()
{
    for (SDL_Gamepad* p : s_sdlSlot)
        if (p) return p;
    return s_sdlWaiting.empty() ? nullptr : s_sdlWaiting.front();
}

// 0..1 for how far an axis value has moved from `from` towards `to` (either direction)
float AxisAmount(Sint16 value, float from, float to)
{
    float v = ((float)value - from) / (to - from);
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}
}   // namespace

// Called once per ImGui frame (from ui.cpp's UiBackend_NewFrame, after ImGui's Win32 backend).
// That backend only knows XInput user 0; without such a pad the menus follow the first SDL pad
// instead, fed to ImGui here as gamepad keys.
void Pad_PushMenuNavigation()
{
    // (looked at in any case: the hub has to know who has which slot, to hand it to its game)
    XInputScan();
    std::lock_guard<std::recursive_mutex> lock(s_sdlLock);
    const bool sdl = SdlUpdate();
    XINPUT_STATE state;
    if (QuerySlotState(0, state, false) || !sdl) return;   // (ImGui's backend reads XInput's first itself)
    SDL_Gamepad* pad = SdlPadForUi();
    if (!pad) return;
    ImGuiIO& io = ImGui::GetIO();
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;

    // buttons: on or off
    static const struct { ImGuiKey key; SDL_GamepadButton button; } kDigital[] = {
        { ImGuiKey_GamepadStart, SDL_GAMEPAD_BUTTON_START },
        { ImGuiKey_GamepadBack, SDL_GAMEPAD_BUTTON_BACK },
        { ImGuiKey_GamepadFaceDown, SDL_GAMEPAD_BUTTON_SOUTH },
        { ImGuiKey_GamepadFaceRight, SDL_GAMEPAD_BUTTON_EAST },
        { ImGuiKey_GamepadFaceLeft, SDL_GAMEPAD_BUTTON_WEST },
        { ImGuiKey_GamepadFaceUp, SDL_GAMEPAD_BUTTON_NORTH },
        { ImGuiKey_GamepadDpadLeft, SDL_GAMEPAD_BUTTON_DPAD_LEFT },
        { ImGuiKey_GamepadDpadRight, SDL_GAMEPAD_BUTTON_DPAD_RIGHT },
        { ImGuiKey_GamepadDpadUp, SDL_GAMEPAD_BUTTON_DPAD_UP },
        { ImGuiKey_GamepadDpadDown, SDL_GAMEPAD_BUTTON_DPAD_DOWN },
        { ImGuiKey_GamepadL1, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER },
        { ImGuiKey_GamepadR1, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER },
        { ImGuiKey_GamepadL3, SDL_GAMEPAD_BUTTON_LEFT_STICK },
        { ImGuiKey_GamepadR3, SDL_GAMEPAD_BUTTON_RIGHT_STICK },
    };
    for (const auto& d : kDigital) io.AddKeyEvent(d.key, SDL_GetGamepadButton(pad, d.button));

    // triggers and stick directions: an amount 0..1 between a starting value (dead zone) and
    // the end of the axis; SDL's axes are positive to the right and downwards
    static const struct { ImGuiKey key; SDL_GamepadAxis axis; float from, to; } kAnalog[] = {
        { ImGuiKey_GamepadL2, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 3900.0f, 32767.0f },
        { ImGuiKey_GamepadR2, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 3900.0f, 32767.0f },
        { ImGuiKey_GamepadLStickLeft, SDL_GAMEPAD_AXIS_LEFTX, -7849.0f, -32768.0f },
        { ImGuiKey_GamepadLStickRight, SDL_GAMEPAD_AXIS_LEFTX, 7849.0f, 32767.0f },
        { ImGuiKey_GamepadLStickUp, SDL_GAMEPAD_AXIS_LEFTY, -7849.0f, -32768.0f },
        { ImGuiKey_GamepadLStickDown, SDL_GAMEPAD_AXIS_LEFTY, 7849.0f, 32767.0f },
        { ImGuiKey_GamepadRStickLeft, SDL_GAMEPAD_AXIS_RIGHTX, -7849.0f, -32768.0f },
        { ImGuiKey_GamepadRStickRight, SDL_GAMEPAD_AXIS_RIGHTX, 7849.0f, 32767.0f },
        { ImGuiKey_GamepadRStickUp, SDL_GAMEPAD_AXIS_RIGHTY, -7849.0f, -32768.0f },
        { ImGuiKey_GamepadRStickDown, SDL_GAMEPAD_AXIS_RIGHTY, 7849.0f, 32767.0f },
    };
    for (const auto& a : kAnalog)
    {
        float v = AxisAmount(SDL_GetGamepadAxis(pad, a.axis), a.from, a.to);
        io.AddKeyAnalogEvent(a.key, v > 0.1f, v);
    }
}

bool Pad_PlayStation(int index)
{
    // (an XInput pad in that slot is never a PlayStation one)
    if (index < 0 || index > 3 || s_userIn[index] >= 0) return false;
    std::lock_guard<std::recursive_mutex> lock(s_sdlLock);
    return s_sdlReady && s_sdlSlot[index] && SdlGamepad_PlayStation(s_sdlSlot[index]);
}

bool Pad_Read(int index, PadState& out)
{
    if (static_cast<unsigned>(index) > 3u) return false;   // only slots 0..3 exist (negatives wrap high)
    XInputScan();
    XINPUT_STATE state;
    if (const int user = s_userIn[index]; user >= 0)
    {
        if (!QuerySlotState(user, state, false)) return false;
        const XINPUT_GAMEPAD& g = state.Gamepad;
        out.buttons = g.wButtons;   // (PAD_* bits use XInput's values)
        out.lx = g.sThumbLX;
        out.ly = g.sThumbLY;
        out.rx = g.sThumbRX;
        out.ry = g.sThumbRY;
        out.lt = g.bLeftTrigger;
        out.rt = g.bRightTrigger;
        return true;
    }
    // else an SDL pad that has this slot
    std::lock_guard<std::recursive_mutex> lock(s_sdlLock);
    if (!SdlUpdate() || !s_sdlSlot[index]) return false;
    SdlGamepad_Read(s_sdlSlot[index], out);
    return true;
}

void Pad_SetRumble(int index, uint16_t low, uint16_t high)
{
    if (static_cast<unsigned>(index) > 3u) return;   // no such slot
    if (const int user = s_userIn[index]; user >= 0)
    {
        XINPUT_VIBRATION vibration{ low, high };
        XInputSetState((DWORD)user, &vibration);
        return;
    }

    // An SDL pad. Turning the motors off is also done by the crash handler, which must never
    // block on the lock (another thread may hold it forever): then only try it.
    std::unique_lock<std::recursive_mutex> lock(s_sdlLock, std::defer_lock);
    bool stopping = low == 0 && high == 0;
    if (stopping)
    {
        if (!lock.try_lock()) return;
    }
    else
        lock.lock();
    if (s_sdlReady && s_sdlSlot[index])
        SDL_RumbleGamepad(s_sdlSlot[index], low, high, stopping ? 0 : 0xFFFF);   // (runs until changed again)
}

bool Key_Down(int vk)
{
    // (the high bit: the key is down right now)
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}
