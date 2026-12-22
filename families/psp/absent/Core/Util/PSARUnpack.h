// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: stands in for a part of PPSSPP that is not used here (tools/psp/ppsspp_cuts.py): only
// the names the rest of PPSSPP mentions, and nothing behind them.
#pragma once
#include <string>
#include "Common/File/Path.h"
// No firmware is ever installed or unpacked: there is none
struct InstalledFirmwareInfo { std::string version; };
inline bool ReadInstalledFirmwareInfo(const Path &, InstalledFirmwareInfo *, bool) { return false; }
inline std::string ReadMountedDiscUpdaterVersion() { return ""; }
inline int EmulatedModelGeneration() { return 2; }
#define UMD_VIDEO_MIN_FIRMWARE "6.60"
inline std::string GetVSHTitle(const Path &, std::string *) { return ""; }
#define VSH_DISC_ID "NONE00000"
inline void AutoInstallFirmwareFromDisc() {}
inline Path GetUmdVideoVSHPath() { return Path(); }
inline bool InstalledFirmwareFitsModel(const InstalledFirmwareInfo &, int) { return false; }
