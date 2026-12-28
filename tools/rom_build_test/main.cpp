// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_rom_build_test: what the hub and "Build all" say about a small console's compiled game (runtime/cpu/rom_build.h):
// not built, damaged, built by another version, code to add, up to date. The library is this program's own file (the same format).
#include "cpu/rom_build.h"
#include "game_folder.h"
#include "install/rom_games.h"
#include "../test_harness/half_library.h"

#include <chrono>
#include <cstdio>
#include <random>

namespace fs = std::filesystem;

static int s_failed = 0, s_checks = 0;
#define CHECK(ok) ((ok) ? (void)s_checks++ : (void)(s_checks++, s_failed++, std::printf("FAILED line %d: %s\n", __LINE__, #ok)))

// What rom_build.cpp asks the rest of the program for
static fs::path s_folder;
struct RomStamp { const char* core; const char* stamp; };
extern const RomStamp g_romStamps[];
const RomStamp g_romStamps[] = { { "core_test", "stamp-of-this-program" }, { nullptr, nullptr } };
fs::path GameDll_Path(const GameInfo&, const std::vector<fs::path>&) { return s_folder / "game.lib"; }
fs::path GameFolder_Of(const GameInfo&) { return s_folder; }
static RomConsole s_console{};
static std::string s_setting;    // what the player's settings say for the console's compiledSetting
const RomConsole* RomConsole_Of(const GameInfo*) { return &s_console; }
fs::path Rom_ProgramFile(const fs::path& data) { return data / kRetroGameFile; }   // (a one-file game's; the others: rom_test)
Config GameFolder_SettingsOf(const GameInfo&) { return {}; }
std::string Config_Family(const Config&, const std::string& key) { return key == "test.compiled" ? s_setting : ""; }

int main()
{
    std::random_device random;
    s_folder = fs::temp_directory_path() / ("recomparch_rom_build_test_" + std::to_string(random()) + "_" + std::to_string(random()));
    if (!fs::create_directory(s_folder)) { std::printf("no folder of its own: %s\n", s_folder.string().c_str()); return 1; }
    GameInfo game{};
    game.core = "core_test";
    const fs::path lib = s_folder / "game.lib", missed = s_folder / "missed_code.txt";
    const auto is = [&](RomBuildState state, const char* reason) { return RomBuild_State(game) == state && RomBuild_Reason(game) == reason; };
    const auto add = [&](const char* text) { std::ofstream(lib, std::ios::binary | std::ios::app) << text; };
    CHECK(is(RomBuildState::NotBuilt, "Not built yet"));

    // half a library that still holds the stamp: before, this read as "up to date"
    CHECK(HalfLibrary(lib));
    add("stamp-of-this-program");
    CHECK(is(RomBuildState::Damaged, "Its library is damaged"));
    CHECK(HalfLibrary(lib));   // ... and one without it isn't just "built by an older version": that would be looked at first, not built
    CHECK(is(RomBuildState::Damaged, "Its library is damaged"));
    std::ofstream(lib, std::ios::binary | std::ios::trunc).close();
    CHECK(is(RomBuildState::Damaged, "Its library is damaged"));

    // a console whose games play interpreted: nothing to do, whatever is there, until the player asks for compiled code
    CHECK(RomBuild_Wanted(game));
    s_console.compiledSetting = "test.compiled", s_setting = "0";
    CHECK(!RomBuild_Wanted(game) && is(RomBuildState::UpToDate, ""));
    fs::remove(lib);
    CHECK(is(RomBuildState::UpToDate, ""));
    s_setting = "1";
    CHECK(RomBuild_Wanted(game) && is(RomBuildState::NotBuilt, "Not built yet"));

    // a whole one (this program holds the stamp: it is in the list above)
    fs::copy_file(ThisProgram(), lib, fs::copy_options::overwrite_existing);
    CHECK(is(RomBuildState::UpToDate, ""));
    std::ofstream(missed) << "1234";
    fs::last_write_time(missed, fs::last_write_time(lib) + std::chrono::seconds(5));
    CHECK(is(RomBuildState::MoreCode, "Ran code that isn't built in yet"));
    fs::last_write_time(missed, fs::last_write_time(lib) - std::chrono::seconds(5));
    CHECK(is(RomBuildState::UpToDate, ""));

    // a whole one of another version: every place the stamp stands in is changed
    {
        std::ifstream in(lib, std::ios::binary);
        std::string all((std::istreambuf_iterator<char>(in)), {});
        in.close();
        for (size_t at = 0; (at = all.find(g_romStamps[0].stamp, at)) != std::string::npos;) all[at] = 'S';
        std::ofstream(lib, std::ios::binary | std::ios::trunc).write(all.data(), std::streamsize(all.size()));
    }
    CHECK(is(RomBuildState::Outdated, "Built by an older version"));
    std::error_code ec;
    fs::remove_all(s_folder, ec);
    std::printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
