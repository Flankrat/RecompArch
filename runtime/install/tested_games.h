// SPDX-License-Identifier: GPL-3.0-or-later
// The tested-games list the program ships with: what we saw of each GameCube / Wii disc without
// a recipe that we tried (tested_games.inc, made by tools/tested_games.py from the all-games
// pass and tools/data/tested_games.json; docs/tested-games.md). The hub's game list and game
// panel (ui/game_list.cpp, ui/launcher.cpp) and the Android app (platform/android/app_jni.cpp)
// show it next to such a game before it is built.
#pragma once

#include <string>

enum class TestedStatus
{
    Plays,     // we played it (menus and some gameplay): listed as Functional
    Runs,      // it built and started in our 20-second test; nobody has played it further
    Problem,   // something went wrong in our test (the note says what)
};

struct TestedGame
{
    const char* id;       // the disc's game ID
    TestedStatus status;
    const char* title;    // the name GameTDB gives it
    const char* note;     // one sentence for players, "" if none
};

// The list's entry for a game ID, nullptr if we haven't tried that disc
const TestedGame* TestedGames_Find(const std::string& gameId);

// What we saw, in a sentence or two for players ("In our tests: ...", with the entry's note)
std::string TestedGames_Text(const TestedGame& t);
