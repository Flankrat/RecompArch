// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Real Wii Remotes, for players whose controller type is "Real Wii Remote" (config.ini
// controllerN = realwiiremote). Connected from Options > Controllers (Pair Up / Refresh /
// Continuous Scanning, platform/bluetooth.h), paired in the system's Bluetooth settings or
// through a Mayflash DolphinBar (mode 4), a remote is a HID device the engine opens and sets
// up like a Wii:
// LEDs, IR camera, Nunchuk, continuous reports. The Wii Remote replacement
// (wpad_hle.cpp) then hands the game its samples instead of emulated ones.
// The n-th player set to Real Wii Remote gets the n-th remote found.
#include <cstdint>
#include <string>

enum class RealExt { None, Nunchuk, Classic, Other };

bool WiimoteReal_IsConnected(int chan);       // ready and assigned to this player
RealExt WiimoteReal_Extension(int chan);
// Fills a WPADStatus (+ Nunchuk fields) at guest address st, accelerations in counts of
// `gravityUnit` per 1 g (what WPADGetAccGravityUnit reports).
void WiimoteReal_FillStatus(int chan, uint32_t st, int gravityUnit);
void WiimoteReal_SetRumble(int chan, bool on);
int WiimoteReal_Count();                       // remotes connected and set up
// The remote of a player set to Real Wii Remote: battery in percent, -1 when none is connected
int WiimoteReal_Battery(int chan);

// The hub: it opens the remotes itself while no game plays (as Dolphin does as soon as one
// connects: its player LED lit, so it stays connected), and lets go of them while its game
// plays (one program at a time may drive a remote), showing what that game reports about them
// meanwhile (hub_link.h)
void WiimoteReal_SetHubMode();
// release: the hub's game is about to start (the hub closes its remotes first); false: it ended
void WiimoteReal_HubRelease(bool release);
void WiimoteReal_SetReported(int chan, int battery, int ext);   // battery -1: none connected

// Connecting remotes over Bluetooth from the program, as Dolphin's buttons: a scan on a worker
// thread (no-op while one runs). pair: Pair Up (pairs for good where possible), else Refresh.
void WiimoteReal_Scan(bool pair);
bool WiimoteReal_Scanning();
std::string WiimoteReal_ScanMessage();         // what the last scan did ("" before the first)
