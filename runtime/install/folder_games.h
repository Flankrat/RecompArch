// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Games that come as a folder of files, for the hub: the player picks or drops the folder and needn't know which file in it is the game's
// main one; and a scan of the game folders lists such a game once, whatever else lies in it. How a game is installed from its main file
// is each console's own matter (rom_sets.h, locked_games.h, xbox_disc.h, disc_folder.h). Which consoles have such games:
//
//   Wii U           <game>/code/<program>.rpx, decrypted; or <game>/title.tmd, a title as it was downloaded
//   PlayStation 3   <game>/PS3_GAME/USRDIR/EBOOT.BIN (a disc), <game>/USRDIR/EBOOT.BIN (a download)
//   Vita            <game>/eboot.bin beside sce_sys/
//   Xbox, Xbox 360  <game>/default.xbe, <game>/default.xex
//   GameCube, Wii   <game>/sys/main.dol beside files/, as Dolphin unpacks a disc
//   any other whose row has RomConsole::folder
//
// A PlayStation, PlayStation 2, Saturn or Dreamcast disc can't be played from its unpacked files: their places on the disc are lost, and
// games ask for them. A folder with a disc's image in it (a .cue with its tracks, several discs) is found like any other.
#include <filesystem>
#include <map>
#include <string>
#include <vector>

// Whether a file is one that the hub lists: a disc image, a console's game file, or a folder game's main file
bool FolderGame_IsGameFile(const std::filesystem::path& file);
// The folder that belongs to the game of which this is a main file; empty: the file is the whole game
std::filesystem::path FolderGame_Root(const std::filesystem::path& mainFile);
// The game in what the player picked or dropped: one file, a folder (or one inside or around the game's own), or several files of one
// game. game: its main file, for the installer. false: there is none, or there are several; error says it in whole sentences.
// Looks at a limited number of files, so that a whole drive doesn't hold up the hub
bool FolderGame_Find(const std::vector<std::filesystem::path>& given, std::filesystem::path& game, std::string& error);

// The folder games a scan has found: what else lies in their folders isn't a game of its own
class FolderGames
{
    std::map<std::filesystem::path, std::filesystem::path> m_mains;   // by the game's folder

public:
    // scanned: the folders that the player keeps his games in. One of those is no Xbox game's own, although a default.xbe lies in it
    void Add(const std::filesystem::path& mainFile, const std::vector<std::filesystem::path>& scanned);
    // Whether a file is part of one of them without being its main file
    bool Holds(const std::filesystem::path& file) const;
};
