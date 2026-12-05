// The releases of Super Paper Mario (included in namespace game_superpapermario by the
// CMake-generated game_registry.cpp; TitleId, Info and the types come from there and
// releases.h). The order is the column order of game_addrs.inc: the reference release first.
// USA only for now: revision 0 of R8PE01. The file manifest (files_r8pe01.inc,
// tools/gen_file_manifest.py, from a revision 0 install) tells another revision of the disc
// apart (verify.cpp: DataStatus::OtherVersion): its relF.bin is laid out differently, so this
// recipe's addresses don't fit it.

// every installed file of the release (tools/gen_file_manifest.py)
namespace
{
constexpr KnownFile kFilesR8PE01[] = {
#include "files_r8pe01.inc"
};
}   // namespace

//  game ID, name, title ID, then the system settings of a console of that region
//  (area, model, code, video, game, country), the file manifest and the game
const GameRelease Releases[] = {
    { "R8PE01", "USA", TitleId("R8PE"), "USA", "RVL-001(USA)", "LU", "NTSC", "US", 0x31,
      kFilesR8PE01, std::size(kFilesR8PE01), &Info },
};
