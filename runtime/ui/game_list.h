// SPDX-License-Identifier: GPL-3.0-or-later
// The hub's game list (launcher.cpp): every installed game in a sortable table or a grid of
// tiles, like Dolphin's game list, instead of one drop-down. Picking a game shows its details
// (status, build, Play, its settings and mods) next to the list.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "../install/tested_games.h"

struct LibraryImage;

struct GameInfo;
struct ImVec4;
struct GameRelease;

struct GameListEntry
{
    std::filesystem::path data;     // the installed release's folder (games/<game>/game/<ID>); empty: not installed
    std::filesystem::path image;    // not installed: the disc image in a game folder (library.h)
    std::string id;                 // its release ID, e.g. "RSBE01"
    const GameRelease* release = nullptr;   // null: an install this program doesn't know
    std::string title;              // the game's title (the folder name when unknown)
    std::string internalName;       // the name in the disc's header ("AnimalCrossing"), for the details
    std::string region;             // the release's name, e.g. "USA"
    std::string console;            // "GameCube", "Wii", "Xbox 360", "Xbox"
    // two things kept apart: what can be done with it now, and how well it runs
    std::string status;             // "Ready", "Not built yet", "Rebuild needed", "Not installed", "Update available", ...
    std::string compat;             // "Playable", "Functional", "In progress", "Experimental"; "": can't be told
    bool experimental = false;      // a disc without a recipe (local_games.h) that we haven't tested
    bool ready = false;             // its code (or program) is built: Play should work
    bool unplayable = false;        // not installed: an Xbox disc no recipe knows, which can't be installed or tried
    std::string needsKey;           // not installed: the console whose key file is needed to read it ("Wii"), or ""
    std::string icon;               // "file:<path>" of its picture (made from the disc when its code was built), or ""
    // box art, as Dolphin finds it (covers.h): the disc's own game ID from its header (GameTDB's
    // ID: R8PE01 for a revision we call R8PEV1, RSBE01 for Project+), and a custom cover next to
    // the disc image (Dolphin's "<image name>.cover.png" or "cover.png"), "" if none
    std::string coverId;
    std::filesystem::path customCover;
    // a disc without a recipe that we have tried: what we saw (the tested-games list), else null
    const TestedGame* tested = nullptr;
};

enum class GameListView { List, Grid };

// A disc without a recipe that we have played (TestedStatus::Plays, install/tested_games.h):
// listed as Functional rather than Experimental (README.md, Games)
bool GameList_TestedFunctional(const std::string& gameId);

// Reads what the list shows about each install (cheap: no file checks, see Install_QuickCheck
// for those), then adds the images in the game folders whose game isn't installed. Call again
// after installing or building, or when a game folder scan finishes.
std::vector<GameListEntry> GameList_Build(const std::vector<std::filesystem::path>& installs,
                                          const std::vector<LibraryImage>& images);

// What the player did in the list this frame
struct GameListAction
{
    int selected = -1;     // a game was clicked / moved onto (index into the entries)
    int activated = -1;    // ... double-clicked or Enter / A pressed on it: play it
    int properties = -1;   // "Properties" from its right-click menu
    int openFolder = -1;   // "Open game folder" from its right-click menu
    bool inside = false;   // the keyboard's or controller's cursor is on a game
    bool framed = false;   // ... on the list as a whole (after Escape / B)
};

// The colour a compatibility is written in, in the list and in the game's Properties
ImVec4 GameList_CompatColor(const std::string& compat);

// Draws the list in the space given (0,0 = what is left of the window). filter: only titles
// or IDs containing it (any case). console: only its games ("": all). current: the chosen game's index (-1: none).
GameListAction GameList_Draw(const std::vector<GameListEntry>& entries, int current, GameListView view,
                             const char* filter, const char* console, float width, float height);

// Test aid: this many made-up games of made-up consoles ("RECOMP_UI_MADE_UP=<consoles>,<games>"), added to
// the list to see a big library; nothing else knows them
void GameList_AddMadeUp(std::vector<GameListEntry>& list);
