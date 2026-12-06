// recomparch_config_test: checks that config.ini keeps the program folder portable
// (runtime/config.cpp): paths inside the folder are written relative to it and read back
// relative to the folder config.ini is in, so a copied or moved folder uses its own game
// data, not the original's. Also the settings in layers (Config_UseLayered: global settings,
// a game's own differences on top). Works in a temporary folder; needs no game data.
//   recomparch_config_test     prints PASS/FAIL per check; exit code 1 if any failed
#include "config.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace fs = std::filesystem;

static int s_failed = 0;
#define CHECK(c) do { bool ok_ = (c); printf("%s %s\n", ok_ ? "PASS" : "FAIL", #c); if (!ok_) s_failed++; } while (0)

// what config.cpp needs from the rest of the runtime
void Log_Write(int, const std::string& s) { printf("  log: %s\n", s.c_str()); }
bool Platform_ReplaceFile(const std::string& from, const std::string& to)
{
    std::error_code ec;
    fs::rename(from, to, ec);   // replaces the target on Windows and POSIX
    return !ec;
}

// the value of "key = ..." in config.ini's [Paths] section
static std::string PathsValue(const fs::path& ini, const std::string& key)
{
    std::ifstream f(ini);
    std::string line;
    bool inPaths = false;
    while (std::getline(f, line))
    {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("[", 0) == 0) inPaths = line == "[Paths]";
        else if (inPaths && line.rfind(key + " =", 0) == 0)
            return line.size() > key.size() + 3 ? line.substr(key.size() + 3) : "";
    }
    return "<missing>";
}

static bool SamePath(const std::string& a, const fs::path& b)
{
    return fs::weakly_canonical(fs::path(a)) == fs::weakly_canonical(b);
}

int main()
{
    fs::path tmp = fs::temp_directory_path() / "recomparch_config_test";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::path a = tmp / "ProgramA", b = tmp / "ProgramB", outside = tmp / "Downloads";
    fs::create_directories(a / "game" / "RENE8P" / "sys");
    fs::create_directories(outside);

    // first start writes the defaults: empty paths
    Config_Load((a / "config.ini").string());
    CHECK(fs::exists(a / "config.ini"));
    CHECK(PathsValue(a / "config.ini", "data").empty());

    // the launcher remembers the game (absolute path, as it gets it) and a disc image elsewhere
    g_config.dataDir = (a / "game" / "RENE8P").string();
    g_config.isoPath = (outside / "disc.rvz").string();
    g_config.modsDir = (a / "mods").string();
    CHECK(Config_Save());
    CHECK(PathsValue(a / "config.ini", "data") == "game/RENE8P");   // inside the folder: relative
    CHECK(PathsValue(a / "config.ini", "mods") == "mods");
    CHECK(SamePath(PathsValue(a / "config.ini", "iso"), outside / "disc.rvz"));   // outside: absolute

    // reading it back resolves against the folder of config.ini
    g_config = Config{};
    Config_Load((a / "config.ini").string());
    CHECK(SamePath(g_config.dataDir, a / "game" / "RENE8P"));
    CHECK(SamePath(g_config.modsDir, a / "mods"));
    CHECK(SamePath(g_config.isoPath, outside / "disc.rvz"));

    // copy the whole folder: the copy uses ITS game folder, not the original's
    fs::copy(a, b, fs::copy_options::recursive);
    g_config = Config{};
    Config_Load((b / "config.ini").string());
    CHECK(SamePath(g_config.dataDir, b / "game" / "RENE8P"));
    CHECK(!SamePath(g_config.dataDir, a / "game" / "RENE8P"));
    CHECK(SamePath(g_config.isoPath, outside / "disc.rvz"));

    // an older config.ini with an absolute data path is still read as it is, and saving
    // turns it into a relative one
    {
        std::ofstream f(b / "config.ini", std::ios::trunc);
        f << "[Paths]\ndata = " << (b / "game" / "RENE8P").string() << "\n";
    }
    g_config = Config{};
    Config_Load((b / "config.ini").string());
    CHECK(SamePath(g_config.dataDir, b / "game" / "RENE8P"));
    CHECK(Config_Save());
    CHECK(PathsValue(b / "config.ini", "data") == "game/RENE8P");

    // game options ([Options]): saved and read back by "<game ID>.<id>", keys kept as written
    g_config = Config{};
    Config_Load((a / "config.ini").string());
    g_config.gameOptions["GALE01.ucf"] = true;
    g_config.gameOptions["GALE01.salty_runback"] = false;
    CHECK(Config_Save());
    g_config = Config{};
    Config_Load((a / "config.ini").string());
    CHECK(g_config.gameOptions.size() == 2);
    CHECK(g_config.gameOptions.count("GALE01.ucf") && g_config.gameOptions["GALE01.ucf"]);
    CHECK(g_config.gameOptions.count("GALE01.salty_runback") && !g_config.gameOptions["GALE01.salty_runback"]);

    // a folder whose name only starts like the program folder ("ProgramA2") is outside it
    fs::create_directories(tmp / "ProgramA2" / "game");
    g_config = Config{};
    Config_Load((a / "config.ini").string());
    g_config.dataDir = (tmp / "ProgramA2" / "game").string();
    CHECK(Config_Save());
    CHECK(SamePath(PathsValue(a / "config.ini", "data"), tmp / "ProgramA2" / "game"));

    // settings in layers (Config_UseLayered): a game's file holds only what differs from the
    // global settings, and a global change reaches the game unless it set its own
    {
        fs::path hub = tmp / "Hub", game = hub / "games" / "Melee";
        fs::create_directories(game);
        // the global settings: vsync off, frame rate 30
        g_config = Config{};
        Config_Load((hub / "config.ini").string());
        g_config.vsync = false;
        g_config.frameRate = 30;
        CHECK(Config_Save());
        // an old-style game file: a full copy with one difference (frame rate 60)
        g_config.frameRate = 60;
        { std::ofstream f(game / "config.ini", std::ios::binary); f << Config_Text(g_config); }
        Config_UseLayered((hub / "config.ini").string(), (game / "config.ini").string());
        CHECK(Config_Layered());
        CHECK(g_config.frameRate == 60);                      // the game's own value
        CHECK(Config_IsGameOverride(&g_config.frameRate, sizeof(int)));
        CHECK(!Config_IsGameOverride(&g_config.vsync, sizeof(bool)));
        // cut down to its difference: only frame_rate under [Video]
        std::ifstream f(game / "config.ini");
        std::string text((std::istreambuf_iterator<char>(f)), {});
        f.close();
        CHECK(text.find("frame_rate = 60") != std::string::npos);
        CHECK(text.find("vsync") == std::string::npos);
        CHECK(text.find("internal_scale") == std::string::npos);
        // a global change reaches the game (it didn't set vsync itself)
        Config_Switch((hub / "config.ini").string());
        CHECK(!Config_Layered());
        g_config.vsync = true;
        CHECK(Config_Save());
        Config_UseLayered((hub / "config.ini").string(), (game / "config.ini").string());
        CHECK(g_config.vsync && g_config.frameRate == 60);
        // putting a setting back to the global value takes it out of the game's file
        Config_ResetToGlobal(&g_config.frameRate, sizeof(int));
        CHECK(g_config.frameRate == 30 && !Config_IsGameOverride(&g_config.frameRate, sizeof(int)));
        std::ifstream f2(game / "config.ini");
        std::string text2((std::istreambuf_iterator<char>(f2)), {});
        CHECK(text2.find("frame_rate") == std::string::npos);
        f2.close();
        // a text setting (a button binding) of the game's own, and back to the global one
        g_config.bind[0] = "B";
        CHECK(Config_IsGameOverride(&g_config.bind[0]));
        CHECK(!Config_IsGameOverride(&g_config.bind[1]));
        Config_ResetToGlobal(&g_config.bind[0]);
        CHECK(g_config.bind[0] == Config_Global().bind[0] && !Config_IsGameOverride(&g_config.bind[0]));
        // a game's controller profile (only in the game's file) survives saving and loading
        g_config.padProfile[1] = "My Pad";
        g_config.xboxProfile[2] = "My Xbox Pad";   // (Xbox 360 / Xbox games' controllers)
        CHECK(Config_IsGameOverride(&g_config.padProfile[1]));
        CHECK(Config_IsGameOverride(&g_config.xboxProfile[2]));
        CHECK(Config_Save());
        Config_UseLayered((hub / "config.ini").string(), (game / "config.ini").string());
        CHECK(g_config.padProfile[1] == "My Pad" && Config_Global().padProfile[1].empty());
        CHECK(g_config.xboxProfile[2] == "My Xbox Pad" && Config_Global().xboxProfile[2].empty());
        CHECK(g_config.wiimoteProfile[1].empty() && !Config_IsGameOverride(&g_config.wiimoteProfile[1]));
        Config_Switch((hub / "config.ini").string());
    }

    // settings_version 2: a file from before it (no version line) that saved the old shader
    // default, hybrid, gets specialized once; a game's own hybrid stays; saved files keep it.
    // (Version 3, specialized becoming hybrid once, is Android's only: on this PC build the file
    // just gets the new version number.)
    {
        fs::path hub = tmp / "MigrateHub", game = hub / "games" / "Sunshine";
        fs::create_directories(game);
        std::ofstream(hub / "config.ini") << "[Video]\nshader_mode = hybrid\nvsync = true\n";
        Config_Switch((hub / "config.ini").string());
        CHECK(g_config.shaderMode == 0 && g_config.vsync && g_config.settingsVersion == 3);
        std::ifstream f(hub / "config.ini");
        std::string text((std::istreambuf_iterator<char>(f)), {});
        f.close();
        CHECK(text.find("shader_mode = specialized") != std::string::npos);
        CHECK(text.find("settings_version = 3") != std::string::npos);
        // chosen again after the change: it stays
        g_config.shaderMode = 2;
        CHECK(Config_Save());
        g_config = Config{};
        Config_Switch((game / "x.ini").string());   // (switch away and back: loads the file again)
        Config_Switch((hub / "config.ini").string());
        CHECK(g_config.shaderMode == 2);
        g_config.shaderMode = 0;
        CHECK(Config_Save());
        // a game's own settings file asking for hybrid keeps it
        std::ofstream(game / "config.ini") << "; game settings: only what differs from the global settings\n[Video]\nshader_mode = hybrid\n";
        Config_UseLayered((hub / "config.ini").string(), (game / "config.ini").string());
        CHECK(g_config.shaderMode == 2 && Config_Global().shaderMode == 0);
        Config_Switch((hub / "config.ini").string());
        // a new file starts with the new default
        g_config = Config{};
        CHECK(g_config.shaderMode == 0);
    }

    fs::remove_all(tmp, ec);
    printf(s_failed ? "%d FAILED\n" : "ALL PASSED (0 failed)\n", s_failed);
    return s_failed ? 1 : 0;
}
