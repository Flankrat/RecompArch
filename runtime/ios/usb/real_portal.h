// SPDX-License-Identifier: GPL-3.0-or-later
// A player's real Skylanders portal or Disney Infinity base, handed to Wii games as any real USB device
// (usb_scanner.h, config.h usbPassthroughDevices). Here: whether one is plugged in, which is looked up
// without opening it; the switch between it and the emulated one, which has the same IDs, so a game gets
// one of the two; and what to tell the player when the system doesn't let us open it.
// It is only taken when the player says so (Tools > Skylanders Portal / Infinity Base, Real USB devices).
// Not tested with a real portal or base. What the texts say about drivers is from Cemu's guide
// (wiki.cemu.info, Skylanders Portal FAQ). The guide for players: docs/portals.md
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace RealPortal
{
enum class Toy { Skylanders, Infinity };

// (docs/portals.md isn't in the packages)
inline constexpr const char* kGuide = "https://github.com/Flankrat/RecompArch/blob/main/docs/portals.md";

const char* Name(Toy toy);   // "Skylanders portal", "Disney Infinity base"
// Which of the two a USB device is, by its IDs
std::optional<Toy> FromIds(uint16_t vendor, uint16_t product);

// The settings: devices is config.h usbPassthroughDevices, emulated the toy's switch there
bool InUse(Toy toy, const std::string& devices);
// The real one is given to games and the emulated one goes off, or the real one is let go
void SetReal(Toy toy, bool on, std::string& devices, bool& emulated);
// The emulated one goes on and the real one is let go, or the emulated one goes off
void SetEmulated(Toy toy, bool on, std::string& devices, bool& emulated);

struct Found
{
    bool plugged = false;
    bool ready = false;   // the system should let us open it
    std::string driver;   // Windows: the driver it has now
};
// Looks for it (the first call can take a moment: not on a window's thread)
Found Look(Toy toy);
// The same on Linux, in these folders (/sys/bus/usb/devices, /dev/bus/usb)
Found LookIn(Toy toy, const std::filesystem::path& devices, const std::filesystem::path& nodes);

// What the player can do about one that isn't ready ("": nothing to do, or none plugged in)
std::string Advice(Toy toy, const Found& found);
// The game couldn't open a device handed to it: says so once, if it is one of these two
void OpenFailed(uint16_t vendor, uint16_t product);
}   // namespace RealPortal
