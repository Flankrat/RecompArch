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
//   PSP             <game>/EBOOT.PBP with its data beside it
//   PlayStation 2   <game>/<program>.elf with its data beside it
//   any other whose row has RomConsole::folder
//
// A PlayStation, PlayStation 2, Saturn or Dreamcast disc can't be played from its unpacked files: their places on the disc are lost, and
// games ask for them. A folder with a disc's image in it (a .cue with its tracks, several discs) is found like any other.
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

// Whether a file is one that the hub lists: a disc image, a console's game file, or a folder game's main file
bool FolderGame_IsGameFile(const std::filesystem::path& file);
// The folder that belongs to the game of which this is a main file; empty: the file is the whole game
std::filesystem::path FolderGame_Root(const std::filesystem::path& mainFile);
// The game in what the player picked or dropped: one file, a folder (or one inside or around the game's own), or several files of one
// game (also as a list of its discs, .m3u). game: its main file, for the installer. false: there is none, or there are several; error says it in whole sentences.
// Looks at a limited number of files. It can still take a while (many images, a drive that doesn't answer), so it isn't for the window's
// own thread: watch (may be null) tells how far it is, and stops it (false then, with error empty)
constexpr uint64_t kFolderGameMostLooked = 20000;   // files and folders
struct FolderSearch
{
    std::atomic<bool> cancel{ false };
    std::atomic<uint64_t> looked{ 0 };
};
bool FolderGame_Find(const std::vector<std::filesystem::path>& given, std::filesystem::path& game, std::string& error, FolderSearch* watch = nullptr);
// Those of these files that are tracks of the discs whose lists (.cue, .gdi) lie beside them: no games of their own. cancel (may be null) ends it
std::set<std::filesystem::path> FolderGame_Tracks(const std::vector<std::filesystem::path>& lists, const std::vector<std::filesystem::path>& files,
                                                  const std::atomic<bool>* cancel = nullptr);
// Whether a folder is what an install that was cut off has left (install.cpp: "<ID>.partial", "<ID>.old"): nothing in it is a game
bool FolderGame_IsLeftover(const std::filesystem::path& folder);

// The folder games a scan has found: what lies in a game's own subfolders (sys/ and files/, code/ and content/, PS3_GAME/ ...) isn't a game
// of its own, but for its main file; nor is a second copy of the game further down. What lies beside those subfolders is left alone: a
// player may have unpacked a game right into the folder where his others are.
struct RomConsole;
class FolderGames
{
    struct Whole { std::filesystem::path main; const RomConsole* console = nullptr; };
    std::map<std::filesystem::path, std::vector<std::filesystem::path>> m_own;   // a game's own subfolder: the main files of whoever has it
    std::map<std::filesystem::path, std::filesystem::path> m_roots;              // a main file: its game's folder
    std::map<std::filesystem::path, Whole> m_whole;                              // a folder that is one game's alone, its main file right in it

public:
    void Add(const std::filesystem::path& mainFile);
    bool Holds(const std::filesystem::path& file) const;
};
