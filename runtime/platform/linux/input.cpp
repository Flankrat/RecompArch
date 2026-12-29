// SPDX-License-Identifier: GPL-3.0-or-later
// Input on Linux: controllers, the keyboard and the mouse are all read through SDL3. Controllers
// use SDL's gamepad API, so the virtual controllers that Steam Input sets up work as well. Each
// newly connected controller gets the lowest player slot that is still free, or the one it had
// before (input/pad_ports.h). Key bindings are stored as Windows virtual-key codes, and this
// file translates them to SDL scancodes.
#include "../input.h"
#include "sdl.h"
#include "../sdl_gamepad.h"
#include "../../input/gamepad.h"
#include "../../input/pad_ports.h"
#include "../../log.h"
#include <mutex>
#include <utility>
#include <vector>

namespace
{
// The four player slots. Connects and disconnects come in on the main thread, the game reads
// from its own thread, so every access holds the mutex.
std::mutex s_padLock;
SDL_Gamepad* s_openControllers[4] = {};
std::string s_ids[4];     // SdlGamepad_Id of each
std::vector<SDL_Gamepad*> s_waiting;   // opened ones without a slot: all are taken, or it has to wait (input/pad_ports.h)

// Gives the waiting gamepads the slots they may have; the hub's go to those its game says first
// (PadPorts::Take). s_padLock held; cheap when there is nothing to do.
void GiveSlots()
{
    static unsigned seen = 0;
    if (const unsigned moves = g_padPorts.Moves(); seen != moves)
    {
        seen = moves;
        SDL_Gamepad* pads[4];
        std::string ids[4];
        for (int i = 0; i < 4; i++) pads[i] = std::exchange(s_openControllers[i], nullptr), ids[i].swap(s_ids[i]);
        for (int i = 0; i < 4; i++)
        {
            if (!pads[i]) continue;
            const int slot = g_padPorts.PortOf(ids[i]);
            if (slot < 0)
            {
                s_waiting.push_back(pads[i]);
                continue;
            }
            s_openControllers[slot] = pads[i];
            s_ids[slot] = ids[i];
            if (slot != i) LOG_INFO("controller in slot {} has slot {} in the game, and here now", i + 1, slot + 1);
        }
    }
    for (size_t k = 0; k < s_waiting.size();)
    {
        SDL_Gamepad* pad = s_waiting[k];
        const std::string which = SdlGamepad_Id(pad);
        const int i = g_padPorts.Arrive(which);
        if (i < 0)
        {
            k++;
            continue;
        }
        s_waiting.erase(s_waiting.begin() + (std::ptrdiff_t)k);
        k = 0;   // (and those that waited for it)
        s_openControllers[i] = pad;
        s_ids[i] = which;
        const char* name = SDL_GetGamepadName(pad);
        LOG_INFO("controller in slot {}: {}", i + 1, name ? name : "?");
    }
}

// Closes the gamepads that `gone` says are no longer there, and frees their slots (s_padLock held)
template <class Gone> void DropPads(Gone gone)
{
    for (int i = 0; i < 4; i++)
    {
        if (!s_openControllers[i] || !gone(s_openControllers[i])) continue;
        SDL_CloseGamepad(s_openControllers[i]);
        s_openControllers[i] = nullptr;
        g_padPorts.Leave(s_ids[i]);
        LOG_INFO("controller in slot {} was disconnected", i + 1);
    }
    for (size_t k = 0; k < s_waiting.size();)
    {
        if (!gone(s_waiting[k]))
        {
            k++;
            continue;
        }
        SDL_CloseGamepad(s_waiting[k]);
        s_waiting.erase(s_waiting.begin() + (std::ptrdiff_t)k);
    }
}

// A gamepad was disconnected: free the slot that held it.
void CloseAndFreeSlot(SDL_JoystickID id)
{
    std::lock_guard<std::mutex> lock(s_padLock);
    DropPads([id](SDL_Gamepad* p) { return SDL_GetGamepadID(p) == id; });
    GiveSlots();
}

// Opens every gamepad that is plugged in and not open yet, and gives them their slots. All at once,
// so that none that comes first in SDL's order takes the slot of one that comes later. (One that
// went and came back may be both here: its event is still to come, and it isn't a second one.)
void LookForPads()
{
    std::lock_guard<std::mutex> lock(s_padLock);
    DropPads([](SDL_Gamepad* p) { return !SDL_GamepadConnected(p); });
    const auto open = [](SDL_JoystickID id) {
        for (SDL_Gamepad* p : s_openControllers)
            if (p && SDL_GetGamepadID(p) == id) return true;
        for (SDL_Gamepad* p : s_waiting)
            if (SDL_GetGamepadID(p) == id) return true;
        return false;
    };
    int count = 0;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&count))
    {
        for (int k = 0; k < count; k++)
            if (!open(ids[k]))
                if (SDL_Gamepad* pad = SDL_OpenGamepad(ids[k])) s_waiting.push_back(pad);
        SDL_free(ids);
    }
    GiveSlots();
    g_padPorts.Looked();
}

// The SDL scancode for a Windows virtual-key code (SDL_SCANCODE_UNKNOWN if none).
SDL_Scancode ScancodeFor(int vk)
{
    if (vk >= 'A' && vk <= 'Z') return (SDL_Scancode)(SDL_SCANCODE_A + (vk - 'A'));
    if (vk >= '1' && vk <= '9') return (SDL_Scancode)(SDL_SCANCODE_1 + (vk - '1'));
    if (vk == '0') return SDL_SCANCODE_0;
    if (vk >= VK_F1 && vk <= VK_F12) return (SDL_Scancode)(SDL_SCANCODE_F1 + (vk - VK_F1));
    if (vk >= VK_NUMPAD1 && vk <= VK_NUMPAD9) return (SDL_Scancode)(SDL_SCANCODE_KP_1 + (vk - VK_NUMPAD1));
    switch (vk)
    {
    case VK_NUMPAD0: return SDL_SCANCODE_KP_0;
    case VK_SPACE: return SDL_SCANCODE_SPACE;
    case VK_RETURN: return SDL_SCANCODE_RETURN;
    case VK_BACK: return SDL_SCANCODE_BACKSPACE;
    case VK_TAB: return SDL_SCANCODE_TAB;
    case VK_ESCAPE: return SDL_SCANCODE_ESCAPE;
    case VK_LSHIFT: return SDL_SCANCODE_LSHIFT;
    case VK_RSHIFT: return SDL_SCANCODE_RSHIFT;
    case VK_LCONTROL: return SDL_SCANCODE_LCTRL;
    case VK_RCONTROL: return SDL_SCANCODE_RCTRL;
    case VK_LMENU: return SDL_SCANCODE_LALT;
    case VK_RMENU: return SDL_SCANCODE_RALT;
    case VK_UP: return SDL_SCANCODE_UP;
    case VK_DOWN: return SDL_SCANCODE_DOWN;
    case VK_LEFT: return SDL_SCANCODE_LEFT;
    case VK_RIGHT: return SDL_SCANCODE_RIGHT;
    case VK_INSERT: return SDL_SCANCODE_INSERT;
    case VK_DELETE: return SDL_SCANCODE_DELETE;
    case VK_HOME: return SDL_SCANCODE_HOME;
    case VK_END: return SDL_SCANCODE_END;
    case VK_PRIOR: return SDL_SCANCODE_PAGEUP;
    case VK_NEXT: return SDL_SCANCODE_PAGEDOWN;
    default: return SDL_SCANCODE_UNKNOWN;
    }
}
}  // namespace

void Input_HandleEvent(const SDL_Event& event)
{
    // Only connects and disconnects matter here; buttons and sticks are read on demand.
    // (somebody the hub knew may be gone: then no such event comes, and any other one starts the look)
    if (event.type == SDL_EVENT_GAMEPAD_ADDED || g_padPorts.WantsLook())
        LookForPads();
    if (event.type == SDL_EVENT_GAMEPAD_REMOVED)
        CloseAndFreeSlot(event.gdevice.which);
}

bool Key_Down(int virtualKey)
{
    // Mouse buttons come from SDL's mouse state.
    SDL_MouseButtonFlags mask = 0;
    switch (virtualKey)
    {
    case VK_LBUTTON: mask = SDL_BUTTON_LMASK; break;
    case VK_RBUTTON: mask = SDL_BUTTON_RMASK; break;
    case VK_MBUTTON: mask = SDL_BUTTON_MMASK; break;
    case VK_XBUTTON1: mask = SDL_BUTTON_X1MASK; break;
    case VK_XBUTTON2: mask = SDL_BUTTON_X2MASK; break;
    default: break;
    }
    if (mask) return (SDL_GetMouseState(nullptr, nullptr) & mask) != 0;
    // Keys come from SDL's keyboard state array.
    SDL_Scancode sc = ScancodeFor(virtualKey);
    if (sc == SDL_SCANCODE_UNKNOWN) return false;
    int count = 0;
    const bool* keys = SDL_GetKeyboardState(&count);
    return keys && (int)sc < count && keys[sc];
}

bool Pad_PlayStation(int port)
{
    std::lock_guard<std::mutex> lock(s_padLock);
    return port >= 0 && port < 4 && s_openControllers[port] && SdlGamepad_PlayStation(s_openControllers[port]);
}

bool Pad_Read(int port, PadState& snapshot)
{
    std::lock_guard<std::mutex> lock(s_padLock);
    GiveSlots();
    if (port < 0 || port >= 4 || !s_openControllers[port]) return false;
    SdlGamepad_Read(s_openControllers[port], snapshot);
    return true;
}

void Pad_SetRumble(int port, uint16_t lowMotor, uint16_t highMotor)
{
    std::lock_guard<std::mutex> lock(s_padLock);
    if (port < 0 || port >= 4 || !s_openControllers[port]) return;
    // SDL turns the rumble off by itself once the given duration has passed, but the game
    // switches the motor on and expects it to keep going until it switches it off again. So a
    // running motor gets the longest duration SDL takes (0xFFFF ms), and strength 0 stops it.
    uint32_t duration = (lowMotor || highMotor) ? 0xFFFF : 0;
    SDL_RumbleGamepad(s_openControllers[port], lowMotor, highMotor, duration);
}
