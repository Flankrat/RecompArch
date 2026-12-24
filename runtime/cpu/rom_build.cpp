// SPDX-License-Identifier: GPL-3.0-or-later
// The compiled code of the small consoles' games (rom_build.h).
#include "rom_build.h"
#include "game_dll.h"
#include "../game_folder.h"
#include "../install/rom_games.h"
#include "../platform/library_check.h"

#include <cstring>
#include <fstream>
#include <iterator>

namespace fs = std::filesystem;

// Written by tools/build_rom_code.py --stamps-cpp when the program is built
struct RomStamp { const char* core; const char* stamp; };
extern const RomStamp g_romStamps[];

namespace
{
std::string Utf8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

fs::path MissedList(const GameInfo& game) { return GameFolder_Of(game) / "missed_code.txt"; }   // (kRetroMissedFile)

// Whether the library holds the stamp this program's own scripts would give it
bool HasStamp(const fs::path& lib, const char* core)
{
    const char* want = nullptr;
    for (const RomStamp* s = g_romStamps; s->core; s++)
        if (!std::strcmp(s->core, core)) want = s->stamp;
    if (!want) return true;   // (a program built without Python: it can't tell)
    std::ifstream f(lib, std::ios::binary);
    const std::string all((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return all.find(want) != std::string::npos;
}
}   // namespace

bool RomBuild_Wanted(const GameInfo& game)
{
    const RomConsole* c = RomConsole_Of(&game);
    return !c || !*c->compiledSetting || Config_Family(GameFolder_SettingsOf(game), c->compiledSetting) == "1";
}

RomBuildState RomBuild_State(const GameInfo& game)
{
    if (!RomBuild_Wanted(game)) return RomBuildState::UpToDate;
    const fs::path lib = GameDll_Path(game);
    std::error_code ec;
    if (!fs::is_regular_file(lib, ec)) return RomBuildState::NotBuilt;
    if (!LibraryFile_Problem(lib).empty()) return RomBuildState::Damaged;   // (before the stamp: half a library can still hold it)
    if (!HasStamp(lib, game.core)) return RomBuildState::Outdated;
    const fs::file_time_type built = fs::last_write_time(lib, ec);
    const fs::file_time_type noted = fs::last_write_time(MissedList(game), ec);   // (rewritten only when it grows)
    return !ec && noted > built ? RomBuildState::MoreCode : RomBuildState::UpToDate;
}

std::string RomBuild_Reason(const GameInfo& game)
{
    switch (RomBuild_State(game))
    {
    case RomBuildState::NotBuilt: return "Not built yet";
    case RomBuildState::Damaged: return "Its library is damaged";
    case RomBuildState::Outdated: return "Built by an older version";
    case RomBuildState::MoreCode: return "Ran code that isn't built in yet";
    case RomBuildState::UpToDate: break;
    }
    return {};
}

std::vector<std::string> RomBuild_Args(const GameInfo& game, const fs::path& install, const fs::path& out, const fs::path& work)
{
    return { "--core", game.core, "--rom", Utf8(install / kRetroGameFile), "--missed", Utf8(MissedList(game)),
             "--out", Utf8(out), "--work", Utf8(work) };
}
