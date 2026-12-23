// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <string>
#include <vector>

// One player's controller as the rest of the program sees it, after bindings, dead zones,
// keyboard and scripted input have been folded in.
struct GamepadState
{
    bool connected = false;
    uint16_t buttons = 0;           // logical PAD_* bits below
    float lx = 0, ly = 0;           // left stick, -1..1 each, up positive
    float rx = 0, ry = 0;           // right stick, same range
    float lt = 0, rt = 0;           // triggers, 0..1
    float px = -1, py = -1;         // absolute pointer 0..1 set by an input script; -1 when unset
};

// Logical buttons. The bit values follow XInput's XINPUT_GAMEPAD_* layout so a raw pad
// reading can be used as is before the bindings are applied.
enum : uint16_t
{
    PAD_DPAD_UP = 0x0001,
    PAD_DPAD_DOWN = 0x0002,
    PAD_DPAD_LEFT = 0x0004,
    PAD_DPAD_RIGHT = 0x0008,
    PAD_START = 0x0010,
    PAD_BACK = 0x0020,
    PAD_LTHUMB = 0x0040,
    PAD_RTHUMB = 0x0080,
    PAD_LB = 0x0100,
    PAD_RB = 0x0200,
    PAD_HOME = 0x0400,              // Back and Start together, a key bound to it, or the pad's guide button
    PAD_A = 0x1000,
    PAD_B = 0x2000,
    PAD_X = 0x4000,
    PAD_Y = 0x8000,
};

// Reads player `index` (0-3) this moment: TAS or script input if any, else the PC controller
// with the bindings, plus keyboard and mouse for player 1.
void Gamepad_Poll(int index, GamepadState& out);
// Whether player `index` has a controller (player 1 always does: the keyboard stands in).
bool Gamepad_IsConnected(int index);

// What controller `index` (player 1-4 = 0-3) is to the game, with "auto" resolved:
// a GameCube controller in games that read one (their game_addrs.txt lists PADRead),
// else a Wii Remote + Nunchuk. Each PC controller is exactly one of the two, so a game
// that reads both (Zero Gravity) doesn't see one controller as two players.
// WiiRemote: emulated from this PC controller; RealWiiRemote: a real remote takes the
// player's place (input/wiimote_real.cpp). None: the game sees nothing for this player
// (the controller stays usable for the settings).
enum class PadType { GameCube, WiiRemote, RealWiiRemote, None };
PadType Gamepad_Type(int index);
// This GameCube port reads a real controller on the GameCube Controller Adapter for Wii U
// (input/gc_adapter.h): set to it (config controllerN = gc_adapter), or Auto on a game played
// with a GameCube controller while the adapter has one in that port. Never under a TAS.
bool Gamepad_FromAdapter(int index);
// Whether the motors may run now: no scripted input, and the game window exists and is focused.
bool Gamepad_RumbleAllowed();
// A motor's strength (0..65535) after the player's Rumble strength setting
uint16_t Gamepad_RumbleStrength(int motor);
// Turns off the motors of all four controller slots.
void Gamepad_StopRumble();
// Asks for g_config.bind and g_config.keys to be parsed again before the next poll.
void Gamepad_ReloadBindings();
// The hub's new bindings into g_config.bind / keys, under the lock the input thread reads
// them with, then a reload (hub_link.cpp: it runs on another thread than the game's input)
void Gamepad_SetBindings(const std::string (&bind)[12], const std::string (&keys)[21]);
// True while input comes from a script, --autopress or a TAS rather than from the player.
bool Gamepad_Scripted();
// Looks up a key name the way it is written in the [Keyboard] section of config.ini and gives
// its Windows virtual-key code, or 0 for a name it doesn't know. Upper/lower case and spaces in
// the name are ignored.
int Gamepad_KeyCode(const std::string& name);
// The config.ini name of a virtual-key code; "NONE" if it has none.
std::string Gamepad_KeyName(int vk);
// Splits a config value of comma-separated key names and returns the code of each one; names
// that aren't recognised are left out.
std::vector<int> Gamepad_ParseKeys(const std::string& list);
// The code of a bindable keyboard key or mouse button that is pressed right now, or 0 if none
// is. When more than one is pressed, the first one found wins; letters are checked first, then
// digits, then the keys that have names.
int Gamepad_HeldKey();
