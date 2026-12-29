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
#ifdef _WIN32
SDL_GUID SDLCALL SDL_GetGamepadGUIDForID(SDL_JoystickID) { return {}; }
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
    Plug(b, 6);
    CHECK(Slots() == "-BC-");
    Plug(same, 7);
    CHECK(Slots() == "CBC-");                 // another one that says the same number about itself
    Plug(last, 8);
    CHECK(Slots() == "CBCE");
    Plug(a, 9);
    CHECK(Slots() == "CBCE");                 // a fifth one waits
    Pull(last);
    CHECK(Slots() == "CBCA");                 // until there is a free one
    Pull(same), Pull(a);
    CHECK(Slots() == "-BC-");
    Pull(b), Pull(c);
    CHECK(Slots() == "----");
    a.path = "p8";                                  // plugged in somewhere else: its number tells
    Plug(a, 12);
    CHECK(Slots() == "---A");
    Pull(a);

    // a game: a program of its own, with the numbers the hub hands over ("" without a hub) and what is plugged in then
    // (it waits for the hub's as long as the test wants: gives() ends that)
    const auto begins = [](const std::string& numbers) { PadPorts::s_waitMs = 1000000000, PadPorts_TakeOver(numbers); };
    const auto gives = [] { PadPorts::s_waitMs = 0; };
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

    // several ports are free, and a new one comes that is only the same model as somebody who left: the lowest free
    // number, not that one's
    static SDL_Gamepad d1{ 0, "D pad", "71", "q1", false }, d2{ 0, "D pad", "72", "q2", false }, d3{ 0, "D pad", "73", "q3", false },
        n1{ 0, "N pad", nullptr, "r1", false }, n2{ 0, "N pad", nullptr, "r2", false };
    begins("");
    Plug(a, 40), Slots(), Plug(d1, 41), Slots(), Plug(d2, 42);
    CHECK(Slots() == "ADD-");
    Pull(a), Slots(), Pull(d1), Slots(), Pull(d2);
    CHECK(Slots() == "----");
    Plug(d3, 43);
    CHECK(Slots() == "D---");
    CHECK(over());
    begins("");
    Plug(a, 44), Slots(), Plug(n1, 45);             // (no serial number: the place where it was plugged in)
    CHECK(Slots() == "AN--");
    Pull(a), Slots(), Pull(n1);
    CHECK(Slots() == "----");
    Plug(n2, 46);
    CHECK(Slots() == "N---");
    Plug(n1, 47);
    CHECK(Slots() == "NN--");
    CHECK(over());

    // another one is switched on while the game starts, and the game finds it first
    begins("");
    Plug(b, 50);
    CHECK(Slots() == "B---");
    hub = PadPorts_HandOver();
    Plug(last, 51);
    CHECK(Slots() == "BE--");                       // what the hub says
    CHECK(over());
    begins(hub);
    Plug(last, 52), Plug(b, 53);
    CHECK(Slots() == "BE--");                       // and what the game says
    CHECK(over());
    begins(hub);
    Plug(last, 54), Slots(), Plug(b, 55);           // the one the hub knows takes a moment longer
    CHECK(Slots() == "BE--");
    CHECK(over());
    begins(hub);                                    // it was unplugged while the game started: the port is free
    Plug(last, 56);
    CHECK(Slots() == "----");                       // (it may still come)
    gives();
    CHECK(Slots() == "E---");
#ifndef _WIN32
    CHECK(over());                                  // the same, but the new one comes much later: the time was over long ago
    begins(hub);
    SDL_Event any{};
    any.type = SDL_EVENT_MOUSE_MOTION;
    Input_HandleEvent(any);
    gives();
    CHECK(g_padPorts.Settled());
#endif

    // a serial number that only one of the two could read: still one and the same controller
    static SDL_Gamepad s1{ 0, "S pad", nullptr, "s1", false }, s2{ 0, "S pad", "92", "s2", false };
    for (const bool hubKnows : { false, true })
    {
        s1.serial = hubKnows ? "91" : nullptr;
        CHECK(over());
        begins("");
        Plug(s1, 80);
        CHECK(Slots() == "S---");
        const std::string alone = PadPorts_HandOver();
        CHECK(over());
        s1.serial = hubKnows ? nullptr : "91";
        begins(alone);
        Plug(s1, 81);
        CHECK(Slots() == "S---");                   // the game has it as player 1, and doesn't wait for it
        const std::string says = PadPorts_HandOver();
        CHECK(over());
        s1.serial = hubKnows ? "91" : nullptr;
        begins("");
        Plug(s1, 82);
        CHECK(Slots() == "S---");
        PadPorts_TakeOver(says);
        CHECK(Slots() == "S---" && g_padPorts.Settled());   // and the hub sees nobody else in the game's port
        CHECK(over());
        begins("");
        Plug(a, 83), Slots(), Plug(s1, 84);
        CHECK(Slots() == "AS--");
        Pull(a);
        CHECK(Slots() == "-S--");
        const std::string second = PadPorts_HandOver();
        CHECK(over());
        s1.serial = hubKnows ? nullptr : "91";
        begins(second);
        Plug(s1, 85);
        CHECK(Slots() == "-S--");                   // only controller 2: still player 2
        Plug(s2, 86);
        CHECK(Slots() == "SS--" && g_padPorts.PortOf("S pad\n92\ns2") == 0);   // another one of the model is another one
    }

    // player 2, whose number is known, comes back in the place of player 1, whose number couldn't be read: still player 2
    s1.serial = nullptr;
    CHECK(over());
    begins("");
    Plug(s1, 91), Slots(), Plug(s2, 92);
    CHECK(Slots() == "SS--");
    Pull(s1), Pull(s2);
    CHECK(Slots() == "----");
    s2.path = "s1";
    Plug(s2, 93);
    CHECK(Slots() == "-S--");

    // two that say the same number about themselves, the wrong one first: it waits for the one the hub knew there, which
    // has its port, also when it answers only after the first look
    static SDL_Gamepad t1{ 0, "T pad", "0", "t1", false }, u1{ 0, "T pad", "0", "t2", false };
    CHECK(over());
    begins("");
    Plug(t1, 87);
    CHECK(Slots() == "T---");
    const std::string twin = PadPorts_HandOver();
    CHECK(over());
    begins(twin);
    Plug(u1, 88);
    CHECK(Slots() == "----");
    Plug(t1, 89);
    CHECK(Slots() == "TT--" && g_padPorts.PortOf("T pad\n0\nt1") == 0);
    CHECK(over());
    begins(twin);
    Plug(u1, 90);
    CHECK(Slots() == "----");
    gives();                                        // (it doesn't come)
    CHECK(Slots() == "T---" && g_padPorts.PortOf("T pad\n0\nt2") == 0);

    // the hub takes the numbers of its game, whatever it had itself
    CHECK(over());
    begins("");
    Plug(a, 60), Slots(), Plug(b, 61), Slots(), Plug(last, 62);
    CHECK(Slots() == "ABE-");
    const std::string game = PadPorts_HandOver();
    CHECK(over());
    begins("");
    Plug(last, 63), Slots(), Plug(b, 64), Slots(), Plug(a, 65), Slots(), Plug(c, 66);
    CHECK(Slots() == "EBAC");
    PadPorts_TakeOver(game);
    CHECK(Slots() == "ABEC");                       // (the game hasn't seen C yet: it keeps its number)
    CHECK(PadPorts_HandOver().substr(0, game.size() - 2) == game.substr(0, game.size() - 2));
    CHECK(over());
#ifdef _WIN32
    begins("");
    Plug(b, 70);                                    // (the same with an Xbox controller: XInput's come first)
    CHECK(Slots() == "B---");
    hub = PadPorts_HandOver();
    g_xinput[0] = true;
    CHECK(Slots() == "B0--");
    CHECK(over());
    begins(hub);
    g_xinput[0] = true, Plug(b, 71);
    CHECK(Slots() == "B0--");
    PadPorts_TakeOver([] {                          // the hub takes a game's numbers that has them the other way round
        PadPorts other;
        other.Arrive("XInput\n0\n"), other.Arrive("B pad\n\np2");
        return other.Text();
    }());
    CHECK(Slots() == "0B--");
    CHECK(over());
    begins(hub);                                    // B went while the game started
    g_xinput[0] = true;
    CHECK(Slots() == "----");
    gives();
    CHECK(Slots() == "0---");
    CHECK(over());
    begins("");                                     // XInput's numbers 1 and 2 left; its number 3 is neither of them
    Plug(a, 72), Slots(), g_xinput[0] = true, Slots(), g_xinput[1] = true;
    CHECK(Slots() == "A01-");
    CHECK(over());
    g_xinput[2] = true;
    CHECK(Slots() == "2---");
    CHECK(over());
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
