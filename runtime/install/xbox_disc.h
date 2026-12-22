// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Xbox and Xbox 360 game discs: reads the title ID of a disc image (or of a game folder)
// and extracts its files, for the installer (install.cpp). Written for RecompArch from the
// public descriptions of the formats; no Xbox SDK or emulator code.
//
// Disc images: the game partition is an XDVDFS file system ("Xbox DVD file system"). An
// image can be the whole disc as dumped (the game partition starts at a fixed offset that
// depends on the disc generation: XGD1 0x18300000, XGD2 0x0FD90000, XGD3 0x02080000) or the
// game partition alone (an "XISO", made by extract-xiso and similar tools, offset 0).
// Game folders: a folder with default.xex (360) or default.xbe (Xbox) in it, already
// extracted; the person picks that file and the folder is copied.
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>

struct InstallProgress;

enum class XboxConsole
{
    None,
    Xbox360,   // default.xex
    Xbox,      // default.xbe
};

struct XboxTitle
{
    XboxConsole console = XboxConsole::None;
    uint32_t titleId = 0;   // e.g. 0x4D5307E6: publisher letters + game number
    bool encrypted = false;   // default.xex is encrypted (xex_plain.h)
};

// True if the file is an Xbox / Xbox 360 disc image or a game folder's default.xex/.xbe.
// Cheap: reads one sector at each possible partition offset.
bool XboxDisc_Is(const std::filesystem::path& image);
// Console and title ID (from default.xex's execution info or default.xbe's certificate).
bool XboxDisc_ReadTitle(const std::filesystem::path& image, XboxTitle& out, std::string& error);
// Writes every file of the game to dest (an existing, empty folder). Progress counts bytes.
// Returns false with error set, or with canceled set when progress.cancel was raised.
bool XboxDisc_Extract(const std::filesystem::path& image, const std::filesystem::path& dest, InstallProgress& progress,
                      std::string& error, bool& canceled);
// "4D5307E6"
std::string XboxDisc_TitleHex(uint32_t titleId);
