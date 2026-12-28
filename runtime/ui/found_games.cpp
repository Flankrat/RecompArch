// SPDX-License-Identifier: GPL-3.0-or-later
#include "found_games.h"

#include <algorithm>
#include <set>

namespace fs = std::filesystem;

namespace
{
bool In(const fs::path& file, const std::vector<fs::path>& folders)
{
    // (by whole folder names: C:\Games2 isn't in C:\Games)
    return std::any_of(folders.begin(), folders.end(), [&](fs::path dir) {
        if (!dir.has_filename()) dir = dir.parent_path();   // ("C:\Games\")
        return std::mismatch(dir.begin(), dir.end(), file.begin(), file.end()).first == dir.end();
    });
}
}   // namespace

std::vector<FoundGame> FoundGames_List(const std::vector<fs::path>& folders, const std::vector<FoundImage>& images,
                                       const std::vector<fs::path>& unknown, const std::vector<fs::path>& crashed,
                                       const std::vector<fs::path>& locked, const std::vector<KnownGame>& games,
                                       const std::vector<FoundUnsupported>& unsupported)
{
    std::vector<FoundGame> out;
    // (a file is found twice when a folder and one inside it are both searched: listed once)
    std::set<fs::path> listed;
    for (const FoundImage& img : images)
    {
        if (!In(img.file, folders) || !listed.insert(img.file.lexically_normal()).second) continue;
        FoundGame f;
        f.file = img.file;
        f.id = img.id;
        auto g = std::find_if(games.begin(), games.end(), [&](const KnownGame& k) { return img.id.empty() ? k.image == img.file : k.id == img.id; });
        if (g != games.end())
        {
            f.title = g->title;
            f.console = g->console;
            f.state = g->installed           ? FoundGame::State::Installed
                      : g->noRecipe          ? FoundGame::State::NoRecipe
                      : g->image == img.file ? FoundGame::State::Ready
                                             : FoundGame::State::Copy;
        }
        if (!img.needsKey.empty() && f.state != FoundGame::State::Installed)
        {
            f.console = img.needsKey;
            f.state = FoundGame::State::NeedsKey;
            f.why = FoundGame_KeyWhy(img.needsKey);
        }
        out.push_back(std::move(f));
    }
    for (const fs::path& p : locked)
        if (In(p, folders) && listed.insert(p.lexically_normal()).second) out.push_back({ FoundGame::State::Locked, p, "", "", "", "" });
    for (const fs::path& p : crashed)
        if (In(p, folders) && listed.insert(p.lexically_normal()).second) out.push_back({ FoundGame::State::Unreadable, p, "", "", "", "" });
    for (const FoundUnsupported& u : unsupported)   // (before the unknown ones, which have these files too)
        if (In(u.file, folders) && listed.insert(u.file.lexically_normal()).second)
            out.push_back({ FoundGame::State::NoRecipe, u.file, "", "", u.console, u.why });
    for (const fs::path& p : unknown)
        if (In(p, folders) && listed.insert(p.lexically_normal()).second) out.push_back({ FoundGame::State::Unknown, p, "", "", "", "" });
    std::stable_sort(out.begin(), out.end(), [](const FoundGame& a, const FoundGame& b) {
        return a.state != b.state ? a.state < b.state : a.title < b.title;
    });
    return out;
}

std::string FoundGame_KeyText(const std::string& console) { return "Needs your " + console + " key file"; }

std::string FoundGame_KeyWhy(const std::string& console)
{
    return "This " + console + " game is encrypted. Add your " + console +
           " key file in Options > Settings..., Program, \"Key files...\", and it can be installed.";
}

std::string FoundGame_BuildFailedHint(bool keyMissing, const std::string& log)
{
    return keyMissing ? "Add it in Options > Settings..., Program, \"Key files...\", then build the game again." : "Its log: " + log;
}

std::string FoundGame_StateText(const FoundGame& game)
{
    switch (game.state)
    {
    case FoundGame::State::Ready: return "Ready to install";
    case FoundGame::State::NeedsKey: return FoundGame_KeyText(game.console);
    case FoundGame::State::Installed: return "Already installed";
    case FoundGame::State::Copy: return "Another copy";
    case FoundGame::State::NoRecipe: return "Not supported yet";
    case FoundGame::State::Locked: return "Can't be opened";
    case FoundGame::State::Unreadable: return "Can't be read";
    case FoundGame::State::Unknown: break;
    }
    return "Not recognized";
}

const char* FoundGame_Why(FoundGame::State state)
{
    switch (state)
    {
    case FoundGame::State::Copy: return "The game list shows this game once, with another file from your game folders.";
    case FoundGame::State::NoRecipe: return "An Xbox or Xbox 360 game has to be added to RecompArch before it can be played.";
    case FoundGame::State::Locked:
        return "The system didn't let RecompArch open this file: you may not have permission to read it, or another program is using it.";
    case FoundGame::State::Unreadable:
        return "Reading this file ended the program before, so it is skipped until the file changes. It may be damaged.";
    case FoundGame::State::Unknown: return "This is not a game of a console RecompArch plays, or the file is damaged.";
    default: return "";
    }
}
