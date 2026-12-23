// SPDX-License-Identifier: GPL-3.0-or-later
// Wii Remote connections on macOS (platform/bluetooth.h): none. Dolphin has no code of its own for
// it either any more (at 413bd3d Core/HW/WiimoteReal/ has Linux's, Windows', Android's and the plain
// HID one). A remote that reaches the Mac as an ordinary HID device, as through a Mayflash
// DolphinBar, is found by linux/hid.cpp through SDL's hidapi.
#include "../bluetooth.h"
#include "../linux/bt_l2cap.h"

bool Bt_CanPairForGood() { return false; }

BtScanResult Bt_ScanWiimotes(bool)
{
    BtScanResult res;
    res.error = "macOS can't connect Wii Remotes from here; one on a Mayflash DolphinBar may work";
    return res;
}

std::vector<std::string> L2cap_Waiting() { return {}; }
bool L2cap_Take(const std::string&, int&, int&) { return false; }
