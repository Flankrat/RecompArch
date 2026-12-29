// SPDX-License-Identifier: GPL-3.0-or-later
#include "game_status.h"
#include "../game.h"
#include "../install/tested_games.h"
#include "../platform/library_check.h"

#include <cstring>
#include <map>

namespace
{
// played through from start to end: Sonic and the Black Knight, which this project started from (it
// was fully playable there already)
bool PlayedThrough(const GameInfo* g) { return g && g->id && !std::strcmp(g->id, "blackknight"); }
// an Xbox or Xbox 360 disc's ID when no recipe knows it: its 8-digit title ID (install.h Install_GameId)
bool IsXboxTitle(const std::string& id) { return id.size() == 8; }
}   // namespace

bool GameStatus_TestedFunctional(const std::string& id)
{
    const TestedGame* t = TestedGames_Find(id);
    return t && t->status == TestedStatus::Plays;
}

bool GameStatus_LibraryDamaged(const std::filesystem::path& library)
{
    struct Seen { uintmax_t size; std::filesystem::file_time_type time; bool damaged; };
    static std::map<std::filesystem::path, Seen> seen;
    std::error_code ec, tc;
    const uintmax_t size = std::filesystem::file_size(library, ec);
    const auto time = std::filesystem::last_write_time(library, tc);
    if (ec || tc) return false;   // (not there: not built, which is another answer)
    const auto it = seen.find(library);
    if (it != seen.end() && it->second.size == size && it->second.time == time) return it->second.damaged;
    const bool damaged = !LibraryFile_Problem(library).empty();
    seen[library] = { size, time, damaged };
    return damaged;
}

GameStatus GameStatus_Installed(const GameInfo* g, const std::string& id, bool built, bool outdated, bool damaged)
{
    built = built && !damaged;
    GameStatus s;
    s.experimental = g && g->experimental;
    if (!g)
    {
        s.status = "Unknown release";
        return s;
    }
    s.ready = built;
    s.status = damaged ? "Rebuild needed" : !built ? "Not built yet" : outdated ? "Update available" : "Ready";
    if (Game_IsExternal(g))
    {
        // (the Xbox and Xbox 360 games are still being brought up: README.md, Games)
        s.compat = "In progress";
        return s;
    }
    // Functional (every recipe game, and the experimental ones we tested), else Experimental (a disc
    // nobody has tried yet); known before it is built
    if (g->experimental) s.tested = TestedGames_Find(id);
    if (s.experimental && GameStatus_TestedFunctional(id)) s.experimental = false;
    s.compat = PlayedThrough(g) ? "Playable" : s.experimental ? "Experimental" : "Functional";
    return s;
}

GameStatus GameStatus_NotInstalled(const GameInfo* g, const std::string& id)
{
    GameStatus s;
    // a GameCube or Wii disc no recipe knows installs as an experimental game (local_games.h), unless
    // we have tested it; an Xbox one can't: only the Xbox games with a recipe have a program
    s.unplayable = !g && IsXboxTitle(id);
    s.experimental = !g && !s.unplayable && !GameStatus_TestedFunctional(id);
    if (!g) s.tested = TestedGames_Find(id);
    s.status = s.unplayable ? "Not supported" : "Not installed";
    if (!s.unplayable)
        s.compat = g && Game_IsExternal(g) ? "In progress"
                   : PlayedThrough(g)      ? "Playable"
                   : s.experimental        ? "Experimental"
                                           : "Functional";
    return s;
}

std::string GameStatus_Console(const GameInfo* g, const std::string& id)
{
    if (g) return g->console ? g->console : "";
    // (GameTDB's IDs: a Wii disc's starts with R or S, a GameCube one's with another letter)
    if (id.size() == 6) return id[0] == 'R' || id[0] == 'S' ? "wii" : "gc";
    return IsXboxTitle(id) ? "xbox" : "";
}

bool GameStatus_RunsWell(const std::string& compat) { return compat == "Playable" || compat == "Functional"; }
