// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The game's recompiled code as a library of its own: built on the player's PC from their
// own disc (tools/build_game_dll.py; the launcher runs it, game_build.h), so the program
// holds no game code. Region_Select loads it when a release of its game is picked.
#include "ppc_context.h"
#include "../game.h"

#include <filesystem>
#include <string>

#include <vector>

// Where the game's library is: <game folder>/game_code/<game id>.dll (.so on Linux, .dylib on macOS) for the
// plain game; built with code mods (in load order), <game id>-<profile>.dll, one library per
// set of code mods (mods/code_mods.h CodeMods_ProfileId), so a set built before is used again
// without a rebuild
std::filesystem::path GameDll_Path(const GameInfo& game, const std::vector<std::filesystem::path>& codeMods = {});
// The same by the set's profile (CodeMods_ProfileIdOf; "" for the plain game)
std::filesystem::path GameDll_PathFor(const GameInfo& game, const std::string& profile);
// Loads the library of the code mods that are on for this release (CodeMods_EnabledDirs),
// else the plain game's when that set isn't built (the Mods tab then offers to build it), and
// returns its releases' code tables (null-terminated); nullptr with a message if it is
// missing or unusable. A library stays loaded once loaded (another one: after a restart).
const PPCRegionCode* const* GameDll_Load(const GameInfo& game, const std::string& releaseId, std::string& error);
// Whether GameDll_Load refuses this library file on this PC without loading it: a library of
// the "fma3" variant (game_dll_stamp.h GameDll_FileVariant) on a processor without FMA3 (or
// with RECOMP_TEST_NO_FMA3 set). A build makes it again, plain. Reads the whole file on such a
// processor (blocking, a second or so for a big library), nothing on any other.
bool GameDll_RefusedHere(const std::filesystem::path& lib);
// The library in use (empty before one is loaded)
std::filesystem::path GameDll_LoadedPath();
// The game's builds for other sets of code mods (<game id>-<profile>.dll, not the one in use),
// and their size in bytes with their icons
std::vector<std::filesystem::path> GameDll_OtherBuilds(const GameInfo& game, uint64_t* bytes = nullptr);
// Removes those (and their icons); false with the reason if one couldn't be removed
bool GameDll_RemoveOtherBuilds(const GameInfo& game, std::string& error);
// Whether this game's loaded library was made from other build scripts, recipes or runtime
// headers than this program (tools/code_stamp.py): it still runs, and the launcher offers to
// build it again. False when it isn't loaded or this program was built without stamps.
bool GameDll_Outdated(const GameInfo& game);
// The parts a library of this game built from this program's sources has in its stamp (all
// of them: one whole stamp for a built-in game, the scripts' and the library's part for an
// experimental one); empty when the program doesn't know (tools/code_stamp.py)
std::vector<std::string> GameDll_ExpectedStamp(const GameInfo& game);
// Whether a library with this stamp was made from other sources than this program. lib: that
// library's file, for its note that newer sources make the same code (GameDll_StandsFor)
bool GameDll_StampOutdated(const GameInfo& game, const char* stamp, const std::filesystem::path& lib = {});
// <library>.verified (tools/build_game_code.py --check): the sources this program was built
// from make exactly the code this library was built from, so it stands for them and needs no
// building. Its first line is the library's stamp (built: checked against the library's own),
// the second the stamp it stands for, which must hold every part of want (GameDll_ExpectedStamp).
// A build that links a new library removes the note (tools/build_game_dll.py).
bool GameDll_StandsFor(const std::filesystem::path& lib, const std::string& built, const std::vector<std::string>& want);
// The note's first line (the stamp of the library it is about), or empty without a note
std::string GameDll_VerifiedFor(const std::filesystem::path& lib);
// The hub after a build: the libraries it loaded to look at the games are forgotten, so the
// next look loads the new build (its code stamp), not the one from before the build. Nothing
// may be running from them (the hub plays games in programs of their own).
void GameDll_ForgetLoaded();
// A piece of the game's code compiled while it plays (tools/hot_entry.py; cpu/hot_code.cpp):
// loaded and handed the program's functions and the current game library's variables. Its
// function, or null with why. code: for a piece compiled from code the game loaded its own way,
// the function's range and the hash of its bytes ({start, end, hash low, hash high}: hot_code.cpp
// checks them before each use); null for others.
PPCFunc GameDll_LoadPiece(const std::filesystem::path& path, std::string& error, const uint32_t** code = nullptr);
// The current game library's stamp (what it was made from), "" if none is loaded: the pieces
// compiled for one library are kept apart from another's
std::string GameDll_CurrentStamp();
// The call counters of the library in use (PPC_CALL_COUNTS of them), or nullptr when it
// wasn't built with tools/build_game_dll.py --call-counts (the TAS "calls" command)
uint32_t* GameDll_CallCounts();
// The game's own icon next to its library (game_code/<game>.ico or .png, ext ".ico"/".png",
// made from the disc when its code was built), for the game being played or a one-game
// program's game; empty when there is none
std::filesystem::path GameDll_IconPath(const char* ext);
