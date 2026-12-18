// SPDX-License-Identifier: GPL-2.0-or-later
// The toy figures on the emulated USB devices (ios/usb/emulated/): Skylanders on the portal of
// power, Disney Infinity figures and discs on the base. The game's side puts them on and takes
// them off for the hub's Tools > Skylanders Portal / Infinity Base windows (ui/figures_ui.cpp),
// as Dolphin's SkylanderPortalWindow / InfinityBaseWindow do (Dolphin's window lives in the
// emulator's process; the hub's sends commands down the pipe, hub_link.h):
//
//   hub -> game: skylander-load <slot 0-15> <path> | skylander-clear <slot>
//                infinity-load <position 0-8> <path> | infinity-clear <position>
//   game -> hub: @@hub figure skylander|infinity <slot> <name>   (put on; "-": taken off)
//                @@hub figure skylander|infinity <slot> !<why it failed>
//
// The figure lists and making new figure files work in any process (the hub makes them). The
// Android app has no pipe: its Skylanders / Infinity screen (FiguresActivity) runs in the
// game's process, sends the same commands (NativeLibrary.gameCommand) and reads what each slot
// holds from Figures_Shown.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// The game's side: a hub command above, if it is one (true: it was)
bool Figures_Command(const std::string& cmd);

// What the game last said each slot holds (the "@@hub figure" text: "" nothing yet, "-" taken
// off, a name, or "!why it failed"): the portal's 16 slots, or the base's 9 positions
std::vector<std::string> Figures_Shown(bool skylander);

// Every Skylander Dolphin knows, by name (with its figure ID and variant)
struct SkylanderInfo
{
    std::string name;
    uint16_t id, var;
};
const std::vector<SkylanderInfo>& Figures_Skylanders();
// Every Disney Infinity figure / disc Dolphin knows, by name, with its number
struct InfinityInfo
{
    std::string name;
    uint32_t number;
};
const std::vector<InfinityInfo>& Figures_Infinity();

// Where new figure files go: <user>/skylanders, <user>/infinity (Dolphin's Load/Skylanders and
// its default Infinity folder)
std::filesystem::path Figures_SkylanderFolder();
std::filesystem::path Figures_InfinityFolder();
// Makes a new, empty figure file (false: couldn't; why)
bool Figures_CreateSkylander(const std::filesystem::path& file, uint16_t id, uint16_t var, std::string& why);
bool Figures_CreateInfinity(const std::filesystem::path& file, uint32_t number, std::string& why);
