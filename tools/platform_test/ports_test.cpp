// SPDX-License-Identifier: GPL-3.0-or-later
// Which player slot each PC controller has, with the system's own input.cpp on made-up controllers (stand-ins for SDL's
// calls and, on Windows, XInput's): the lowest free one when it is first plugged in, and that one until it is unplugged
// itself. Nobody moves up or makes room, and a controller that comes back has its slot again. A game that the hub starts
// has the hub's numbers, whatever is plugged in by then.
#ifdef _WIN32
#include "platform/win32/input.cpp"
#else
#include "platform/linux/input.cpp"
#endif

#include <algorithm>
#include <chrono>
#include <thread>

struct SDL_Gamepad
{
    SDL_JoystickID id;
    const char *name, *serial, *path;
    bool there;
};
static std::vector<SDL_Gamepad*> g_pads;           // every one that was ever plugged in

extern "C"
{
SDL_JoystickID SDLCALL SDL_GetGamepadID(SDL_Gamepad* p) { return p->id; }
const char* SDLCALL SDL_GetGamepadName(SDL_Gamepad* p) { return p->name; }
const char* SDLCALL SDL_GetGamepadSerial(SDL_Gamepad* p) { return p->serial; }
const char* SDLCALL SDL_GetGamepadPath(SDL_Gamepad* p) { return p->path; }
SDL_Gamepad* SDLCALL SDL_OpenGamepad(SDL_JoystickID id)
{
    for (SDL_Gamepad* p : g_pads)
        if (p->id == id) return p;
    return nullptr;
}
void SDLCALL SDL_CloseGamepad(SDL_Gamepad*) {}
bool SDLCALL SDL_RumbleGamepad(SDL_Gamepad*, Uint16, Uint16, Uint32) { return true; }
SDL_MouseButtonFlags SDLCALL SDL_GetMouseState(float*, float*) { return 0; }
const bool* SDLCALL SDL_GetKeyboardState(int*) { return nullptr; }
#ifdef _WIN32
SDL_GUID SDLCALL SDL_GetGamepadGUIDForID(SDL_JoystickID) { return {}; }
bool SDLCALL SDL_GamepadConnected(SDL_Gamepad* p) { return p->there; }
SDL_JoystickID* SDLCALL SDL_GetGamepads(int* count)
{
    auto* ids = static_cast<SDL_JoystickID*>(std::malloc(sizeof(SDL_JoystickID) * (g_pads.size() + 1)));
    *count = 0;
    for (SDL_Gamepad* p : g_pads)
        if (p->there) ids[(*count)++] = p->id;
    return ids;
}
void SDLCALL SDL_free(void* p) { std::free(p); }
bool SDLCALL SDL_SetGamepadPlayerIndex(SDL_Gamepad*, int) { return true; }
void SDLCALL SDL_UpdateGamepads(void) {}
bool SDLCALL SDL_SetHint(const char*, const char*) { return true; }
bool SDLCALL SDL_Init(SDL_InitFlags) { return true; }
const char* SDLCALL SDL_GetError(void) { return ""; }
void SDLCALL SDL_SetGamepadEventsEnabled(bool) {}
void SDLCALL SDL_SetJoystickEventsEnabled(bool) {}
#endif
}

#ifdef _WIN32
static bool g_xinput[4];                            // XInput's users that have a controller
static int g_shaken = -1;
DWORD WINAPI XInputGetState(DWORD user, XINPUT_STATE* state)
{
    if (user > 3 || !g_xinput[user]) return ERROR_DEVICE_NOT_CONNECTED;
    *state = {};
    state->Gamepad.wButtons = (WORD)(0x100 + user);
    return ERROR_SUCCESS;
}
DWORD WINAPI XInputSetState(DWORD user, XINPUT_VIBRATION*)
{
    g_shaken = (int)user;
    return g_xinput[user] ? ERROR_SUCCESS : ERROR_DEVICE_NOT_CONNECTED;
}
bool Gamepad_Scripted() { return false; }
#endif

#define CHECK(x) check((x), __LINE__, "ports_test.cpp: " #x)

// The pads by the letter that is their name's first; X with its user's number: 0 to 3
static std::string Slots()
{
#ifdef _WIN32
    std::this_thread::sleep_for(std::chrono::milliseconds(1300));   // (an empty XInput number is asked once a second)
    PadState any;
    for (int i = 0; i < 4; i++) Pad_Read(i, any);
#endif
    std::string out;
    for (int i = 0; i < 4; i++)
    {
        PadState s;
        const bool there = Pad_Read(i, s);
#ifdef _WIN32
        out += !there ? '-' : s_sdlSlot[i] ? s_sdlSlot[i]->name[0] : char('0' + (s.buttons & 3));
#else
        out += there ? s_openControllers[i]->name[0] : '-';
#endif
    }
    return out;
}
static void Plug(SDL_Gamepad& p, SDL_JoystickID id)     // (SDL gives a new number each time)
{
    p.id = id, p.there = true;
    if (std::find(g_pads.begin(), g_pads.end(), &p) == g_pads.end()) g_pads.push_back(&p);
#ifndef _WIN32
    SDL_Event e{};
    e.type = SDL_EVENT_GAMEPAD_ADDED, e.gdevice.which = id;
    Input_HandleEvent(e);
#endif
}
static void Pull(SDL_Gamepad& p)
{
    p.there = false;
#ifndef _WIN32
    SDL_Event e{};
    e.type = SDL_EVENT_GAMEPAD_REMOVED, e.gdevice.which = p.id;
    Input_HandleEvent(e);
#endif
}

void PortsTests(void (*check)(bool, int, const char*))
{
    static SDL_Gamepad a{ 0, "A pad", "11", "p1", false }, b{ 0, "B pad", nullptr, "p2", false }, c{ 0, "C pad", "33", "p3", false },
        same{ 0, "C pad", "33", "p4", false }, last{ 0, "E pad", "55", "p5", false };
    Plug(a, 1);
    CHECK(Slots() == "A---");                 // alone: player 1
    Plug(b, 2), Plug(c, 3);
    CHECK(Slots() == "ABC-");
    Pull(a);
    CHECK(Slots() == "-BC-");                 // nobody moves up
    Plug(a, 4);
    CHECK(Slots() == "ABC-");
    Pull(a), Pull(b), Pull(c);
    CHECK(Slots() == "----");
    Plug(c, 5);
    CHECK(Slots() == "--C-");                 // back before the others: still player 3
    b.path = "p9";                                  // plugged in somewhere else: its model tells
    Plug(b, 6);
    CHECK(Slots() == "-BC-");
    Plug(same, 7);
    CHECK(Slots() == "CBC-");                 // another one that says the same number about itself
    Plug(last, 8);
    CHECK(Slots() == "CBCE");
    Plug(a, 9);
    CHECK(Slots() == "CBCE");                 // a fifth one waits
    Pull(same), Pull(last), Pull(a);
    CHECK(Slots() == "-BC-");
    Pull(b), Pull(c);

    // a game: a program of its own, with the numbers the hub hands over ("" without a hub) and what is plugged in then
    const auto begins = [](const std::string& numbers) { PadPorts_TakeOver(numbers); };
    const auto over = [&] {
        for (SDL_Gamepad* p : g_pads)
            if (p->there) Pull(*p);
#ifdef _WIN32
        for (bool& x : g_xinput) x = false;
#endif
        return Slots() == "----";
    };
    CHECK(over());
    begins("");
    Plug(b, 20);
    CHECK(Slots() == "B---");                       // nothing known: one alone is player 1
    CHECK(over());
    begins("");
    Plug(a, 21), Slots(), Plug(b, 22), Slots(), Plug(c, 23);
    CHECK(Slots() == "ABC-");
    Pull(a);
    CHECK(Slots() == "-BC-");
    std::string hub = PadPorts_HandOver();
    CHECK(over());
    begins(hub);
    Plug(c, 24), Slots(), Plug(b, 25);
    CHECK(Slots() == "-BC-");                       // 2 and 3 without 1, whoever is found first: as the hub says
    Plug(a, 26);
    CHECK(Slots() == "ABC-");
    Pull(a), Pull(c);
    CHECK(Slots() == "-B--");
    hub = PadPorts_HandOver();
    CHECK(over());
    begins(hub);
    Plug(b, 27);
    CHECK(Slots() == "-B--");                       // only controller 2: player 2, and nobody is player 1
    Plug(last, 28);
    CHECK(Slots() == "EB--");                       // a new one: the lowest free number
    CHECK(over());
#ifdef _WIN32
    begins("");
    g_xinput[1] = true;
    CHECK(Slots() == "1---");                       // one alone is player 1, whatever number XInput gives it
    Pad_SetRumble(0, 1, 1);
    CHECK(g_shaken == 1 && !Pad_PlayStation(0));
    g_xinput[0] = true;
    CHECK(Slots() == "10--");                       // it doesn't make room
    g_xinput[1] = false;
    CHECK(Slots() == "-0--");
    hub = PadPorts_HandOver();
    CHECK(over());
    begins(hub);
    g_xinput[0] = true;
    CHECK(Slots() == "-0--");                       // the game says the same
    g_xinput[1] = true;
    CHECK(Slots() == "10--");
    CHECK(over());
    begins("");
    Plug(a, 30), Slots();
    g_xinput[0] = true;                             // the hub's order: first A, then the Xbox controller
    CHECK(Slots() == "A0--");
    hub = PadPorts_HandOver();
    CHECK(over());
    begins(hub);
    g_xinput[0] = true, Plug(a, 31);
    CHECK(Slots() == "A0--");
    CHECK(over());
    begins("");
    g_xinput[0] = g_xinput[2] = true, Plug(a, 32);
    CHECK(Slots() == "02A-");                       // without a hub: XInput's in their order, then the others
    CHECK(over());
#endif
}
