// SPDX-License-Identifier: GPL-3.0-or-later
// The hub's game folders: folders of the player's disc images, scanned in the background so the
// game list shows every game in them, installed or not (like Dolphin's game list paths).
// Installing still copies the game's files into the hub (install.h); the images are only read.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

struct LibraryImage
{
    std::filesystem::path path;   // the disc image (or an Xbox game's default.xex / default.xbe)
    std::string id;               // its game ID (install.h Install_GameId)
    std::string title;            // the name in its disc header ("" for Xbox games)
    std::string needsKey;         // the console ("Wii") whose key file the player has to add before it can be read
                                  // (its ID can be "" then: install.h Install_NeedsKey); "": none
};

// The folders, and whether their subfolders are searched too (library.txt in the hub's folder)
std::vector<std::filesystem::path> Library_Folders();
bool Library_Subfolders();
void Library_SetFolders(const std::vector<std::filesystem::path>& folders, bool subfolders);

// Starts a scan of the folders on a worker thread (a running one is restarted). Images seen
// before (same path, size and time) are taken from library_cache.txt without opening them;
// files that weren't recognized are looked at again each time (a key file may have been added since).
void Library_StartScan();
// True while a scan runs
bool Library_Scanning();
// The images of the last finished scan; true (once) when they changed since the last call
bool Library_Poll(std::vector<LibraryImage>& out);
// The images the last scan skipped because the program ended twice in a row while it read them
// (library_reading.<process>.txt); they stay skipped until the file changes
std::vector<std::filesystem::path> Library_Crashed();
// The files of the last scan that look like a disc image but aren't a game we know
std::vector<std::filesystem::path> Library_Unknown();
// The files the last scan couldn't open (no permission, or in use); tried again at the next scan
std::vector<std::filesystem::path> Library_Locked();
// Stops a running scan (before the program exits)
void Library_Stop();
