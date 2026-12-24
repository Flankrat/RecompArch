// SPDX-License-Identifier: GPL-3.0-or-later
// The table of consoles (consoles.h).
#include "consoles.h"
#include "app_info.h"
#include "install/library_consoles.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <vector>

namespace
{
struct Row
{
    bool built;   // this program has the console
    ConsoleInfo info;
    // true while the console can't play a game's disc yet: left out like the hub leaves it out
    // (install/rom_games.h RomConsole_At, the same switch RECOMP_UNFINISHED_CONSOLES=1 shows it)
    bool unfinished = false;
};
const Row kRows[] = {
    { AppInfo::kHasGameCube,
      { "gc", "GameCube", "", { 0.55f, 0.45f, 0.85f }, false, PlayerKey::Wii, "wii", "ISO, RVZ, WIA, CISO, GCZ" } },
    { AppInfo::kHasWii,
      { "wii", "Wii", "", { 0.45f, 0.75f, 0.95f }, true, PlayerKey::Wii, "wii", "ISO, WBFS, RVZ, WIA, CISO, GCZ" } },
    { AppInfo::kHasXbox360,
      { "x360", "Xbox 360", "x360", { 0.50f, 0.85f, 0.35f }, true, PlayerKey::Xbox360, "",
        "ISO, or the folder of an extracted disc (its default.xex)" } },
    { AppInfo::kHasXbox,
      { "xbox", "Xbox", "xbox", { 0.30f, 0.65f, 0.30f }, false, PlayerKey::Xbox360, "",
        "ISO, or the folder of an extracted disc (its default.xbe)" } },
    // (one family plays both; install/rom_games.cpp has the same names and colours, and how their files are told apart)
    { AppInfo::kHasGameBoy,
      { "gb", "Game Boy", "gb", { 0.62f, 0.70f, 0.30f }, false, PlayerKey::Wii, "", "GB, GBC" } },
    { AppInfo::kHasGameBoy,
      { "gbc", "Game Boy Color", "gb", { 0.80f, 0.45f, 0.75f }, false, PlayerKey::Wii, "", "GB, GBC" } },
    // (install/rom_games.cpp has the same name and colour; no key, and mGBA answers the BIOS's calls itself)
    { AppInfo::kHasGba,
      { "gba", "Game Boy Advance", "advance", { 0.42f, 0.36f, 0.72f }, false, PlayerKey::Wii, "", "GBA",
        "None needed: RecompArch brings its own" } },
    // (install/rom_games.cpp has the same name and colour; no key)
    { AppInfo::kHasNes,
      { "nes", "NES", "nes", { 0.75f, 0.25f, 0.25f }, false, PlayerKey::Wii, "", "NES" } },
    // (install/rom_games.cpp has the same name and colour; no key)
    { AppInfo::kHasSnes,
      { "snes", "SNES", "snes", { 0.55f, 0.45f, 0.75f }, false, PlayerKey::Wii, "", "SFC, SMC",
        "None needed: RecompArch brings its own" } },
    // (install/rom_games.cpp has the same name and colour; no key, and art.gametdb.com has no Genesis covers)
    { AppInfo::kHasGenesis,
      { "md", "Genesis", "md", { 0.35f, 0.45f, 0.80f }, false, PlayerKey::Wii, "", "MD, GEN, BIN" } },
    // (install/rom_games.cpp has the same name and colour; no key)
    { AppInfo::kHasVirtualBoy,
      { "vb", "Virtual Boy", "vb", { 0.80f, 0.15f, 0.15f }, false, PlayerKey::Wii, "", "VB",
        "None: the console itself has none" } },
    // (install/rom_games.cpp has the same name and colour; no key, and programs only: discs can't be installed yet)
    { AppInfo::kHasPlayStation,
      { "ps1", "PlayStation", "ps1", { 0.45f, 0.55f, 0.75f }, false, PlayerKey::Wii, "", "PSEXE, PS-EXE",
        "None needed: RecompArch has its own version of the console's system" } },
    // (unfinished like the PlayStation above: its page, with the PS3 key file's row, shows with RECOMP_UNFINISHED_CONSOLES=1
    // until it plays a game's disc; no family settings yet, no GameTDB covers)
    { AppInfo::kHasPlayStation3,
      { "ps3", "PlayStation 3", "", { 0.40f, 0.45f, 0.85f }, true, PlayerKey::Ps3, "",
        "the folder of a disc or a game (PS3_GAME, USRDIR\\EBOOT.BIN), or a disc image" }, true },
    // (install/rom_games.cpp has the same name and colour. melonDS starts games without the console's BIOS and firmware:
    // its own free BIOS and firmware settings made at each start, runtime/nds. No covers: the IDs here aren't GameTDB's)
    { AppInfo::kHasNds,
      { "nds", "Nintendo DS", "nds", { 0.80f, 0.80f, 0.85f }, false, PlayerKey::Wii, "", "NDS",
        "None needed: RecompArch brings its own" } },
    // (unfinished: hidden until it plays a game, as in the hub. Its key file is the Vita key file; each game's own
    // licence is found by the installer, install/vita_plain.h, and is not a key-file row)
    { AppInfo::kHasVita,
      { "vita", "PS Vita", "vita", { 0.30f, 0.50f, 0.85f }, true, PlayerKey::Vita, "", "VPK, or a game's folder" }, true },
    // (unfinished: hidden until it plays a game, as in the hub. Its key file is the 3DS key file, which the key screens list;
    // install/n3ds_plain.h stores an encrypted game as a plain .cxi; a decrypted game file needs none)
    { AppInfo::kHasN3ds,
      { "n3ds", "Nintendo 3DS", "", { 0.85f, 0.25f, 0.30f }, true, PlayerKey::N3ds, "3ds", "3DS, CCI, CXI, CIA, 3DSX" }, true },
    // (unfinished: hidden until it plays a game, as in the hub. install/wiiu_plain.h stores an encrypted game decrypted; a
    // disc's own key is found beside the image or asked for once, and is not a key-file row)
    { AppInfo::kHasWiiU,
      { "wiiu", "Wii U", "wiiu", { 0.25f, 0.65f, 0.85f }, true, PlayerKey::WiiU, "", "WUD, WUX, or a game's folder" }, true },
};

// Whether unfinished consoles are shown too (read each time, as RomConsole_At does, so a test can try both ways)
bool ShowUnfinished()
{
    const char* v = std::getenv("RECOMP_UNFINISHED_CONSOLES");
    return v && v[0] == '1';
}

// Whether a row above gives way to that console's library: the row is a hidden one, made for its key file, and the hub shows the library.
// Its page then says what the library needs and takes, and the row must hide neither that nor the console
bool GivesWay(const Row& row)
{
    const LibraryConsole* c = row.unfinished ? LibraryConsole_Find(row.info.id) : nullptr;
    return c && !c->rom.unfinished;
}

// The consoles whose family is a library beside the program (install/library_consoles.h). One that has a row above keeps that,
// unless the row gives way.
struct LibraryRow { ConsoleInfo info; bool unfinished; };
std::vector<LibraryRow> LibraryRows()
{
    std::vector<LibraryRow> v;
    for (size_t i = 0; const LibraryConsole* c = LibraryConsole_At(i); i++)
    {
        const RomConsole& r = c->rom;
        if (std::any_of(std::begin(kRows), std::end(kRows), [&](const Row& row) { return row.built && !GivesWay(row) && !std::strcmp(row.info.id, r.console); })) continue;
        v.push_back({ { r.console, r.name, c->settingCount ? r.family : "", { r.color[0], r.color[1], r.color[2] }, c->needsKey, c->key, c->covers, c->files,
                        *c->noSystemFiles ? c->noSystemFiles : nullptr }, r.unfinished });
    }
    return v;
}

// The rows this program has, sorted by name; with unfinished ones or without
std::vector<const ConsoleInfo*> Made(bool unfinished)
{
    std::vector<const ConsoleInfo*> v;
    for (const Row& r : kRows)
        if (r.built && !GivesWay(r) && (unfinished || !r.unfinished)) v.push_back(&r.info);
    static const std::vector<LibraryRow> library = LibraryRows();
    for (const LibraryRow& r : library)
        if (unfinished || !r.unfinished) v.push_back(&r.info);
    std::sort(v.begin(), v.end(), [](const ConsoleInfo* a, const ConsoleInfo* b) { return std::strcmp(a->name, b->name) < 0; });
    return v;
}

const std::vector<const ConsoleInfo*>& Built()
{
    static const std::vector<const ConsoleInfo*> shown = Made(false), all = Made(true);
    return ShowUnfinished() ? all : shown;
}
}   // namespace

size_t Consoles_Count() { return Built().size(); }
const ConsoleInfo& Consoles_At(size_t i) { return *Built()[i]; }

const ConsoleInfo* Console_Find(const std::string& id)
{
    for (const ConsoleInfo* c : Built())
        if (id == c->id) return c;
    return nullptr;
}

const ConsoleInfo* Console_ByName(const std::string& name)
{
    for (const ConsoleInfo* c : Built())
        if (name == c->name) return c;
    return nullptr;
}

std::string Console_Name(const char* id)
{
    if (!id) return {};
    const ConsoleInfo* c = Console_Find(id);
    return c ? c->name : id;
}
