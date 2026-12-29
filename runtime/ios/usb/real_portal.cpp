// SPDX-License-Identifier: GPL-3.0-or-later
// Real Skylanders portals and Disney Infinity bases (real_portal.h).
#include "real_portal.h"
#include "usb_utils.h"
#include "../../notices.h"
#include "../../platform/usb.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace RealPortal
{
namespace
{
// (the Wii, Wii U, PlayStation 3 and PlayStation 4 ones. Xbox and Xbox 360 portals have other IDs and
// speak another language: a Wii game can't use them)
constexpr USBUtils::DeviceInfo kIds[] = { { 0x1430, 0x0150 }, { 0x0e6f, 0x0129 } };
constexpr USBUtils::DeviceInfo Ids(Toy toy) { return kIds[(int)toy]; }

void SetListed(Toy toy, bool on, std::string& devices)
{
    if (InUse(toy, devices) == on) return;   // (a list edited by hand stays as it is written)
    auto list = DolphinConfig::LoadUSBWhitelistFromString(devices);
    if (on) list.insert(Ids(toy));
    else list.erase(Ids(toy));
    devices = DolphinConfig::SaveUSBWhitelistToString(list);
}
}   // namespace

const char* Name(Toy toy) { return toy == Toy::Skylanders ? "Skylanders portal" : "Disney Infinity base"; }

std::optional<Toy> FromIds(uint16_t vendor, uint16_t product)
{
    for (Toy toy : { Toy::Skylanders, Toy::Infinity })
        if (Ids(toy) == USBUtils::DeviceInfo{ vendor, product }) return toy;
    return std::nullopt;
}

bool InUse(Toy toy, const std::string& devices)
{
    return DolphinConfig::LoadUSBWhitelistFromString(devices).contains(Ids(toy));
}

void SetReal(Toy toy, bool on, std::string& devices, bool& emulated)
{
    SetListed(toy, on, devices);
    if (on) emulated = false;
}

void SetEmulated(Toy toy, bool on, std::string& devices, bool& emulated)
{
    if (on) SetListed(toy, false, devices);
    emulated = on;
}

Found LookIn(Toy toy, const fs::path& devices, const fs::path& nodes)
{
    Found found;
#ifndef _WIN32
    std::error_code ec;
    for (fs::directory_iterator it(devices, ec), end; !ec && it != end; it.increment(ec))
    {
        // (a device's folder has its IDs in hex and its place on the bus in decimal, a file each)
        auto number = [&](const char* name, int base) {
            std::string text;
            std::ifstream f(it->path() / name);
            return f >> text ? strtol(text.c_str(), nullptr, base) : -1;
        };
        const auto ids = Ids(toy);
        if (number("idVendor", 16) != ids.vid || number("idProduct", 16) != ids.pid) continue;
        found.plugged = true;
        char node[32];
        snprintf(node, sizeof(node), "%03ld/%03ld", number("busnum", 10), number("devnum", 10));
        found.ready |= access((nodes / node).c_str(), R_OK | W_OK) == 0;
    }
#endif
    return found;
}

Found Look(Toy toy)
{
#ifdef _WIN32
    Found found;
    for (const UsbDeviceInfo& d : Usb_Enumerate(Ids(toy).vid, Ids(toy).pid))
    {
        std::string s = d.service;
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::toupper(c); });
        found.plugged = true;
        if (found.ready) break;
        found.driver = d.service;
        found.ready = s == "WINUSB" || s == "LIBUSBK" || Usb_HasUsbDk();   // (what libusb can open it with)
    }
    return found;
#else
    // test aid: RECOMP_USB_FOLDER=<folder> has made-up devices and nodes folders in place of the system's
    if (const char* made = getenv("RECOMP_USB_FOLDER")) return LookIn(toy, fs::path(made) / "devices", fs::path(made) / "nodes");
    return LookIn(toy, "/sys/bus/usb/devices", "/dev/bus/usb");
#endif
}

std::string Advice(Toy toy, const Found& found)
{
    if (!found.plugged || found.ready) return {};
    const std::string name = Name(toy);
#ifdef _WIN32
    return "The " + name + " has " + (found.driver.empty() ? "no driver" : "the " + found.driver + " driver") +
           ". It probably needs the WinUSB driver, which the program Zadig installs: so says Cemu's guide for the Skylanders "
           "portal. It isn't tested with RecompArch. The steps: " + kGuide;
#else
    return "Your user isn't allowed to open the " + name + ". A udev rule allows it. There is one to copy here: " + kGuide;
#endif
}

void OpenFailed(uint16_t vendor, uint16_t product)
{
    const auto toy = FromIds(vendor, product);
    if (!toy) return;
    // (the game asks again and again: said once each while it runs)
    static std::atomic<bool> said[2];
    if (said[(int)*toy].exchange(true)) return;
    std::string text = Advice(*toy, Look(*toy));
    if (text.empty())
        text = std::string("The ") + Name(*toy) + " couldn't be opened. Close other programs that may use it, unplug it and plug it in again.";
    Notice_Post(NoticeKind::Warning, std::string("Real ") + Name(*toy), text);
}
}   // namespace RealPortal
