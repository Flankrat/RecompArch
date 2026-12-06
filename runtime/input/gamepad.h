// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Host controller state (XInput layout, see platform/input.h), polled once per guest input read.
struct GamepadState
{
    bool connected = false;
    uint16_t buttons = 0;      // XINPUT_GAMEPAD_* bits
    float lx = 0, ly = 0;      // left stick  -1..1
    float rx = 0, ry = 0;      // right stick -1..1
    float lt = 0, rt = 0;      // triggers 0..1
    float px = -1, py = -1;    // absolute pointer override 0..1 (input scripts), -1 = none
};

enum : uint16_t
{
    PAD_DPAD_UP = 0x0001, PAD_DPAD_DOWN = 0x0002, PAD_DPAD_LEFT = 0x0004, PAD_DPAD_RIGHT = 0x0008,
    PAD_START = 0x0010, PAD_BACK = 0x0020, PAD_LTHUMB = 0x0040, PAD_RTHUMB = 0x0080,
    PAD_LB = 0x0100, PAD_RB = 0x0200, PAD_HOME = 0x0400,   // 0x0400: Back+Start, H, or the PS/Home button (SDL)
    PAD_A = 0x1000, PAD_B = 0x2000, PAD_X = 0x4000, PAD_Y = 0x8000,
};

void Gamepad_Poll(int index, GamepadState& out);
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
bool Gamepad_RumbleAllowed();   // a person is playing: no input script, window focused
void Gamepad_StopRumble();      // all motors off
void Gamepad_ReloadBindings();  // config.ini bindings changed (settings UI)
// The hub's new bindings into g_config.bind / keys, under the lock the input thread reads
// them with, then a reload (hub_link.cpp: it runs on another thread than the game's input)
void Gamepad_SetBindings(const std::string (&bind)[12], const std::string (&keys)[21]);
bool Gamepad_Scripted();        // automated input (TAS, input script, --autopress): real controllers unused

// Keyboard and mouse binding names (config.ini [Keyboard])
int Gamepad_KeyCode(const std::string& name);            // virtual-key code, 0 if unknown
std::string Gamepad_KeyName(int vk);                     // canonical name, "NONE" if not bindable
std::vector<int> Gamepad_ParseKeys(const std::string& list);
int Gamepad_HeldKey();                                   // a bindable key/button held now, or 0
