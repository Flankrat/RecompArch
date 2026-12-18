// The releases of Super Smash Bros. Brawl (included in namespace game_brawl by the CMake-generated
// game_registry.cpp; TitleId, Info and the types come from there and releases.h). The order is
// the column order of game_addrs.inc: the reference release first. Made by tools/new_game.py.

// every installed file of each release (tools/gen_file_manifest.py)
namespace
{
constexpr KnownFile kFilesRSBE01[] = {
#include "files_rsbe01.inc"
};
}   // namespace

//  game ID, name, title ID, then the system settings of a console of that region
//  (area, model, code, video, game, country; a GameCube game doesn't read them), the file
//  manifest and the game
const GameRelease Releases[] = {
    { "RSBE01", "USA", TitleId("RSBE"), "USA", "RVL-001(USA)", "LU", "NTSC", "US", 0x31,
      kFilesRSBE01, std::size(kFilesRSBE01), &Info },
    // Project+ is the USA disc with Project+'s SD card files added (tools/mod_release.py).
    // The release is recognised by its folder (recomparch_release.txt); the disc is the USA one
    { "RSBEPP", "Project+", TitleId("RSBE"), "USA", "RVL-001(USA)", "LU", "NTSC", "US", 0x31,
      kFilesRSBE01, std::size(kFilesRSBE01), &Info },
};
