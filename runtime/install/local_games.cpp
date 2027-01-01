// SPDX-License-Identifier: GPL-3.0-or-later
// Experimental games: installed GameCube/Wii discs without a built-in recipe (local_games.h).
#include "local_games.h"
#include "releases.h"
#include "rom_games.h"
#include "verify.h"
#include "title_db.h"
#include "wii_title.h"
#include "../game.h"
#include "../platform/utf8_path.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <format>
#include <fstream>
#include <mutex>
#include <vector>

namespace fs = std::filesystem;

namespace
{
constexpr uint32_t kWiiMagic = 0x5D1C9EA3, kGcMagic = 0xC2339F3D;   // boot.bin 0x18 / 0x1C

// A console's system settings per region (the game ID's fourth character), as
// tools/new_game.py REGIONS: name, area, model, code, video, game, country
struct RegionSettings
{
    char letter;
    const char *name, *area, *model, *code, *video, *game;
    uint8_t country;
};
constexpr RegionSettings kRegions[] = {
    { 'E', "USA", "USA", "RVL-001(USA)", "LU", "NTSC", "US", 0x31 },
    { 'J', "Japan", "JPN", "RVL-001(JPN)", "LJ", "NTSC", "JP", 0x01 },
    { 'K', "Korea", "KOR", "RVL-001(KOR)", "LKM", "NTSC", "KR", 0x88 },
};
// every other letter (P, D, F, S, I, X, Y, ...)
constexpr RegionSettings kEurope = { 0, "Europe", "EUR", "RVL-001(EUR)", "LEH", "PAL", "EU", 0x6E };

const RegionSettings& RegionOf(const std::string& gameId)
{
    for (const RegionSettings& r : kRegions)
        if (gameId.size() > 3 && gameId[3] == r.letter) return r;
    return kEurope;
}

// One experimental game: its strings, and the GameInfo and GameRelease pointing into them
struct LocalGame
{
    std::string id, title, folder, console, gameId;
    std::string region;   // (a small console's game: from its file's name)
    GameInfo info{};
    GameRelease release{};
    const GameRelease* base = nullptr;   // a variant: the supported release it is another revision of
    int revision = 0;
};
// Held by every function here that uses what follows: the Android app looks games up on several threads while an
// install finds the new one. (Recursive: looking for games looks up releases, which come back here.) An entry is
// never changed again once it is there, so what the functions hand out can be read without it.
std::recursive_mutex s_lock;
// a deque: adding entries never moves the ones there (pointers to them are kept elsewhere)
std::deque<LocalGame> s_games;
bool s_scanned = false;
fs::path s_hubDir;   // LocalGames_SetHubDir (none: no experimental games)

uint32_t Be32(const unsigned char* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

// the header's name is Latin-1 (Shift JIS on Japanese discs: there only its ASCII is kept)
std::string HeaderTitle(const char* p, size_t n, bool japanese)
{
    std::string s;
    for (size_t i = 0; i < n && p[i]; i++)
    {
        unsigned char c = (unsigned char)p[i];
        if (c < 0x80) s += (char)c;
        else if (!japanese) { s += (char)(0xC0 | c >> 6); s += (char)(0x80 | (c & 0x3F)); }
    }
    while (!s.empty() && s.back() == ' ') s.pop_back();
    while (!s.empty() && s.front() == ' ') s.erase(s.begin());
    return s;
}

const GameRelease* BuiltInRelease(const std::string& gameId)
{
    for (size_t i = 0; i < kReleaseCount; i++)
        if (gameId == kReleases[i]->gameId) return kReleases[i];
    return nullptr;
}
bool BuiltIn(const std::string& gameId) { return BuiltInRelease(gameId) != nullptr; }

// The first line of an install's recomparch_release.txt, or ""
std::string MarkerId(const fs::path& data)
{
    std::ifstream f(data / kReleaseMarker);
    std::string line;
    if (f) std::getline(f, line);
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
    return line;
}

// The disc's revision (sys/boot.bin byte 7), or -1
int RevisionOf(const fs::path& data)
{
    std::ifstream f(data / "sys" / "boot.bin", std::ios::binary);
    char h[8] = {};
    return f && f.read(h, 8) ? (unsigned char)h[7] : -1;
}

// An install of another revision of a built-in game's disc, in that game's own folder (put
// there by an older version's installer, or copied there by hand): moved to the variant's
// folder (LocalGames_VariantDir) and marked, so it plays as a game of its own. Not when that
// folder is taken (another install of the same revision) or the move fails: it stays as it
// is, and the launcher says it is an unsupported version.
void MoveVariant(const fs::path& data, const DiscHeader& disc)
{
    const GameRelease* base = BuiltInRelease(disc.gameId);
    std::string problem;
    if (!base || Install_QuickCheck(data, problem) != DataStatus::OtherVersion) return;
    int revision = RevisionOf(data);
    fs::path to = LocalGames_VariantDir(*base, revision);
    std::error_code ec;
    if (to.empty() || fs::exists(to, ec)) return;
    fs::create_directories(to.parent_path(), ec);
    fs::rename(data, to, ec);
    if (ec)
    {
        fprintf(stderr, "variant: can't move %s to %s (%s)\n", PathShown(data).c_str(), PathShown(to).c_str(), ec.message().c_str());
        return;
    }
    LocalGames_MarkVariant(to, disc.gameId, revision);
    fprintf(stderr, "variant: revision %d of %s moved to %s\n", revision, disc.gameId.c_str(), PathShown(to).c_str());
}

std::vector<fs::path> GameFolders()
{
    std::error_code ec;
    std::vector<fs::path> folders;
    for (auto& e : fs::directory_iterator(s_hubDir / "games", ec))
        if (e.is_directory(ec)) folders.push_back(e.path());
    std::sort(folders.begin(), folders.end());
    return folders;
}

std::vector<fs::path> InstallsIn(const fs::path& folder)
{
    std::error_code ec;
    std::vector<fs::path> installs;
    for (auto& e : fs::directory_iterator(folder / "game", ec))
        if (e.is_directory(ec)) installs.push_back(e.path());
    std::sort(installs.begin(), installs.end());
    return installs;
}

// Adds an installed game of a small console (rom_games.h)
void AddRom(const RomInfo& rom, const fs::path& folder)
{
    for (const LocalGame& g : s_games)
        if (g.gameId == rom.id) return;
    LocalGame& g = s_games.emplace_back();
    g.gameId = g.id = rom.id;   // (its code library is game_code/<id>.dll)
    for (char& c : g.id) c = (char)std::tolower((unsigned char)c);
    g.title = rom.title;
    g.region = rom.region;
    const auto u = folder.filename().u8string();
    g.folder.assign(u.begin(), u.end());
    g.console = rom.console->console;
    g.info = GameInfo{ g.id.c_str(), g.title.c_str(), g.region.c_str(), 0, "", nullptr, 0, nullptr, rom.console->core, "",
                       g.console.c_str(), g.folder.c_str(), true };
    g.release = GameRelease{ g.gameId.c_str(), g.region.c_str(), 0, "", "", "", "", "", 0, nullptr, 0, &g.info };
    fprintf(stderr, "%s game: %s (%s)\n", rom.console->name, g.title.c_str(), g.gameId.c_str());
}

// Adds the experimental games installed under games/*/game/<ID>/ that aren't known yet
void Scan()
{
    s_scanned = true;
    // only the hub has game folders (a one-game program plays its own game only)
    if (kGameCount < 2 || s_hubDir.empty()) return;
    std::error_code ec;
    // another revision of a built-in game in its folder: to a folder of its own first
    for (const fs::path& folder : GameFolders())
        for (const fs::path& data : InstallsIn(folder))
        {
            DiscHeader disc;
            if (LocalGames_ReadHeader(data, disc) && BuiltIn(disc.gameId) && !fs::exists(data / kReleaseMarker, ec))
                MoveVariant(data, disc);
        }
    for (const fs::path& folder : GameFolders())
    {
        for (const fs::path& data : InstallsIn(folder))
        {
            if (RomInfo rom; Rom_ReadInstall(data, rom))
            {
                AddRom(rom, folder);
                continue;
            }
            DiscHeader disc;
            if (!LocalGames_ReadHeader(data, disc)) continue;
            // a marker names the release: a mod release's folder (Project+ on the USA Brawl disc:
            // a built-in release, not a disc of its own), or a variant (another revision of a
            // built-in game's disc: R8PEV1 on an R8PE01 disc)
            std::string marker = MarkerId(data);
            const GameRelease* base = nullptr;
            if (!marker.empty())
            {
                base = BuiltInRelease(disc.gameId);
                bool variant = base && marker.size() == 6 && marker.compare(0, 4, disc.gameId, 0, 4) == 0 &&
                               marker[4] == 'V' && !BuiltIn(marker);
                if (!variant) continue;
            }
            else if (BuiltIn(disc.gameId))
                continue;
            std::string gameId = base ? marker : disc.gameId;
            bool known = false;
            for (const LocalGame& g : s_games) known |= g.gameId == gameId;
            if (known) continue;
            const RegionSettings& reg = RegionOf(gameId);
            LocalGame& g = s_games.emplace_back();
            g.base = base;
            g.revision = base ? RevisionOf(data) : 0;
            if (base)
            {
                // its recipe's name has the whole variant ID: another revision of the same
                // game may be installed too (tools/new_game.py --local names it the same way)
                g.id = "x";
                for (char c : gameId) g.id += (char)std::tolower((unsigned char)c);
                g.title = std::format("{} (revision {})", base->gameInfo->title, g.revision);
            }
            else
            {
                g.id = LocalGames_RecipeName(disc.gameId);
                // the name players know, from GameTDB's lists as in Dolphin's game list (the
                // header's own name is often an internal one: "AnimalCrossing"), else that
                g.title = TitleDb_Name(disc.gameId);
                if (g.title.empty()) g.title = disc.title.empty() ? disc.gameId : disc.title;
            }
            auto u = folder.filename().u8string();
            g.folder.assign(u.begin(), u.end());
            g.console = disc.console;
            g.gameId = gameId;
            g.info = GameInfo{ g.id.c_str(), g.title.c_str(), reg.name, 0, "", nullptr, 0, nullptr, "core_gc_wii", "",
                               g.console.c_str(), g.folder.c_str(), true };
            // Wii games played with the Wii Remote alone, held sideways, that don't take a
            // Nunchuk: their Auto controller is a sideways remote with nothing plugged in
            // (input/motion.cpp). An experimental game has no recipe saying so, and Auto gave
            // the emulated remote a Nunchuk: Excite Truck stopped to ask for it to be
            // unplugged. By the disc's first three ID letters (any region).
            static const char* const kSidewaysOnly[] = {
                "REX",   // Excite Truck
                "RK5",   // Kirby's Epic Yarn
                "SUK",   // Kirby's Return to Dream Land
                "RWL",   // Wario Land: Shake It!
            };
            if (!base && g.console == "wii")
                for (const char* p : kSidewaysOnly)
                    if (gameId.compare(0, 3, p) == 0) g.info.motionProfile = "sideways";
            if (base && base->gameInfo)
            {
                // the supported game's controls and mod regions: the same game
                const GameInfo& b = *base->gameInfo;
                g.info.gameBananaId = b.gameBananaId;
                g.info.motionProfile = b.motionProfile;
                g.info.modRegions = b.modRegions;
                g.info.modRegionCount = b.modRegionCount;
                g.info.inputActions = b.inputActions;
                g.info.gameCubeController = b.gameCubeController;
            }
            uint64_t titleId = std::stoull(Wii_TitlesFolder(data, disc.gameId), nullptr, 16) << 32;   // (a disc with a channel has another)
            for (int k = 0; k < 4; k++) titleId |= (uint64_t)(unsigned char)g.gameId[k] << (24 - 8 * k);
            // no file list: nobody has listed this disc's files, so a check of the install
            // only looks at what is there (install/verify.cpp)
            g.release = GameRelease{ g.gameId.c_str(), reg.name, titleId, reg.area, reg.model, reg.code, reg.video,
                                     reg.game, reg.country, nullptr, 0, &g.info };
            // (stderr: this file is also in tools without the program's log; the launcher logs it)
            fprintf(stderr, "experimental game: %s (%s, %s)\n", g.title.c_str(), g.gameId.c_str(), g.console.c_str());
        }
    }
}

void EnsureScanned()
{
    if (!s_scanned) Scan();
}
}   // namespace

bool LocalGames_ReadHeader(const fs::path& data, DiscHeader& out)
{
    std::ifstream f(data / "sys" / "boot.bin", std::ios::binary);
    unsigned char h[0x80] = {};
    if (!f || !f.read((char*)h, sizeof(h))) return false;
    if (Be32(h + 0x18) == kWiiMagic) out.console = "wii";
    else if (Be32(h + 0x1C) == kGcMagic) out.console = "gc";
    else return false;
    out.gameId.assign((const char*)h, 6);
    for (char c : out.gameId)
        if (!std::isalnum((unsigned char)c)) return false;
    out.title = HeaderTitle((const char*)h + 0x20, sizeof(h) - 0x20, out.gameId[3] == 'J');
    return true;
}

std::string LocalGames_RecipeName(const std::string& gameId)
{
    std::string s = "x";
    for (size_t i = 0; i < 4 && i < gameId.size(); i++) s += (char)std::tolower((unsigned char)gameId[i]);
    return s;
}

std::string LocalGames_FolderFor(const DiscHeader& disc)
{
    std::lock_guard lk(s_lock);
    // CamelCase of its words (letters and digits), as tools/new_game.py app_name
    std::string name, word;
    auto flush = [&] {
        if (word.empty()) return;
        bool upper = std::all_of(word.begin(), word.end(), [](char c) { return !std::islower((unsigned char)c); });
        if (upper && word.size() > 2)   // "MARIO" -> "Mario"
            for (size_t i = 1; i < word.size(); i++) word[i] = (char)std::tolower((unsigned char)word[i]);
        word[0] = (char)std::toupper((unsigned char)word[0]);
        name += word;
        word.clear();
    };
    for (char c : disc.title)
        if (std::isalnum((unsigned char)c) && (unsigned char)c < 0x80) word += c;
        else flush();
    flush();
    if (name.empty()) name = disc.gameId.substr(0, 4);
    if (name.size() > 40) name.resize(40);
    // (a small console's game: any other file is another game, so its whole ID tells them apart)
    const bool rom = Rom_IsId(disc.gameId);
    const std::string own = rom ? disc.gameId : disc.gameId.substr(0, 4);
    // a built-in game's folder (another region of a game with a recipe), or a folder that
    // holds another game (another region's disc of it, a game of the same name): this one
    // gets its own
    for (size_t i = 0; i < kGameCount; i++)
        if (kGames[i]->folder && name == kGames[i]->folder) return name + "_" + own;
    std::error_code ec;
    fs::path games = s_hubDir / "games";
    for (auto& e : fs::directory_iterator(games / name / "game", ec))
    {
        DiscHeader other;
        if (const std::string id = Release_InstalledId(e.path()); rom || Rom_IsId(id))
        {
            if (!id.empty() && id != disc.gameId) return name + "_" + own;
        }
        else if (LocalGames_ReadHeader(e.path(), other) && other.gameId.substr(0, 4) != own)
            return name + "_" + own;
    }
    return name;
}

size_t LocalGames_Count()
{
    std::lock_guard lk(s_lock);
    EnsureScanned();
    return s_games.size();
}

const GameInfo* LocalGames_Game(size_t i)
{
    std::lock_guard lk(s_lock);
    EnsureScanned();
    return i < s_games.size() ? &s_games[i].info : nullptr;
}

const GameRelease* LocalGames_Release(size_t i)
{
    std::lock_guard lk(s_lock);
    EnsureScanned();
    return i < s_games.size() ? &s_games[i].release : nullptr;
}

void LocalGames_Rescan()
{
    std::lock_guard lk(s_lock);
    Scan();
}

void LocalGames_SetHubDir(const fs::path& dir)
{
    std::lock_guard lk(s_lock);
    s_hubDir = dir;
    s_scanned = false;   // found there the next time they're asked for
}

fs::path LocalGames_RecipeDir(const GameInfo& game)
{
    std::lock_guard lk(s_lock);
    return s_hubDir / "games" / std::u8string((const char8_t*)game.folder) / "recipe";
}

std::string LocalGames_VariantId(const std::string& gameId, int revision)
{
    if (gameId.size() < 4 || revision < 0 || revision > 35) return {};
    return gameId.substr(0, 4) + "V" + (char)(revision < 10 ? '0' + revision : 'A' + revision - 10);
}

fs::path LocalGames_VariantDir(const GameRelease& base, int revision)
{
    std::lock_guard lk(s_lock);
    std::string id = LocalGames_VariantId(base.gameId, revision);
    if (s_hubDir.empty() || kGameCount < 2 || id.empty() || !base.gameInfo || !base.gameInfo->folder) return {};
    return s_hubDir / "games" / std::u8string((const char8_t*)(std::string(base.gameInfo->folder) + "Rev" +
                                                              std::to_string(revision)).c_str()) /
           "game" / id;
}

bool LocalGames_MarkVariant(const fs::path& data, const std::string& gameId, int revision)
{
    std::ofstream f(data / kReleaseMarker, std::ios::binary);
    f << LocalGames_VariantId(gameId, revision) << "\n"
      << "revision " << revision << " of " << gameId
      << ", another version of a disc RecompArch has a recipe for: played as an experimental game of its own "
         "(install/local_games.h)\n";
    return (bool)f;
}

const GameRelease* LocalGames_VariantBase(const GameInfo& game, int* revision)
{
    std::lock_guard lk(s_lock);
    EnsureScanned();
    for (const LocalGame& g : s_games)
        if (&g.info == &game)
        {
            if (revision) *revision = g.revision;
            return g.base;
        }
    return nullptr;
}
