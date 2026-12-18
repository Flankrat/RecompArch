// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Wii Remotes connected straight over L2CAP by Bt_ScanWiimotes (bluetooth.cpp), handed to the
// HID layer (hid.cpp): they show up in Hid_Enumerate as "l2cap:<address>" and open there.
#include <string>
#include <vector>

// Addresses of remotes connected by a scan and not opened yet
std::vector<std::string> L2cap_Waiting();
// Hands over a waiting remote's two sockets (control, data) once; false: not waiting
bool L2cap_Take(const std::string& address, int& ctl, int& data);
