// The releases of Sonic and the Black Knight (included in namespace game_blackknight by the
// CMake-generated game_registry.cpp; TitleId, Info and the types come from there and
// releases.h). The order is the column order of game_addrs.inc: the reference release first.

// every installed file of each release (tools/gen_file_manifest.py)
namespace
{
constexpr KnownFile kFilesRENE8P[] = {
#include "files_rene8p.inc"
};
constexpr KnownFile kFilesRENP8P[] = {
#include "files_renp8p.inc"
};
constexpr KnownFile kFilesRENJ8P[] = {
#include "files_renj8p.inc"
};
}   // namespace

//  game ID, name, title ID, then console region settings for the release's own market
//  (area, model, code, video, game, country), the file manifest and the game
const GameRelease Releases[] = {
    { "RENE8P", "USA", TitleId("RENE"), "USA", "RVL-001(USA)", "LU", "NTSC", "US", 0x31,
      kFilesRENE8P, std::size(kFilesRENE8P), &Info },
    { "RENP8P", "Europe", TitleId("RENP"), "EUR", "RVL-001(EUR)", "LEH", "PAL", "EU", 0x6E,
      kFilesRENP8P, std::size(kFilesRENP8P), &Info },
    { "RENJ8P", "Japan", TitleId("RENJ"), "JPN", "RVL-001(JPN)", "LJ", "NTSC", "JP", 0x01,
      kFilesRENJ8P, std::size(kFilesRENJ8P), &Info },
};
