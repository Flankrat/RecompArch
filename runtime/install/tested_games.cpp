// SPDX-License-Identifier: GPL-3.0-or-later
// The tested-games list (tested_games.h)
#include "tested_games.h"

#include <algorithm>
#include <iterator>

namespace
{
// sorted by game ID (tools/tested_games.py writes it so): looked up by binary search
const TestedGame kTestedGames[] = {
#include "tested_games.inc"
};
// one row per console, sorted by its id (also written by tools/tested_games.py), and an empty end
// row so the table is never empty
const TestedConsole kTestedConsoles[] = {
#include "tested_consoles.inc"
};
}   // namespace

const TestedConsole* TestedConsoles_Find(const std::string& console)
{
    if (console.empty()) return nullptr;
    for (const TestedConsole& c : kTestedConsoles)
        if (*c.console && console == c.console) return &c;
    return nullptr;
}

const TestedGame* TestedGames_Find(const std::string& id)
{
    auto it = std::lower_bound(std::begin(kTestedGames), std::end(kTestedGames), id,
                               [](const TestedGame& g, const std::string& k) { return k.compare(g.id) > 0; });
    return it != std::end(kTestedGames) && id == it->id ? &*it : nullptr;
}

std::string TestedGames_Text(const TestedGame& t)
{
    const char* what = t.status == TestedStatus::Plays ? "In our tests: we played it (menus and some gameplay)."
                       : t.status == TestedStatus::Runs
                           ? "In our tests: it built and started (20 seconds, pressing buttons); nobody has played it further yet."
                           : "In our tests: something went wrong.";
    return *t.note ? std::string(what) + " " + t.note : std::string(what);
}
