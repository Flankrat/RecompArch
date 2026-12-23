// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Experimental games: GameCube and Wii games without a recipe built into this exe, and every
// game of the small consoles (rom_games.h), which need no recipe: their builds find the code from
// the game file alone.
//
// The hub plays any GameCube or Wii disc the player installs. A disc whose release isn't
// built in (install/releases.h) is installed into a game folder of its own like the others,
// games/<folder>/game/<game ID>/, and found there each start: this file makes a GameInfo and
// a GameRelease for it from the disc's header, so the launcher lists it and Release_Find
// finds it. Building its code (the launcher's "Build", tools/build_game_code.py --new-game)
// first makes its recipe on the player's PC, games/<folder>/recipe/ (tools/new_game.py
// --local), then builds it like any game's. Nobody has checked such a recipe, so the game
// may not run or may crash: the launcher calls it experimental, and its crash reports carry
// the recipe so the player can send it to us ("Report this game").
//
// Another revision of a built-in game's disc (the same game ID, different code: install/
// verify.h DataStatus::OtherVersion) plays the same way, as a game of its own: a "variant".
// It is installed in games/<the game's folder>Rev<N>/game/<variant ID>/ (the installer puts
// it there; one installed in the game's own folder by an older version is moved there when
// the games are scanned), whose recomparch_release.txt names its variant ID: the game ID's
// first four characters, "V" and the revision (R8PEV1), so it is told apart from the
// supported release everywhere a release is looked up by its ID (Release_InstalledId). Its
// recipe is made on the player's PC like any experimental game's, and tools/new_game.py
// carries over what the supported release's recipe knows where the code is the same
// (tools/variant_recipe.py, from the recipe's code layout). The controls (motion profile,
// button names) and mod regions are the supported game's.
#include <cstddef>
#include <filesystem>
#include <string>

struct GameInfo;
struct GameRelease;

// What a disc's header says (sys/boot.bin of an installed game)
struct DiscHeader
{
    std::string gameId;    // RMCE01
    std::string console;   // "gc" or "wii"
    std::string title;     // the header's game name, UTF-8
};
// Reads an installed game's sys/boot.bin; false if there is none or it isn't a GameCube or
// Wii disc header
bool LocalGames_ReadHeader(const std::filesystem::path& data, DiscHeader& out);

// The recipe name an experimental game gets (tools/new_game.py --local uses the same): "x"
// and its game ID's first four characters, lower-case ("xrmce"); its code library is
// game_code/<name>.dll
std::string LocalGames_RecipeName(const std::string& gameId);
// The folder a new install of an experimental game goes in, games/<folder>/: its title in
// CamelCase ("MarioKartWii"); with the game ID's first four characters added when that
// folder already holds another game ("MarioKartWii_RMCP")
std::string LocalGames_FolderFor(const DiscHeader& disc);

// The experimental games installed in the hub, in folder order. Found the first time any of
// these (or Game_Count, Release_Count, Release_Find) is used; LocalGames_Rescan finds the
// ones installed since. Entries are never removed while the program runs, so pointers to
// them stay valid. All of them can be called from several threads.
size_t LocalGames_Count();
const GameInfo* LocalGames_Game(size_t i);
const GameRelease* LocalGames_Release(size_t i);
void LocalGames_Rescan();
// Where the hub's games/ folder is (the program sets it at start: Platform_UserDir). Without
// it there are no experimental games (the tools that share this code, a one-game program).
void LocalGames_SetHubDir(const std::filesystem::path& dir);
// Its recipe, made on this PC: games/<folder>/recipe/ (may not exist yet)
std::filesystem::path LocalGames_RecipeDir(const GameInfo& game);

// ---------------------------------------------------------------- other revisions
// The variant ID of revision `revision` of a disc: the game ID's first four characters, "V"
// and the revision (0-9, then A-Z): R8PE01 revision 1 -> R8PEV1
std::string LocalGames_VariantId(const std::string& gameId, int revision);
// Where another revision of a built-in release's disc is installed in the hub:
// games/<the game's folder>Rev<N>/game/<variant ID>/; empty without a hub (a one-game
// program can't play another revision)
std::filesystem::path LocalGames_VariantDir(const GameRelease& base, int revision);
// Marks an install (or the installer's unfinished one) as that variant: writes its
// recomparch_release.txt
bool LocalGames_MarkVariant(const std::filesystem::path& data, const std::string& gameId, int revision);
// The supported release an experimental game is another revision of, and which revision;
// null for any other game
const GameRelease* LocalGames_VariantBase(const GameInfo& game, int* revision = nullptr);
