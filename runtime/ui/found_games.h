// SPDX-License-Identifier: GPL-3.0-or-later
// What was found in a folder the player just added: every game file in it with what can be done
// with it, so a folder with games of several consoles, copies and files we can't use explains
// itself. Plain data, without the window (launcher.cpp DrawFoundGames; tested in
// tools/config_test).
#pragma once

#include <filesystem>
#include <string>
#include <vector>

struct FoundGame
{
    // in the order the window lists them
    enum class State { Ready, NeedsWiiKey, Installed, Copy, NoRecipe, Locked, Unreadable, Unknown } state = State::Unknown;
    std::filesystem::path file;
    std::string id;        // "" when the file isn't a game we know
    std::string title;     // "": the window shows the file's name
    std::string console;
    std::string why;       // a whole sentence for a file whose kind is known though it can't be played (Rom_Instead); "": FoundGame_Why
};

// What the game list says about a game (GameListEntry), for FoundGames_List
struct KnownGame
{
    std::string id, title, console;
    std::filesystem::path image;   // not installed: the file its entry stands for
    bool installed = false;
    bool noRecipe = false;         // an Xbox disc no recipe knows (GameListEntry::unplayable)
};

// images: a file and its game's ID; unknown: files of a disc image's kind that aren't a game we
// know; crashed: files that are skipped because reading them ended the program; locked: files the
// system didn't let us open. Only what is in these folders is listed.
// needsWiiKey: a Wii disc that can't be read before the player adds the Wii key file; its ID can be "".
struct FoundImage { std::filesystem::path file; std::string id; bool needsWiiKey = false; };
std::vector<FoundGame> FoundGames_List(const std::vector<std::filesystem::path>& folders, const std::vector<FoundImage>& images,
                                       const std::vector<std::filesystem::path>& unknown,
                                       const std::vector<std::filesystem::path>& crashed,
                                       const std::vector<std::filesystem::path>& locked, const std::vector<KnownGame>& games);

// "Ready to install", ..., and why when there is nothing to do ("": it says enough)
const char* FoundGame_StateText(FoundGame::State state);
const char* FoundGame_Why(FoundGame::State state);
