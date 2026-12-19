// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Wii Remote connections over the PC's Bluetooth from inside the program, as Dolphin's
// "Pair Up", "Refresh" and "Continuous Scanning" (Options > Controllers,
// input/wiimote_real.cpp). Once connected, a remote is a HID device like any other
// (platform/hid.h) and the real Wii Remote code opens it.
//
// Windows (platform/win32/bluetooth.cpp): the Windows Bluetooth API finds remotes in pairing
// mode and turns on their HID service, as Dolphin's IOWin.cpp; Pair Up also pairs them for
// good (the red sync button), so later any button reconnects them.
// Linux (platform/linux/bluetooth.cpp): BlueZ's kernel sockets, as Dolphin's IONix.cpp: an
// HCI inquiry finds the remotes and two L2CAP channels (control and data) connect each, with
// no pairing and no system HID driver in between. Such remotes show up in Hid_Enumerate.
#include <string>

struct BtScanResult
{
    int found = 0;           // Wii Remotes that answered the scan (in pairing mode or connected)
    int connected = 0;       // ... newly connected by it
    int paired = 0;          // ... paired for good (Windows, Pair Up with the red sync button)
    std::string error;       // why it couldn't scan (no adapter, Bluetooth off, ...), or empty
};

// Looks for Wii Remotes in pairing mode (1+2, or the red sync button) for a few seconds and
// connects the ones that aren't yet. pair: also pair them for good where the system allows it.
// Blocks for the whole scan (about 4-8 s; Pair Up on Windows up to about 12 s while it finds
// nothing): call it on a worker thread.
BtScanResult Bt_ScanWiimotes(bool pair);
// Whether Pair Up can pair for good on this system (Windows); elsewhere it connects like Refresh
bool Bt_CanPairForGood();
