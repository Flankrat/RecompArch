// SPDX-License-Identifier: GPL-3.0-or-later
// "Find this game's licence": the shared step for consoles whose games carry a licence file of their own besides the
// console-wide key file (owner, Dec 23 2026: the Vita now; PS3 and PSP downloads use the same step). PLAYER-KEYS.md,
// vita's five points of Dec 22 03:42:
//   1. The player picks ONE thing (a game's folder or a file). The licence is looked for inside it, then beside it
//      (the folder it lies in, and a "license" folder next to that folder, as a console keeps them).
//   2. A file is this game's licence only when the content ID it holds is the game's: never by its name.
//   3. Only when none is found is the player asked, once, with the game's name and the kind of file.
//   4. A licence that belongs to another game, or that doesn't open it (one tied to a console, for instance), gets
//      "This copy can't be opened here." and no reason.
//   5. It is used at install only and then dropped: never copied, kept, logged or put into a report.
// The console's module says what its licences look like (GameLicenceKind) and decides whether one opens the game.
#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

struct GameLicenceKind
{
    const char* console;   // "Vita": "This Vita game needs its licence file."
    const char* file;      // how the question names the file: "licence file (.rif)"
    size_t size_min, size_max;   // sizes a licence of this kind can have (other files aren't opened)
    // The content ID a licence file holds; "" when the bytes aren't a licence of this kind
    std::string (*content_id)(const std::vector<uint8_t>& file);
};

enum class LicenceFind
{
    Found,      // out holds this game's licence (wipe it with GameLicence_Wipe after use)
    NotFound,   // ask the player (GameLicence_Question), once
    OtherGame,  // the file the player chose is another game's licence (or none at all): "This copy can't be opened here."
};
// What the search may look at: a game folder holds a few thousand files; links are never followed
struct LicenceSearchLimits
{
    int depth_inside = 6;     // folders below the one picked
    int depth_beside = 4;     // below the folder it lies in, and below a "license" folder next to that one
    int files = 20000;        // entries looked at in all (files, folders and links each count one)
};
// picked: what the player chose (a game's folder, or a file such as a package; for a file only "beside" is searched).
// where (may be nullptr): the licence's path, for the installer's own use only (never shown or logged).
LicenceFind GameLicence_Find(const GameLicenceKind& kind, const std::filesystem::path& picked, const std::string& content_id,
                             std::vector<uint8_t>& out, std::filesystem::path* where = nullptr, const LicenceSearchLimits& limits = {});
// A file the player chose when asked: Found only if it is this game's licence
LicenceFind GameLicence_Check(const GameLicenceKind& kind, const std::filesystem::path& file, const std::string& content_id,
                              std::vector<uint8_t>& out);
// The question: "This Vita game (Name) needs its licence file (.rif). Choose it; it is used once, to install the game."
std::string GameLicence_Question(const GameLicenceKind& kind, const std::string& game);
// The one sentence for a licence that is another game's or doesn't open this one (no reason, nothing that hints at a way round)
inline constexpr const char* kGameLicenceRefused = "This copy can't be opened here.";
// Overwrites the licence's bytes, then empties it
void GameLicence_Wipe(std::vector<uint8_t>& licence);
