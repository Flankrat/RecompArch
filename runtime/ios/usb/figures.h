// SPDX-License-Identifier: GPL-3.0-or-later
// The toy figures on the emulated USB devices (ios/usb/emulated/): Skylanders on the portal of
// power, Disney Infinity figures and discs on the base. The game's side puts them on and takes
// them off for the hub's Tools > Skylanders Portal / Infinity Base windows (ui/figures_ui.cpp),
// as Dolphin's SkylanderPortalWindow / InfinityBaseWindow do (Dolphin's window lives in the
// emulator's process; the hub's sends commands down the pipe, hub_link.h):
//
//   hub -> game: skylander-load <slot 0-15> <path> | skylander-clear <slot>
//                infinity-load <position 0-8> <path> | infinity-clear <position>
//   game -> hub: @@hub figure skylander|infinity <slot> <name>   (put on; "-": taken off)
//                @@hub figure skylander|infinity <slot> !<why it failed>   ("!" alone: that is over)
//   (<name>: which Skylander it is; for Infinity the file's name)
//
// The figures are files the player has. The game reads them and writes its progress back into them
// (figure_file.h); nothing here makes a figure file or changes what is in one. A file goes on one slot only.
// The Android app has no pipe: its
// Skylanders / Infinity screen (FiguresActivity) runs in the game's process, sends the same commands
// (NativeLibrary.gameCommand) and reads what each slot holds from Figures_Shown.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// The game's side: a hub command above, if it is one (true: it was)
bool Figures_Command(const std::string& cmd);
// A hub command as the log may have it: without the name and folder of the player's figure file
std::string Figures_ForLog(const std::string& cmd);

// Before the program ends: waits until the game is done with a save it is writing to a figure (this long at most),
// then tries again to write what isn't in a figure's file yet. A paused or slowed-down game that has written to a
// figure runs on at full speed for that moment (as for a memory card, hw/exi.cpp EXI_FinishCardSaves)
void Figures_FinishSaves(uint32_t limitMs);

// What the game last said each slot holds (the "@@hub figure" text: "" nothing yet, "-" taken
// off, a name, or "!why it failed"): the portal's 16 slots, or the base's 9 positions
std::vector<std::string> Figures_Shown(bool skylander);

// The folders for figure files: <user>/skylanders, <user>/infinity (the Android app copies a picked file
// there; the hub takes a file from anywhere)
std::filesystem::path Figures_SkylanderFolder();
std::filesystem::path Figures_InfinityFolder();
