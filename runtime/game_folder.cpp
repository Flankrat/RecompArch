// SPDX-License-Identifier: GPL-2.0-only
// Each game's own folder in the hub (game_folder.h).
#include "game_folder.h"
#include "config.h"
#include "install/local_games.h"
#include "install/releases.h"
#include "log.h"
#include "platform/platform.h"

#include <algorithm>

namespace fs = std::filesystem;

bool GameFolder_PerGame() { return kGameCount > 1; }

fs::path GameFolder_Of(const GameInfo& game)
{
    if (!GameFolder_PerGame() || !game.folder || !*game.folder) return Platform_UserDir();
    return Platform_UserDir() / "games" / game.folder;
}

fs::path GameFolder_Current()
{
    const GameInfo* g = Game_Current();
    return g ? GameFolder_Of(*g) : Platform_UserDir();
}

std::vector<fs::path> GameFolder_FindInstalls(const fs::path& flatGameDir)
{
    std::vector<fs::path> found = Release_FindInstalls(flatGameDir);
    if (GameFolder_PerGame())
        for (size_t i = 0, n = Game_Count(); i < n; i++)
            for (const fs::path& p : Release_FindInstalls(GameFolder_Of(*Game_At(i)) / "game"))
                if (std::find(found.begin(), found.end(), p) == found.end()) found.push_back(p);
    std::sort(found.begin(), found.end());
    return found;
}

fs::path GameFolder_InstallDir(const std::string& gameId, const fs::path& flatGameDir, const std::string& title)
{
    const GameRelease* rel = Release_Find(gameId);
    if (GameFolder_PerGame() && rel && rel->gameInfo) return GameFolder_Of(*rel->gameInfo) / "game" / gameId;
    // the hub: a disc without a recipe (an experimental game) gets a folder named by its title
    if (GameFolder_PerGame() && !rel && gameId.size() == 6)
        return Platform_UserDir() / "games" / LocalGames_FolderFor({ gameId, "", title }) / "game" / gameId;
    return flatGameDir / gameId;
}

void GameFolder_UseSettings(const GameInfo& game)
{
    if (!GameFolder_PerGame()) return;
    fs::path dir = GameFolder_Of(game);
    std::error_code ec;
    fs::create_directories(dir, ec);
    fs::path cfg = dir / "config.ini";
    if (Config_Layered() && Config_Path() == cfg.string()) return;
    LOG_INFO("settings: {}", cfg.string());
    // the hub's config.ini holds the global settings, the game's only what differs for it
    // (config.h Config_UseLayered, as Dolphin's global and per-game settings)
    Config_UseLayered((Platform_UserDir() / "config.ini").string(), cfg.string());
}

void GameFolder_RememberLast(const std::string& dataDir)
{
    if (GameFolder_PerGame())
        Config_SetDataIn((Platform_UserDir() / "config.ini").string(), dataDir);
}
