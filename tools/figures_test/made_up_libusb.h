// SPDX-License-Identifier: GPL-3.0-or-later
// A made-up libusb with one device, for recomparch_figures_test: what the program asks of it is written down, and
// opening or claiming can be made to fail. No real device is touched.
#pragma once
#include <string>
#include <vector>

struct libusb_device;

struct MadeUpUsb
{
    unsigned short vendor = 0x1430, product = 0x0150;
    int interfaces = 1;
    int openFails = 0, claimFails = 0, detachFails = 0;   // the error each gives (0: it works)
    bool systemDriver = true;                             // the system's own driver has it, until it is detached
    std::vector<std::string> calls;                       // "open", "detach 0", "claim 0", "release 0", "attach 0", "close"
};
extern MadeUpUsb g_usb;
libusb_device* MadeUpUsb_Device();
