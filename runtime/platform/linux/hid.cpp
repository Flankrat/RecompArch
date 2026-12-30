// SPDX-License-Identifier: GPL-3.0-or-later
// Raw HID on Linux (hidraw) and macOS (IOKit) through SDL3's built-in hidapi. See platform/hid.h.
// Wii Remotes the program connected itself over L2CAP (bluetooth.cpp) are devices here too:
// "l2cap:<address>", talked to over their data channel with the Bluetooth HID header byte
// (0xA2 before an output report, 0xA1 before an input report), as Dolphin's IONix.cpp.
#include "../hid.h"
#include "bt_l2cap.h"

#include <algorithm>
#include <cstring>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <SDL3/SDL_hidapi.h>
#include <SDL3/SDL_hints.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0   // (macOS, where no L2CAP remote exists yet: macos/bluetooth.cpp)
#endif

namespace
{
// SDL's own joystick driver for Wii Remotes would open the same devices and change
// their report mode; the engine drives real remotes itself (input/wiimote_real.cpp). The same
// for the GameCube Controller Adapter for Wii U (input/gc_adapter.cpp): SDL's driver would
// make its controllers PC controllers too, players twice over.
struct DisableSdlWiiDriver
{
    DisableSdlWiiDriver()
    {
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_WII, "0");
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_GAMECUBE, "0");
    }
} s_disableSdlWiiDriver;

bool InitOnce()
{
    static const bool ok = SDL_hid_init() == 0;
    return ok;
}
}   // namespace

struct HidDevice
{
    SDL_hid_device* h = nullptr;
    int ctl = -1, data = -1;   // an L2CAP remote's channels (h is null then)
};

namespace
{
const char kL2capPrefix[] = "l2cap:";
}

std::vector<HidDeviceInfo> Hid_Enumerate(uint16_t vendor, uint16_t product)
{
    std::vector<HidDeviceInfo> out;
    // remotes connected by Bt_ScanWiimotes: a Wii Remote (RVL-CNT-01) to the caller
    if (vendor == 0x057E || vendor == 0)
        for (const std::string& addr : L2cap_Waiting())
            out.push_back({ kL2capPrefix + addr, 0x057E, 0x0306, "Nintendo RVL-CNT-01 (Bluetooth " + addr + ")", addr });
    if (!InitOnce()) return out;
    SDL_hid_device_info* list = SDL_hid_enumerate(vendor, product);
    for (SDL_hid_device_info* d = list; d; d = d->next)
    {
        HidDeviceInfo i;
        i.path = d->path ? d->path : "";
        i.vendor = d->vendor_id;
        i.product = d->product_id;
        if (d->product_string)
            for (const wchar_t* c = d->product_string; *c; c++) i.name += (char)(*c < 128 ? *c : '?');
        if (d->serial_number)
            for (const wchar_t* c = d->serial_number; *c; c++) i.serial += (char)(*c > 32 && *c < 128 ? *c : '?');
        if (!i.path.empty()) out.push_back(i);
    }
    SDL_hid_free_enumeration(list);
    return out;
}

HidDevice* Hid_Open(const std::string& path)
{
    if (path.rfind(kL2capPrefix, 0) == 0)
    {
        auto* d = new HidDevice;
        if (L2cap_Take(path.substr(sizeof(kL2capPrefix) - 1), d->ctl, d->data)) return d;
        delete d;
        return nullptr;
    }
    if (!InitOnce()) return nullptr;
    SDL_hid_device* h = SDL_hid_open_path(path.c_str());
    if (!h) return nullptr;
    return new HidDevice{ h };
}

void Hid_Close(HidDevice* dev)
{
    if (!dev) return;
    if (dev->h) SDL_hid_close(dev->h);
    if (dev->data >= 0) close(dev->data);
    if (dev->ctl >= 0) close(dev->ctl);
    delete dev;
}

bool Hid_Write(HidDevice* dev, const uint8_t* data, size_t len)
{
    if (!dev) return false;
    if (!dev->h)
    {
        // L2CAP: "SET_REPORT, output" header, then the report
        uint8_t buf[64];
        if (len + 1 > sizeof(buf)) return false;
        buf[0] = 0xA2;
        memcpy(buf + 1, data, len);
        return send(dev->data, buf, len + 1, MSG_NOSIGNAL) == (ssize_t)(len + 1);
    }
    return SDL_hid_write(dev->h, data, len) >= 0;
}

int Hid_Read(HidDevice* dev, uint8_t* data, size_t size, int timeoutMs)
{
    if (!dev) return -1;
    if (!dev->h)
    {
        // L2CAP: input reports come with the "DATA, input" header 0xA1; others are skipped
        pollfd p{ dev->data, POLLIN, 0 };
        int r = poll(&p, 1, timeoutMs);
        if (r < 0) return -1;
        if (r == 0) return 0;
        if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) return -1;
        uint8_t buf[64];
        ssize_t n = recv(dev->data, buf, sizeof(buf), 0);
        if (n <= 0) return -1;   // the remote disconnected
        if (buf[0] != 0xA1 || n < 2) return 0;
        size_t len = std::min((size_t)n - 1, size);
        memcpy(data, buf + 1, len);
        return (int)len;
    }
    int n = SDL_hid_read_timeout(dev->h, data, size, timeoutMs);
    return n < 0 ? -1 : n;
}
