// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: stands in for a part of PPSSPP that is not used here (tools/psp/ppsspp_cuts.py): only
// the names the rest of PPSSPP mentions, and nothing behind them.
#pragma once
#include <string_view>
class Path;
class FileLoader;
class PointerWrap;
// (RecompArch has achievements of its own)
namespace Achievements {
inline bool HardcoreModeActive() { return false; }
inline bool WarnUserIfHardcoreModeActive(bool, std::string_view = "") { return false; }
inline void ChangeUMD(const Path &, FileLoader *) {}
inline void DoState(PointerWrap &) {}
inline void FrameUpdate() {}
inline void Idle() {}
inline void UnloadGame() {}
}
