// SPDX-License-Identifier: GPL-2.0-only
// Starting the program of another core's game (external.h)
#include "external.h"
#include "config.h"
#include "game.h"
#include "log.h"
#include "install/releases.h"
#include "platform/platform.h"

#include <algorithm>
#include <cstring>

namespace fs = std::filesystem;

fs::path External_ProgramPath(const GameInfo& game)
{
    fs::path p = Platform_ExeDir() / fs::path(std::u8string((const char8_t*)game.program));
#ifdef _WIN32
    p += ".exe";
#endif
    return p.make_preferred();
}

bool External_ProgramBuilt(const GameInfo& game)
{
    std::error_code ec;
    return Game_IsExternal(&game) && fs::is_regular_file(External_ProgramPath(game), ec);
}

std::vector<std::string> External_Args(const GameInfo& game, const fs::path& data)
{
    std::vector<std::string> a;
    auto b = [](bool v) { return v ? "true" : "false"; };
    std::u8string d = fs::absolute(data).u8string();
    std::string dataDir(d.begin(), d.end());
    if (strcmp(game.core, "core_x360") == 0)
    {
        // ReXGlue settings (its docs: reference/cvars.md); the command line outranks the
        // program's own config file, so the launcher's choice wins on every start, while
        // settings the launcher doesn't have stay as set in the game's own overlay (F4)
        const Config& c = g_config;
        a.push_back("--title.game_root=" + dataDir);
        a.push_back(std::string("--ui.fullscreen=") + b(c.fullscreen));
        a.push_back(std::string("--gpu.vsync=") + b(c.vsync));
        a.push_back("--ui.window_width=" + std::to_string(c.windowWidth));
        a.push_back("--ui.window_height=" + std::to_string(c.windowHeight));
        int scale = std::clamp(c.xboxScale, 1, 4);
        a.push_back("--gpu.resolution_scale_x=" + std::to_string(scale));
        a.push_back("--gpu.resolution_scale_y=" + std::to_string(scale));
        a.push_back(std::string("--hid.vibration=") + b(c.rumble));
        // saves, logs and its config next to this program's own files when those aren't next
        // to the exe (Linux AppImage: the exe's folder is read-only)
        fs::path user = Platform_UserDir(), exeDir = Platform_ExeDir();
        if (fs::weakly_canonical(user) != fs::weakly_canonical(exeDir))
        {
            std::u8string r = (user / "cores" / External_ProgramPath(game).parent_path().filename()).u8string();
            a.push_back("--app.root=" + std::string(r.begin(), r.end()));
        }
    }
    else
    {
        // core_xbox (cores/xbox/host/main.c): the game's folder; the xboxrecomp runtime has
        // no settings on its command line
        a.push_back("--game");
        a.push_back(dataDir);
    }
    return a;
}

bool External_Run(const GameRelease& release, const fs::path& data, std::string& error)
{
    const GameInfo& game = *release.gameInfo;
    fs::path exe = External_ProgramPath(game);
    if (!External_ProgramBuilt(game))
    {
        error = std::string(game.title) + " runs in its own program, which is not built: " + exe.string() +
                " is missing (see docs/adding-a-game.md, " + (strcmp(game.core, "core_x360") == 0 ? "cores/x360" : "cores/xbox") +
                ").";
        return false;
    }
    std::vector<std::string> args = External_Args(game, data);
    std::string line;
    for (auto& s : args) line += " " + s;
    LOG_INFO("starting {} ({} {}):{}", exe.string(), game.title, release.name, line);
    fs::path work = strcmp(game.core, "core_xbox") == 0 ? data : exe.parent_path();
    return Platform_ExecProgram(exe, args, work, error);
}
