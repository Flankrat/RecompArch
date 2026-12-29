// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_rom_test: the small consoles' game files in the hub (runtime/install/rom_games.h), with
// made-up files in a temporary hub folder: telling games from other files, names and regions,
// installing, finding the installed games again, folders of their own, and the check of an install.
#include "game.h"
#include "install/install.h"
#include "install/locked_games.h"
#include "install/player_key.h"
#include "install/library_consoles.h"
#include "install/game_file.h"
#include "install/local_games.h"
#include "install/player_key.h"
#include "install/releases.h"
#include "install/rom_games.h"
#include "install/rom_sets.h"
#include "install/unsupported_consoles.h"
#include "install/verify.h"
#include "../test_harness/run_folder.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static int s_checks = 0, s_failed = 0;
#define CHECK(x) (s_checks++, (x) ? 0 : (s_failed++, printf("line %d: %s\n", __LINE__, #x)))

// A file with a valid Game Boy header; seed: what tells it from another
static std::vector<uint8_t> GameFile(const char* name, bool color, uint8_t seed)
{
    std::vector<uint8_t> rom(0x8000);
    rom[0x200] = seed;
    std::memcpy(&rom[0x134], name, std::strlen(name));
    if (color) rom[0x143] = 0x80;
    uint8_t sum = 0;
    for (int i = 0x134; i <= 0x14C; i++) sum = (uint8_t)(sum - rom[i] - 1);
    rom[0x14D] = sum;
    return rom;
}

// A Genesis cartridge's header, with nothing behind it; type: "GM" for a game
static std::vector<uint8_t> GenesisFile(const char* name, const char* type)
{
    std::vector<uint8_t> rom(0x8000);
    rom[1] = 0xFF, rom[6] = 0x02;   // (the stack, the start)
    std::memset(&rom[0x100], ' ', 0xF0);
    std::memcpy(&rom[0x100], "SEGA MEGA DRIVE", 15);
    std::memcpy(&rom[0x120], name, std::strlen(name));
    std::memcpy(&rom[0x150], name, std::strlen(name));
    std::memcpy(&rom[0x180], type, std::strlen(type));
    return rom;
}

// A PlayStation program ("PS-X EXE"): a header of 2 KB that promises `promised` bytes, and `bytes` of them
static std::vector<uint8_t> Program(uint32_t promised, uint32_t bytes, uint8_t seed)
{
    std::vector<uint8_t> file(0x800 + bytes);
    std::memcpy(file.data(), "PS-X EXE", 8);
    for (int i = 0; i < 4; i++) file[0x1C + i] = (uint8_t)(promised >> 8 * i);
    if (bytes) file[0x800] = seed;
    return file;
}

// A Nintendo DS header's CRC-16, written at 0x15E (over 0x000-0x15D; the reflected polynomial 0xA001 from 0xFFFF)
static void NdsCrc(std::vector<uint8_t>& rom)
{
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < 0x15E; i++)
    {
        crc ^= rom[i];
        for (int b = 0; b < 8; b++) crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0xA001) : (uint16_t)(crc >> 1);
    }
    rom[0x15E] = (uint8_t)crc, rom[0x15F] = (uint8_t)(crc >> 8);
}

// A Nintendo DS file: a header with its CRC-16, the ARM9's program at 0x4000 and the ARM7's behind it (offset
// 0x20/0x30, size 0x2C/0x3C), `bytes` long in all; seed: what tells it from another
static std::vector<uint8_t> NdsFile(const char* title, size_t bytes, uint8_t seed)
{
    std::vector<uint8_t> rom(bytes);
    std::memcpy(rom.data(), title, std::strlen(title));
    const auto put32 = [&](size_t at, uint32_t v) { for (int i = 0; i < 4; i++) rom[at + i] = (uint8_t)(v >> 8 * i); };
    put32(0x20, 0x4000), put32(0x2C, 0x1000), put32(0x30, 0x5000), put32(0x3C, 0x1000);
    put32(0x24, 0x02000000), put32(0x28, 0x02000000), put32(0x34, 0x02380000), put32(0x38, 0x02380000);   // (where they start and lie)
    std::memcpy(&rom[0x0C], "ZTST", 4);   // (a cartridge's kind of code: homebrew has "####")
    rom[0x200] = seed;
    NdsCrc(rom);
    return rom;
}

static fs::path Put(const fs::path& file, const std::vector<uint8_t>& data)
{
    std::ofstream(file, std::ios::binary).write((const char*)data.data(), (std::streamsize)data.size());
    return file;
}

// Whether the hub shows a console
static bool Shown(const char* console)
{
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
        if (!std::strcmp(c->console, console)) return true;
    return false;
}
static bool PlayStationShown() { return Shown("ps1"); }
static void ShowUnfinished(bool on)
{
#ifdef _WIN32
    _putenv_s("RECOMP_UNFINISHED_CONSOLES", on ? "1" : "");
#else
    if (on) setenv("RECOMP_UNFINISHED_CONSOLES", "1", 1);
    else unsetenv("RECOMP_UNFINISHED_CONSOLES");
#endif
}

static std::vector<std::string> Words(const char* text)
{
    std::istringstream in(text);
    std::vector<std::string> out;
    for (std::string w; in >> w;) out.push_back(w);
    return out;
}

// The endings of the consoles in the program, then those of the consoles whose family is a library (install/library_consoles.h)
static std::vector<std::string> WithLibraries(std::vector<std::string> endings, bool unfinished)
{
    bool discs = false;   // (one that takes discs brings the images' endings, behind all others)
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++) discs = discs || c->disc;   // (takes that one too: one in the program)
    for (size_t i = 0; const LibraryConsole* c = LibraryConsole_At(i); i++) discs = discs || (c->rom.disc && (unfinished || !c->rom.unfinished));
    for (size_t i = 0; const LibraryConsole* c = LibraryConsole_At(i); i++)
        for (const std::string& e : Words(c->rom.extensions))
            if ((unfinished || !c->rom.unfinished) && std::find(endings.begin(), endings.end(), e.substr(1)) == endings.end()) endings.push_back(e.substr(1));
    for (const char* e : { "cue", "gdi", "cdi", "chd", "cso", "zso", "iso", "bin", "img" })
        if (discs && std::find(endings.begin(), endings.end(), e) == endings.end()) endings.push_back(e);
    return endings;
}

// What holds for every console, whichever this program has: ids, cores and prefixes of its own, and no file that two consoles
// both take (with an ending that two of them have, each must look at the file's first bytes)
static void EveryConsole()
{
    std::vector<const RomConsole*> all;
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++) all.push_back(c);
    for (const RomConsole* a : all)
        for (const RomConsole* b : all)
        {
            if (a == b) continue;
            CHECK(std::strcmp(a->console, b->console) && std::strcmp(a->name, b->name) && std::strcmp(a->idPrefix, b->idPrefix));
            for (const std::string& e : Words(a->extensions))
                for (const std::string& f : Words(b->extensions))
                    if (e == f && (*a->library || *b->library) && !(a->starts && b->starts)) printf("  %s and %s both take %s\n", a->name, b->name, e.c_str()), CHECK(false);
        }
    const uint8_t nothing[kRomStart] = {};
    for (size_t i = 0; const LibraryConsole* c = LibraryConsole_At(i); i++)
    {
        std::string title;
        CHECK(!c->rom.recognise(nothing, 0, title) && !c->rom.recognise(nothing, 4, title) && !c->rom.recognise(nothing, sizeof(nothing), title));
        if (c->rom.starts) CHECK(!c->rom.starts(nothing, 0) && !c->rom.starts(nothing, 4) && !c->rom.starts(nothing, sizeof(nothing)));
    }
}

void DiscsAndFolders(const fs::path& hub, int& checks, int& failed);   // sets.cpp
void FolderGamesTest(const fs::path& hub, int& checks, int& failed);   // folders.cpp

int main()
{
    const fs::path hub = NewRunFolder("recomparch_rom_test");
    std::error_code ec;
    // ---- an unfinished console stays out of the hub: not listed, its files not taken; the switch shows it (for the rest)
#ifdef _WIN32
    _putenv_s("RECOMP_UNFINISHED_CONSOLES", "");
#else
    unsetenv("RECOMP_UNFINISHED_CONSOLES");
#endif
    CHECK(Shown("vb"));
#ifndef __APPLE__   // (the consoles with a library of their own aren't built for a Mac: cmake/library_consoles.cmake)
    CHECK(Shown("saturn") && Shown("ps2"));
#endif
    // (every console that players can use, one by one: a row hidden by mistake is noticed here. One that this program was built
    // without isn't looked for, and a new console's name comes in here when it is shown)
    for (const char* c : { "saturn", "ps2", "ps3", "psp", "vita", "wiiu", "n3ds", "dc", "pce", "ws" })
        if (LibraryConsole_Find(c) && !Shown(c)) printf("  %s is hidden\n", c), CHECK(false);
    CHECK(PlayStationShown() && Rom_IsFile("Star Catcher (World).psexe") && Rom_IsFile("Sky Quest.gb"));
    CHECK(Shown("snes") && Rom_IsFile("Own Game (World).sfc") && Rom_IsFile("Own Game (World).SMC"));
    CHECK(Shown("nes") && Rom_IsFile("Own Game (World).nes"));
    CHECK(Shown("gba") && Rom_IsFile("Own Game (World).gba"));
    CHECK(Rom_Endings() == WithLibraries({ "gb", "gbc", "gba", "nes", "sfc", "smc", "md", "gen", "bin", "vb", "psexe", "ps-exe", "nds" }, false));   // (what the file dialogs offer)
    // (the settings page says what the PC controller's buttons are on it: a whole sentence behind "The PC controller: ")
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
    {
        const std::string b = c->buttons;
        if (b.size() < 40 || b.back() != '.' || (b[0] >= 'A' && b[0] <= 'Z')) printf("  %s: buttons\n", c->name), CHECK(false);
    }
    CHECK(Shown("nds") && Rom_IsFile("Star Catcher (World).nds"));
    // (only a DS game plays without its code being built, unless the player's settings say otherwise)
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++) CHECK(std::string(c->compiledSetting) == (!std::strcmp(c->console, "nds") ? "nds.compiled" : ""));
#ifdef _WIN32
    _putenv_s("RECOMP_UNFINISHED_CONSOLES", "1");
#else
    setenv("RECOMP_UNFINISHED_CONSOLES", "1", 1);
#endif
    CHECK(PlayStationShown() && Rom_IsFile("Star Catcher (World).psexe") && Rom_IsFile("Star Catcher (World).nds"));
    CHECK(Shown("snes") && Rom_IsFile("Own Game (World).sfc") && Rom_IsFile("Own Game (World).SMC"));
    CHECK(Shown("nes") && Rom_IsFile("Own Game (World).nes"));
    CHECK(Rom_Endings() == WithLibraries({ "gb", "gbc", "gba", "nes", "sfc", "smc", "md", "gen", "bin", "vb", "psexe", "ps-exe", "nds" }, true));
    EveryConsole();
    fs::remove_all(hub, ec);
    fs::create_directories(hub / "files", ec);
    LocalGames_SetHubDir(hub);

    // ---- telling them apart
    const fs::path plain = Put(hub / "files" / "Sky Quest, The - Part 2 (USA, Europe) (Rev 1).gb", GameFile("SKYQUEST", false, 1));
    const fs::path color = Put(hub / "files" / "sky_quest.GBC", GameFile("SKYQUEST", true, 2));
    const fs::path nameless = Put(hub / "files" / "(Japan).gb", GameFile("INSIDE", false, 3));
    std::vector<uint8_t> broken = GameFile("BROKEN", false, 4);
    broken[0x14D] ^= 1;
    const fs::path bad = Put(hub / "files" / "Broken.gb", broken);
    const fs::path tiny = Put(hub / "files" / "Tiny.gb", std::vector<uint8_t>(100));
    const fs::path other = Put(hub / "files" / "Sky Quest.iso", GameFile("SKYQUEST", false, 1));

    RomInfo rom;
    std::string error;
    CHECK(Rom_IsFile(plain) && Rom_IsFile(color) && !Rom_IsFile(other));
    CHECK(Rom_Read(plain, rom, error));
    CHECK(rom.title == "The Sky Quest - Part 2" && rom.region == "USA, Europe");
    CHECK(rom.console && !std::strcmp(rom.console->console, "gb"));
    const std::string id = rom.id;
    CHECK(id.size() == 10 && id.compare(0, 2, "GB") == 0 && Rom_IsId(id));
    CHECK(Rom_Read(color, rom, error));
    CHECK(rom.title == "sky quest" && rom.region.empty() && !std::strcmp(rom.console->console, "gbc"));
    CHECK(rom.id.size() == 11 && RomConsole_OfId(rom.id) == rom.console && RomConsole_OfId(id) != rom.console);
    CHECK(Rom_Read(nameless, rom, error) && rom.title == "INSIDE" && rom.region == "Japan");
#ifndef _WIN32
    // (a file's name may hold a line break here: it doesn't become a line of the installed game's marker)
    {
        const fs::path broken = Put(hub / "files" / "Two\nLines (USA,\nmain x).gb", GameFile("INSIDE", false, 3));
        CHECK(Rom_Read(broken, rom, error) && rom.title == "Two Lines" && rom.region == "USA, main x");
        const std::string marker = Rom_MarkerText(rom);
        CHECK(std::count(marker.begin(), marker.end(), '\n') == 4);
        fs::remove(broken, ec);
    }
#endif
    CHECK(!Rom_Read(bad, rom, error) && !error.empty());
    CHECK(!Rom_Read(tiny, rom, error));
    CHECK(!Rom_IsId("GBAE01") && !Rom_IsId("GB1234567") && !Rom_IsId("GB1234567g") && !Rom_IsId(""));
    CHECK(Install_GameId(plain) == id && Install_GameTitle(plain) == "The Sky Quest - Part 2");
    CHECK(Install_GameId(bad).empty() && !Install_OpenError(bad).empty() && Install_OpenError(plain).empty());

    // ---- the Game Boy Advance: the fixed byte and the checksum; an empty picture area is no fault
    std::vector<uint8_t> gba(0x400);
    std::memcpy(&gba[0xA0], "OWN GAME", 8);
    gba[0xB2] = 0x96;
    for (int i = 0xA0; i < 0xBD; i++) gba[0xBD] = (uint8_t)(gba[0xBD] - gba[i]);
    gba[0xBD] = (uint8_t)(gba[0xBD] - 0x19);
    CHECK(Rom_IsFile(Put(hub / "files" / "Own Advance Game (World).gba", gba)));
    CHECK(Rom_Read(hub / "files" / "Own Advance Game (World).gba", rom, error) && rom.title == "Own Advance Game" && !std::strcmp(rom.console->console, "gba"));
    CHECK(rom.id.size() == 11 && rom.id.compare(0, 3, "GBA") == 0 && Rom_IsId(rom.id) && !std::strcmp(rom.console->family, "advance"));
    CHECK(!rom.console->unfinished && rom.console->pads == 1);
    gba[0xA3] ^= 1;
    CHECK(!Rom_Read(Put(hub / "files" / "changed.gba", gba), rom, error) && error.find("Game Boy Advance game") != std::string::npos);
    gba[0xA3] ^= 1, gba[0xB2]++, gba[0xBD]--;   // (the checksum is right, the fixed byte isn't)
    CHECK(!Rom_Read(Put(hub / "files" / "fixed.gba", gba), rom, error) && error.find("Game Boy Advance game") != std::string::npos);
    gba.resize(0xBF);
    CHECK(!Rom_Read(Put(hub / "files" / "cut.gba", gba), rom, error));

    // ---- the NES: a file with its mark, as long as its header says
    std::vector<uint8_t> nes(16 + 0x8000, 1);
    std::memcpy(&nes[0], "NES\x1A\x02\0\0\0\0\0\0\0\0\0\0", 16);
    CHECK(Rom_IsFile(Put(hub / "files" / "Own Game (World).nes", nes)));
    CHECK(Rom_Read(hub / "files" / "Own Game (World).nes", rom, error) && rom.title == "Own Game" && !std::strcmp(rom.console->console, "nes"));
    CHECK(rom.id.size() == 11 && rom.id.compare(0, 3, "NES") == 0 && Rom_IsId(rom.id));
    nes.resize(0x8000);
    CHECK(!Rom_Read(Put(hub / "files" / "cut.nes", nes), rom, error) && error.find("NES game") != std::string::npos);

    // ---- the SNES: no mark, only a header at one of three places; with and without a copier's 512 bytes in front
    std::vector<uint8_t> snes(0x8000, 0xDB);
    snes[0] = 0x78;                                      // the program's first instruction, SEI
    std::memcpy(&snes[0x7FC0], "OWN SNES GAME        \x20\x00\x05\x00\x01\x00\x00\xFF\xFF\x00\x00", 32);
    snes[0x7FFC] = 0x00, snes[0x7FFD] = 0x80;            // it starts at 8000
    CHECK(Rom_Read(Put(hub / "files" / "Own Game (World).sfc", snes), rom, error) && rom.title == "Own Game" && !std::strcmp(rom.console->console, "snes"));
    CHECK(rom.id.size() == 12 && rom.id.compare(0, 4, "SNES") == 0 && Rom_IsId(rom.id) && !std::strcmp(RomConsole_OfId(rom.id)->console, "snes"));
    std::vector<uint8_t> copied(512, 0);
    copied.insert(copied.end(), snes.begin(), snes.end());
    CHECK(Rom_Read(Put(hub / "files" / "copied.smc", copied), rom, error) && !std::strcmp(rom.console->console, "snes"));
    snes[0x7FD6] = 0x03;                                 // a chip nobody knows here (a DSP)
    CHECK(!Rom_Read(Put(hub / "files" / "chip.sfc", snes), rom, error) && error == "This SNES game's cartridge has an extra chip that RecompArch doesn't know yet.");
    CHECK(Rom_Instead(hub / "files" / "chip.sfc") == error && Install_OpenError(hub / "files" / "chip.sfc") == error);   // (the list of found games says the same)
    snes[0x7FD5] = 0x23, snes[0x7FD6] = 0x35;            // a chip that is known (an SA-1), but without memory
    CHECK(!Rom_Read(Put(hub / "files" / "chip2.sfc", snes), rom, error) && error == "RecompArch knows the extra chip in this SNES game's cartridge, but not a cartridge "
                                                                                     "like this one: the game's size or the chip's memory is unusual.");
    snes[0x7FD8] = 3;                                    // the same with 8 KB
    CHECK(Rom_Read(Put(hub / "files" / "chip3.sfc", snes), rom, error) && !std::strcmp(rom.console->console, "snes") && Rom_Instead(hub / "files" / "chip3.sfc").empty());
    CHECK(!Rom_Read(Put(hub / "files" / "none.sfc", std::vector<uint8_t>(0x8000, 7)), rom, error) && error.find("SNES game") != std::string::npos);
    CHECK(!Rom_Read(Put(hub / "files" / "empty.sfc", {}), rom, error));

    // ---- the Virtual Boy: a power of two in size, with a jump where the processor starts; Visual Basic's files are none
    std::vector<uint8_t> cart(0x10000, 0xFF);
    std::memcpy(&cart[0x10000 - 544], "OWN VB GAME         ", 20);
    std::memcpy(&cart[0x10000 - 16], "\x40\xBD\x00\x07\x0A\x18", 6);   // MOVHI 0700h to r10, JMP [r10]
    CHECK(Rom_IsFile(Put(hub / "files" / "Own Game (World).vb", cart)) && Rom_Read(hub / "files" / "Own Game (World).vb", rom, error));
    CHECK(rom.title == "Own Game" && !std::strcmp(rom.console->console, "vb") && !std::strcmp(rom.console->core, "core_vb"));
    CHECK(rom.id.size() == 10 && rom.id.compare(0, 2, "VB") == 0 && Rom_IsId(rom.id) && !std::strcmp(RomConsole_OfId(rom.id)->console, "vb"));
    cart[0x10000 - 12] = cart[0x10000 - 11] = 0xFF;      // without the jump
    CHECK(!Rom_Read(Put(hub / "files" / "jumpless.vb", cart), rom, error) && error.find("Virtual Boy game") != std::string::npos);
    CHECK(!Rom_Read(Put(hub / "files" / "empty.vb", {}), rom, error));
    std::vector<uint8_t> basic;
    while (basic.size() < 4096) basic.push_back((uint8_t)"Private Sub Form_Load()\r\nEnd Sub\r\n"[basic.size() % 34]);
    CHECK(!Rom_IsFile(Put(hub / "files" / "Form1.vb", basic)) && !Rom_Read(hub / "files" / "Form1.vb", rom, error));
    for (const bool bigEnd : { false, true })   // (the same in UTF-16, as Visual Studio may save it; an empty file)
    {
        std::vector<uint8_t> wide = { (uint8_t)(bigEnd ? 0xFE : 0xFF), (uint8_t)(bigEnd ? 0xFF : 0xFE) };
        for (uint8_t c : basic) wide.push_back(bigEnd ? 0 : c), wide.push_back(bigEnd ? c : 0);
        CHECK(!Rom_IsFile(Put(hub / "files" / "Form2.vb", wide)));
    }
    CHECK(!Rom_IsFile(Put(hub / "files" / "Form3.vb", {})));

    // ---- the Genesis: files with other files' endings, and what has the console's name but is no game
    CHECK(Rom_IsFile(Put(hub / "files" / "Own Game (World).bin", GenesisFile("OWN GAME", "GM 00000000-00"))));
    CHECK(Rom_Read(hub / "files" / "Own Game (World).bin", rom, error) && rom.title == "Own Game" && !std::strcmp(rom.console->console, "md"));
    CHECK(!Rom_IsFile(Put(hub / "files" / "readme.md", std::vector<uint8_t>(0x8000, '#'))));
    // a game whose name only holds the words of a start-up program is still a game
    CHECK(Rom_IsFile(Put(hub / "files" / "Boot Rom Racer.md", GenesisFile("BOOT ROM RACER", "GM 00000000-00"))));
    CHECK(Rom_IsFile(Put(hub / "files" / "Genesis Ostrich.md", GenesisFile("GENESIS OSTRICH", "GM 00000000-00"))));
    std::vector<uint8_t> disc = GenesisFile("OWN DISC", "GM 00000000-00"), sectors(16);
    std::memcpy(&disc[0], "SEGADISCSYSTEM", 14);
    sectors.insert(sectors.end(), disc.begin(), disc.end());   // (with what a drive reads before a sector)
    std::memcpy(&sectors[0x100], "SEGA MEGA DRIVE ", 16);
    const struct { const char* file; std::vector<uint8_t> data; const char* says; } others[] = {
        { "Own Disc.bin", disc, "Mega-CD" },
        { "Own Disc, whole sectors.bin", sectors, "Mega-CD" },
        { "Start-up 1.bin", GenesisFile("OWN-CD BOOT ROM", "GM 00000000-00"), "start-up program" },
        { "Start-up 2.bin", GenesisFile("OWN", "BR 000000-0.00"), "start-up program" },
        { "Start-up 3.md", GenesisFile("GENESIS OS", "OS 00000000-00"), "start-up program" },
    };
    for (const auto& o : others)
    {
        // (a console that takes discs knows its own better, sets.cpp: the Saturn, the Dreamcast)
        const fs::path file = Put(hub / "files" / o.file, o.data);
        CHECK(!Rom_IsFile(file) && !Rom_Read(file, rom, error) && error.find(o.says) != std::string::npos);
        CHECK(Install_GameId(file).empty());
    }

    // ---- installing
    CHECK(LocalGames_FolderFor({ id, "", "The Sky Quest - Part 2" }) == "TheSkyQuestPart2");
    const fs::path to = hub / "games" / "TheSkyQuestPart2" / "game" / id;
    InstallProgress progress;
    CHECK(Install_Run(plain, to, progress, error, true) == InstallResult::Ok);
    CHECK(progress.done == 0x8000 && fs::file_size(to / kRetroGameFile, ec) == 0x8000);
    CHECK(Release_InstalledId(to) == id && Install_SourceImage(to) == plain);
    CHECK(!fs::exists(to.string() + ".partial", ec));
    LocalGames_Rescan();
    if (kGameCount > 1)   // (only the hub has game folders: a one-game program finds none)
    {
        const GameRelease* r = Release_Find(id);
        CHECK(r && r->gameInfo && r->gameInfo->experimental && RomConsole_Of(r->gameInfo));
        CHECK(r && !std::strcmp(r->gameInfo->title, "The Sky Quest - Part 2") && !std::strcmp(r->name, "USA, Europe"));
        CHECK(r && !std::strcmp(r->gameInfo->folder, "TheSkyQuestPart2") && !std::strcmp(r->gameInfo->core, "core_gb"));
        const size_t before = LocalGames_Count();
        LocalGames_Rescan();
        CHECK(LocalGames_Count() == before);
    }
    // a folder of its own for another game of that name, a disc's too; the same game: its folder
    CHECK(LocalGames_FolderFor({ id, "", "The Sky Quest - Part 2" }) == "TheSkyQuestPart2");
    CHECK(LocalGames_FolderFor({ "GB00000000", "", "The Sky Quest - Part 2" }) == "TheSkyQuestPart2_GB00000000");
    CHECK(LocalGames_FolderFor({ "GSQE01", "gc", "The Sky Quest - Part 2" }) == "TheSkyQuestPart2_GSQE");

    // ---- two versions of one game, their folders chosen before either was installed ("Build all"), in both orders:
    // a folder each, so a save each; and installing one again later leaves it where it is
    for (int first = 0; first < 2; first++)
    {
        const fs::path versions[2] = {
            Put(hub / "files" / "Own Program, The (World).gb", GameFile("OWN", false, 21)),
            Put(hub / "files" / "Own Program, The (Europe) (Rev 1).gb", GameFile("OWN", false, 22)),
        };
        fs::remove_all(hub / "games" / "TheOwnProgram", ec);
        fs::path chosen[2], went[2];
        std::string ids[2];
        for (int i = 0; i < 2; i++)
        {
            ids[i] = Install_GameId(versions[i]);
            chosen[i] = hub / "games" / LocalGames_FolderFor({ ids[i], "", Install_GameTitle(versions[i]) }) / "game" / ids[i];
        }
        CHECK(chosen[0].parent_path() == chosen[1].parent_path());   // (the case this is about)
        for (int k = 0; k < 2; k++)
        {
            const int i = k ^ first;
            CHECK(Install_Run(versions[i], chosen[i], progress, error, true, &went[i]) == InstallResult::Ok);
        }
        CHECK(went[first] == chosen[first]);
        CHECK(went[!first] == hub / "games" / ("TheOwnProgram_" + ids[!first]) / "game" / ids[!first]);
        CHECK(Release_InstalledId(went[0]) == ids[0] && Release_InstalledId(went[1]) == ids[1]);
        for (int i = 0; i < 2; i++)
        {
            fs::path again;
            CHECK(Install_Run(versions[i], went[i], progress, error, true, &again) == InstallResult::Ok && again == went[i]);
            CHECK(LocalGames_FolderFor({ ids[i], "", "The Own Program" }) == (i == first ? "TheOwnProgram" : "TheOwnProgram_" + ids[i]));
        }
        fs::remove_all(went[!first].parent_path().parent_path(), ec);
    }

    // ---- a PlayStation program: by its header, never by ".exe", and only with all the bytes the header promises
    {
        const fs::path game = Put(hub / "files" / "Star Catcher (World).psexe", Program(0x1000, 0x1000, 5));
        RomInfo ps;
        CHECK(Rom_IsFile(game) && Rom_Read(game, ps, error) && ps.title == "Star Catcher" && ps.region == "World");
        CHECK(ps.console && !std::strcmp(ps.console->console, "ps1") && !std::strcmp(ps.console->core, "core_ps1"));
        CHECK(ps.id.size() == 11 && ps.id.compare(0, 3, "PSX") == 0 && RomConsole_OfId(ps.id) == ps.console);
        CHECK(Rom_Read(Put(hub / "files" / "stars.PS-EXE", Program(0x1000, 0x1800, 6)), ps, error));   // (more than it needs)
        CHECK(!Rom_IsFile(hub / "files" / "Setup.exe"));
        const std::vector<uint8_t> wrong[] = {
            Program(0x1000, 0xFFF, 5), Program(0, 0x1000, 5), Program(0x1000, 0, 5), Program(0xFFFFFFFF, 0x1000, 5), GameFile("SKYQUEST", false, 1),
            std::vector<uint8_t>(8), {},
        };
        for (const auto& file : wrong)
        {
            error.clear();
            const fs::path damaged = Put(hub / "files" / "Damaged.psexe", file);
            CHECK(!Rom_Read(damaged, ps, error) && error.find("PlayStation") != std::string::npos);
            CHECK(Install_GameId(damaged).empty());
        }
        const std::string own = Install_GameId(game);
        const fs::path there = hub / "games" / LocalGames_FolderFor({ own, "", "Star Catcher" }) / "game" / own;
        CHECK(Install_Run(game, there, progress, error, true) == InstallResult::Ok);
        CHECK(fs::file_size(there / kRetroGameFile, ec) == 0x1800 && Release_InstalledId(there) == own);
        LocalGames_Rescan();
        if (kGameCount > 1)
        {
            const GameRelease* r = Release_Find(own);
            CHECK(r && r->gameInfo && !std::strcmp(r->gameInfo->core, "core_ps1") && RomConsole_Of(r->gameInfo) == RomConsole_OfId(own));
        }
    }

    // ---- a Nintendo DS game: by its header's CRC-16, with both programs inside the file;
    // installed like the others
    {
        const fs::path game = Put(hub / "files" / "Star Catcher (Europe).nds", NdsFile("STARCATCHER", 0x6000, 7));
        RomInfo ds;
        CHECK(Rom_IsFile(game) && Rom_Read(game, ds, error) && ds.title == "Star Catcher" && ds.region == "Europe");
        CHECK(ds.console && !std::strcmp(ds.console->console, "nds") && !std::strcmp(ds.console->core, "core_nds") &&
              !std::strcmp(ds.console->family, "nds") && !ds.console->unfinished && ds.console->pads == 1);
        CHECK(ds.id.size() == 11 && ds.id.compare(0, 3, "NDS") == 0 && RomConsole_OfId(ds.id) == ds.console);
        CHECK(Rom_Read(Put(hub / "files" / "(Japan).nds", NdsFile("INSIDE  ", 0x6000, 8)), ds, error) && ds.title == "INSIDE");
        CHECK(!Rom_IsFile(hub / "files" / "Star Catcher.ds"));
        std::vector<uint8_t> crc = NdsFile("STARCATCHER", 0x6000, 7), cut = crc, arm7 = crc, noArm9 = NdsFile("STARCATCHER", 0x6000, 7), wrap = crc;
        crc[0x15E] ^= 1;                    // (the header's CRC-16 doesn't fit it)
        cut.resize(0x5FFF);                 // (the ARM7's program ends one byte past the file)
        arm7[0x3C] = 0x01, arm7[0x3D] = 0x10;   // (the ARM7's size, 0x1001: too long)
        noArm9[0x2C] = noArm9[0x2D] = 0;    // (no ARM9 program)
        // (the ARM9's offset 0xFFFFF000: with its size 0x1000 the end wraps around to 0 in 32 bits)
        wrap[0x20] = 0x00, wrap[0x21] = 0xF0, wrap[0x22] = 0xFF, wrap[0x23] = 0xFF;
        for (auto* f : { &arm7, &noArm9, &wrap }) NdsCrc(*f);   // (their CRC-16 made again: only what is named above is wrong)
        const std::vector<uint8_t> wrong[] = { crc, cut, arm7, noArm9, wrap, GameFile("SKYQUEST", false, 1), std::vector<uint8_t>(0x1FF), {} };
        for (const auto& file : wrong)
        {
            error.clear();
            const fs::path damaged = Put(hub / "files" / "Damaged.nds", file);
            CHECK(!Rom_Read(damaged, ds, error) && error.find("Nintendo DS") != std::string::npos);
            CHECK(Install_GameId(damaged).empty());
        }
        // a DS file that can't be played says why when it is installed, not only when it is started (nds/nds_file.h)
        std::vector<uint8_t> dsi = NdsFile("STARCATCHER", 0x6000, 7), secret = dsi, plain9 = dsi, code = dsi, lost = dsi, cut2 = dsi, exact = dsi;
        dsi[0x12] = 3;                                                        // (only for a DSi)
        lost[0x2B] = 0x08;                                                    // (the ARM9's program would lie at 0x08000000)
        for (size_t i = 0; i < 0x800; i++) secret[0x4000 + i] = (uint8_t)(i * 167 + (i >> 8) * 13);   // (every byte equally often)
        plain9 = secret;
        for (size_t i = 0; i < 8; i++) plain9[0x4000 + i] = (uint8_t)(0xE7FFDEFFu >> 8 * (i % 4));   // (the mark of plain code)
        code = secret;
        std::memcpy(&code[0x0C], "####", 4);                                  // (homebrew may look like that)
        cut2[0x80] = 0x01, cut2[0x81] = 0x60;                                  // (the game uses 0x6001 bytes, the file has 0x6000)
        exact[0x80] = 0x00, exact[0x81] = 0x60;
        for (auto* file : { &dsi, &lost, &code, &cut2, &exact }) NdsCrc(*file);
        const struct { const std::vector<uint8_t>& file; const char* says; } refused[] = {
            { dsi, "needs a Nintendo DSi" }, { secret, "looks encrypted" }, { lost, "is damaged" }, { cut2, "is cut off" } };
        for (const auto& r : refused)
        {
            const fs::path file = Put(hub / "files" / "Refused.nds", r.file);
            error.clear();
            CHECK(Rom_IsFile(file) && !Rom_Read(file, ds, error) && error.find(r.says) != std::string::npos && error.find('.') == error.size() - 1);
            CHECK(Install_OpenError(file) == error && Install_GameId(file).empty() && Install_GameTitle(file).empty());
            const fs::path none = hub / "games" / "Refused" / "game" / "NDS00000000";
            CHECK(Install_Run(file, none, progress, error, true) == InstallResult::OpenFailed && !fs::exists(none) && error.find(r.says) != std::string::npos);
        }
        for (const auto* file : { &plain9, &code, &exact }) CHECK(Rom_Read(Put(hub / "files" / "Fine.nds", *file), ds, error));
        // larger than what is kept in memory (kRomWhole): the same ID as from the whole file, and installed byte for byte
        {
            const fs::path large = hub / "files" / "Large Game (World).nds";
            std::vector<uint8_t> whole = NdsFile("LARGE", (65u << 20) + 5, 3);
            whole.back() = 0x77, whole[(64u << 20) - 1] = 0x55, whole[64u << 20] = 0x66;   // (either side of the seam)
            Put(large, whole);
            uint32_t crc32 = ~0u;
            for (const uint8_t b : whole)
            {
                crc32 ^= b;
                for (int i = 0; i < 8; i++) crc32 = crc32 & 1 ? 0xEDB88320u ^ crc32 >> 1 : crc32 >> 1;
            }
            char want[16];
            std::snprintf(want, sizeof(want), "NDS%08X", ~crc32);
            CHECK(Install_GameId(large) == want && Install_GameTitle(large) == "Large Game" && Install_OpenError(large).empty());
            std::vector<uint8_t> kept(1);
            CHECK(Rom_Read(large, ds, error, &kept) && ds.id == want);
            const fs::path to2 = hub / "games" / "Large_Game" / "game" / want;
            CHECK(Install_Run(large, to2, progress, error, true) == InstallResult::Ok && progress.done == whole.size() && progress.total == whole.size());
            std::ifstream in(to2 / kRetroGameFile, std::ios::binary);
            CHECK(std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {}) == whole);
            in.close();
            std::string problem2;
            // changed later: noticed by its time, and then by its contents. With the old time it isn't read at all: a click on
            // a game of 512 MB would hold the hub up for seconds
            const auto time = fs::last_write_time(to2 / kRetroGameFile);
            std::fstream(to2 / kRetroGameFile, std::ios::binary | std::ios::in | std::ios::out).seekp((64 << 20) + 1).put(1);
            fs::last_write_time(to2 / kRetroGameFile, time);
            CHECK(Install_QuickCheck(to2, problem2) == DataStatus::Ok);   // (the installer has noted size and time)
            // the player's own check ("Verify game files") reads it all the same; one that is stopped says nothing
            VerifyProgress check;
            check.cancel = true;
            CHECK(Install_FullCheck(to2, check, problem2) == DataStatus::Ok && check.done < whole.size() && problem2.empty());
            check.cancel = false;
            CHECK(Install_FullCheck(to2, check, problem2) == DataStatus::Corrupt && problem2.find("changed") != std::string::npos);
            CHECK(check.done == whole.size() && check.total == whole.size());
            const RomFullCheck again{ check.done, check.cancel };
            // and what it found stays: at the next click, and at the next start (the marker no longer vouches for the file)
            problem2.clear();
            CHECK(Install_QuickCheck(to2, problem2) == DataStatus::Corrupt && !problem2.empty());
            std::ifstream marker(to2 / kReleaseMarker, std::ios::binary);
            const std::string said{ std::istreambuf_iterator<char>(marker), {} };
            marker.close();
            // (a marker that doesn't begin with this game's ID, as when it can't be read just then, is left alone)
            const std::string odd = "\nchecked 1 2\n";
            bool gone = false;
            Put(to2 / kReleaseMarker, { odd.begin(), odd.end() });
            CHECK(!Rom_CheckInstall(to2, want, gone, problem2, &again) && !gone && fs::file_size(to2 / kReleaseMarker) == odd.size());
            Put(to2 / kReleaseMarker, { said.begin(), said.end() });
            RomInfo still;
            CHECK(said.find("checked") == std::string::npos && Rom_ReadInstall(to2, still) && still.id == want && still.title == "Large Game");
            fs::last_write_time(to2 / kRetroGameFile, time + std::chrono::seconds(3));
            CHECK(Install_QuickCheck(to2, problem2) == DataStatus::Corrupt);
            // the right file with another time (copied, a restored backup): read through once, then known
            Put(to2 / kRetroGameFile, whole);
            fs::last_write_time(to2 / kRetroGameFile, time + std::chrono::seconds(5));
            CHECK(Install_QuickCheck(to2, problem2) == DataStatus::Ok && Install_FullCheck(to2, check, problem2) == DataStatus::Ok);
            std::fstream(to2 / kRetroGameFile, std::ios::binary | std::ios::in | std::ios::out).seekp((64 << 20) + 1).put(1);
            fs::last_write_time(to2 / kRetroGameFile, time + std::chrono::seconds(5));
            CHECK(Install_QuickCheck(to2, problem2) == DataStatus::Ok);
            fs::last_write_time(to2 / kRetroGameFile, time + std::chrono::seconds(6));
            CHECK(Install_QuickCheck(to2, problem2) == DataStatus::Corrupt);
            // (a file that is another one by the time it is copied; an install stopped on the way)
            CHECK(!Rom_Copy(large, hub / "copy.bin", "NDS00000000", nullptr, nullptr, error) && error.find("changed") != std::string::npos);
            std::atomic<bool> stop{ true };
            CHECK(!Rom_Copy(large, hub / "copy.bin", want, nullptr, &stop, error) && error == "canceled");
            // read through once: asked again it answers without reading (nothing is counted), and a changed file is read again
            std::atomic<uint64_t> read{ 0 };
            CHECK(Rom_Read(large, ds, error, nullptr, nullptr, &read) && ds.id == want && read == 0);
            std::fstream(large, std::ios::binary | std::ios::in | std::ios::out).seekp(65 << 20).put(1);
            fs::last_write_time(large, fs::last_write_time(large) + std::chrono::seconds(5));
            CHECK(!Rom_Read(large, ds, error, nullptr, nullptr, &read, &stop) && error == "canceled" && ds.id.empty());
            read = 0;
            CHECK(Install_GameId(large, &read, &stop).empty() && read < whole.size());
            read = 0;
            CHECK(Install_GameId(large, &read, nullptr) != want && read == whole.size());
            read = 0;
            CHECK(Rom_Read(large, ds, error, nullptr, nullptr, &read) && ds.id != want && read == 0);
            // changed behind its date's back: not installed under the old ID, and the next try reads it again
            const auto kept2 = fs::last_write_time(large);
            const std::string before = ds.id;
            std::fstream(large, std::ios::binary | std::ios::in | std::ios::out).seekp((65 << 20) + 1).put(9);
            fs::last_write_time(large, kept2);
            CHECK(Install_GameId(large) == before && !Rom_Copy(large, hub / "copy.bin", before, nullptr, nullptr, error) && error.find("changed") != std::string::npos);
            CHECK(!Install_GameId(large).empty() && Install_GameId(large) != before);
            // "Check all game files" reads the file even where the quick look knows it already (the byte changed above, with the old time)
            fs::last_write_time(to2 / kRetroGameFile, time + std::chrono::seconds(5));
            VerifyProgress verify;
            CHECK(Install_QuickCheck(to2, problem2) == DataStatus::Ok && Install_FullCheck(to2, verify, problem2) == DataStatus::Corrupt);
            CHECK(verify.done == whole.size() && verify.total == whole.size());
            // and from then on the quick look doesn't take it for the right one any more, after a restart neither: the marker, which
            // knew this size with the time of the install, has forgotten it
            CHECK(Install_QuickCheck(to2, problem2) == DataStatus::Corrupt);
            fs::last_write_time(to2 / kRetroGameFile, time);
            CHECK(Install_QuickCheck(to2, problem2) == DataStatus::Corrupt);
            std::string marker2, line2;
            for (std::ifstream m(to2 / kReleaseMarker, std::ios::binary); std::getline(m, line2);) marker2 += line2 + "|";
            CHECK(Install_QuickCheck(to2, problem2) == DataStatus::Corrupt && marker2.rfind(std::string(want) + "|console ", 0) == 0 &&
                  marker2.find("checked") == std::string::npos);
            // (a file whose time changed: read once, with the bar and Cancel)
            fs::last_write_time(to2 / kRetroGameFile, time + std::chrono::seconds(9));
            VerifyProgress once;
            CHECK(Install_FullCheck(to2, once, problem2) == DataStatus::Corrupt && once.done == whole.size());
            VerifyProgress halted;
            halted.cancel = true;
            CHECK(Install_FullCheck(to2, halted, problem2) == DataStatus::Ok && halted.done == 0);
            // the real limit, and another console's, said as such (and nothing of the file is read)
            fs::resize_file(large, (512ull << 20) + 1, ec);
            CHECK(!ec && !Rom_Read(large, ds, error) && error == "this file has 513 MB, and no Nintendo DS game is larger than 512 MB");
            const fs::path gb = hub / "files" / "Huge.gb";
            fs::rename(large, gb, ec);
            fs::resize_file(gb, (64ull << 20) + 1, ec);
            CHECK(!Rom_Read(gb, ds, error) && error.find("65 MB") != std::string::npos && error.find("larger than 64 MB") != std::string::npos);
            fs::remove(gb, ec), fs::remove(hub / "copy.bin", ec), fs::remove_all(hub / "games" / "Large_Game", ec);
        }

        const std::string own = Install_GameId(game);
        const fs::path there = hub / "games" / LocalGames_FolderFor({ own, "", "Star Catcher" }) / "game" / own;
        CHECK(Install_Run(game, there, progress, error, true) == InstallResult::Ok);
        CHECK(fs::file_size(there / kRetroGameFile, ec) == 0x6000 && Release_InstalledId(there) == own);
        LocalGames_Rescan();
        if (kGameCount > 1)
        {
            const GameRelease* r = Release_Find(own);
            CHECK(r && r->gameInfo && !std::strcmp(r->gameInfo->core, "core_nds") && !std::strcmp(r->gameInfo->console, "nds") &&
                  RomConsole_Of(r->gameInfo) == RomConsole_OfId(own));
        }
    }

    // ---- a file that nothing opens: what the consoles that are shown know about it (Rom_Instead), else the disc reader's reason
    {
        const fs::path files = hub / "files";
        const auto text = [&](const char* name, const std::string& s) { return Put(files / name, std::vector<uint8_t>(s.begin(), s.end())); };
        const fs::path none = text("Own Stars.xyz", std::string(0x4000, 'x')), locked = text("Own Stars.whatever", "MADELOCK" + std::string(100, 'x')),
                       other = text("Own Stars.MADEDISC", std::string(0x4000, 'x'));
        CHECK(Rom_Instead(none).empty() && Rom_Instead(files / "Not there.iso").empty() && Rom_Instead(text("Empty.iso", "")).empty());
        CHECK(!Install_OpenError(none).empty());
        const bool madeup = LibraryConsole_Find("madeup") != nullptr;   // (tools/library_console_test, only in builds for tests)
        CHECK((Rom_Instead(locked) == "this is a locked made-up game, which can't be played") == madeup);
        CHECK((Rom_Instead(other).find("take its .madeup file") != std::string::npos) == madeup);
        CHECK((Install_OpenError(locked) == Rom_Instead(locked)) == madeup && (Install_OpenError(other) == Rom_Instead(other)) == madeup);
    }

    // ---- a disc with the PlayStation's system name and nothing to start (a PlayStation 2 disc, or a damaged one): said so, in
    // each layout of a disc image (made up here: a volume descriptor and nothing else) and through its .cue; another system's disc
    // isn't called one. Whole PlayStation discs: sets.cpp
    {
        const auto disc = [](size_t at, const char* system) {
            std::vector<uint8_t> image(at == 16 * 2048 ? 17 * 2048 : 17 * 2352);
            if (at != 16 * 2048)   // (a whole sector: its sync, and its mode behind the time)
                std::memset(&image[16 * 2352 + 1], 0xFF, 10), image[16 * 2352 + 15] = at % 2352 == 24 ? 2 : 1;
            std::memcpy(&image[at], "\1CD001\1", 7);
            std::memset(&image[at + 8], ' ', 32);
            std::memcpy(&image[at + 8], system, std::strlen(system));
            return image;
        };
        const auto told = [&](const fs::path& image) {
            error.clear();
            const std::string why = Install_OpenError(image);
            return Install_Run(image, hub / "games" / "Disc" / "game" / "x", progress, error, true) == InstallResult::OpenFailed && error == why &&
                   why.find("PlayStation 2 disc") != std::string::npos && (!Shown("ps2") || why.find("nothing on it that can be started") != std::string::npos);
        };
        const fs::path files = hub / "files";
        CHECK(told(Put(files / "Disc A.iso", disc(16 * 2048, "PLAYSTATION"))));
        CHECK(told(Put(files / "Disc B.bin", disc(16 * 2352 + 24, "PLAYSTATION"))));
        CHECK(told(Put(files / "Disc C.img", disc(16 * 2352 + 16, "PLAYSTATION"))));
        const auto sheet = [&](const char* name, const std::string& text) { return Put(files / name, std::vector<uint8_t>(text.begin(), text.end())); };
        CHECK(told(sheet("Disc B.CUE", "FILE \"Disc B.bin\" BINARY\r\n  TRACK 01 MODE2/2352\r\n    INDEX 01 00:00:00\r\n")));
        CHECK(!told(sheet("Gone.cue", "FILE \"Gone.bin\" BINARY\r\n")) && !told(sheet("Cut.cue", "FILE \"Disc B")) && !told(sheet("Bad.cue", "FILE \"\xFF\xFE.bin\" BINARY\r\n")));
        CHECK(!told(Put(files / "Disc D.iso", disc(16 * 2048, "PLAYSTATIONS"))) && !told(Put(files / "Disc E.iso", disc(16 * 2048, "LINUX"))));
        CHECK(!told(Put(files / "Short.iso", std::vector<uint8_t>(16 * 2048 + 39))) && !told(files / "Not there.iso"));
        CHECK(!fs::exists(hub / "games" / "Disc" / "game" / "x"));
    }

    // ---- a Saturn program: an ELF file for a SuperH processor, higher byte first
    if (Shown("saturn"))
    {
        const auto elf = [](int bits, int order, int type, int machine) {
            std::vector<uint8_t> f(100);
            std::memcpy(f.data(), "\x7F" "ELF", 4);
            f[4] = (uint8_t)bits, f[5] = (uint8_t)order, f[6] = 1;
            f[order == 2 ? 17 : 16] = (uint8_t)type, f[order == 2 ? 19 : 18] = (uint8_t)machine;
            return f;
        };
        RomInfo sat;
        const fs::path game = Put(hub / "files" / "Ring Race (World).elf", elf(1, 2, 2, 42));
        CHECK(Rom_IsFile(game) && Rom_Read(game, sat, error) && sat.title == "Ring Race" && !std::strcmp(sat.console->console, "saturn"));
        CHECK(sat.id.size() == 11 && sat.id.compare(0, 3, "SAT") == 0 && RomConsole_OfId(sat.id) == sat.console);
        // (a Dreamcast's, an object file, a PowerPC's, a 64-bit one, one that is cut off: not the Saturn's)
        std::vector<uint8_t> cut = elf(1, 2, 2, 42);
        cut.resize(51);
        for (const auto& other_file : { elf(1, 1, 2, 42), elf(1, 2, 1, 42), elf(1, 2, 2, 20), elf(2, 2, 2, 42), cut })
        {
            const fs::path file = Put(hub / "files" / "Other.elf", other_file);
            CHECK(!Rom_Read(file, sat, error) || std::strcmp(sat.console->console, "saturn"));
        }
        // (nothing in it, zeros, code without a header, only the first bytes of a header: a sentence, and nothing is installed)
        const std::vector<uint8_t> none, zeros(3 << 20), code(4096, 0xE0), start = { 0x7F, 'E', 'L', 'F', 1, 2 };
        for (const auto& no_program : { none, zeros, code, start })
        {
            const fs::path file = Put(hub / "files" / "Nothing.elf", no_program);
            error.clear();
            CHECK(!Rom_IsFile(file) && !Rom_Read(file, sat, error) && error.find("or it is damaged") != std::string::npos);
        }
    }

    DiscsAndFolders(hub, s_checks, s_failed);
    FolderGamesTest(hub, s_checks, s_failed);

    // ---- a console that can't be played yet is named (Rom_Unsupported), from made-up files with nothing but the marks. Each one
    // is then tried with a mistake in its mark, and must not be given a console any more
    {
        ShowUnfinished(false);   // (as a player has it: with the switch, the console's own row takes its files)
        const fs::path files = hub / "files" / "unsupported";
        fs::create_directories(files);
        using Bytes = std::vector<uint8_t>;
        const auto put = [](Bytes& v, size_t at, const std::string& s) { std::copy(s.begin(), s.end(), v.begin() + (ptrdiff_t)at); };
        const auto marked = [&](size_t size, size_t at, const std::string& mark) {
            Bytes v(size);
            put(v, at, mark);
            return v;
        };
        const auto console = [](const fs::path& f) { return Rom_Unsupported(f).console; };
        // a PlayStation disc's image: the volume descriptor, the main folder (sector 20) and SYSTEM.CNF (sector 21)
        const auto playstation = [&](size_t sector, size_t data, const std::string& cnf) {
            Bytes v(22 * sector);
            const auto at = [&](size_t s) { return s * sector + data; };
            put(v, at(16), "\1CD001\1");
            put(v, at(16) + 8, "PLAYSTATION                     ");
            v[at(16) + 158] = 20;
            const size_t e = at(20);
            v[e] = 34, v[e + 32] = 1;   // (the folder itself comes first)
            v[e + 34] = 46, v[e + 34 + 2] = 21, v[e + 34 + 10] = (uint8_t)cnf.size(), v[e + 34 + 32] = 12;
            put(v, e + 34 + 33, "SYSTEM.CNF;1");
            put(v, at(21), cnf);
            return v;
        };
        // (the PSP's discs, and what is packed as they and the PlayStation 2's are)
        const std::string psp = "\1CD001\1" + std::string(1, '\0') + "PSP GAME                        ";
        CHECK(console(Put(files / "psp.iso", marked(17 * 2048, 16 * 2048, psp))).empty() && console(Put(files / "a.cso", marked(0x200, 0, "CISO"))).empty());
        // (there is no such console at present, so the search gets a list of two made here: one told by the disc, one by the ending)
        {
            const UnsupportedConsole list[] = { { "PSP", " " }, { "PSP or PlayStation 2", " .cso " } };
            const auto named = [&](const char* name, const Bytes& data) {
                const fs::path file = Put(files / name, data);
                const UnsupportedConsole* u = unsupported_consoles::Find(file, file.extension().string(), file, list);
                return std::string(u ? u->name : "");
            };
            CHECK(named("own.iso", marked(17 * 2048, 16 * 2048, psp)) == "PSP" && named("own.cso", marked(0x200, 0, "CISO")) == "PSP or PlayStation 2");
            CHECK(named("own.iso", marked(17 * 2048, 16 * 2048 + 1, psp)).empty() && named("own.cso", marked(0x200, 1, "CISO")).empty() && named("own.txt", Bytes(9)).empty());
        }
        // (the Saturn, the WonderSwan, the TurboGrafx-16's cards, the Dreamcast, the PlayStation 3, the Wii U, the Nintendo 3DS, the PlayStation Vita and the PSP are shown: their own rows say what can be taken, and nothing says that they can't be played)
        for (const char* name : { "a.wud", "a.wux", "a.wua" }) CHECK(console(Put(files / name, Bytes(16))).empty());
        CHECK(console(Put(files / "ps3.iso", marked(17 * 2048, 2048, "PlayStation3"))).empty() && console(Put(files / "wiiu.iso", marked(0x200, 0, "WUP-P-ZZZZ"))).empty());
        CHECK(console(Put(files / "a.gdi", marked(0x40, 0, "3\n1 0 4 2352 track01.bin 0\n"))).empty() && console(Put(files / "dc.bin", marked(0x200, 16, "SEGA SEGAKATANA "))).empty());
        CHECK(console(Put(files / "saturn.iso", marked(0x200, 0, "SEGA SEGASATURN "))).empty() && console(Put(files / "saturn.bin", marked(0x200, 16, "SEGA SEGASATURN "))).empty());
        CHECK(console(Put(files / "a.pbp", marked(0x200, 1, "PBP"))).empty() && console(Put(files / "a.vpk", marked(0x200, 0, "PK\3\4"))).empty());
        CHECK(console(Put(files / "a.pce", Bytes(0x2000))).empty() && console(Put(files / "a.pce", Bytes(0x4200))).empty());
        CHECK(console(Put(files / "a.ws", marked(0x10000, 0xFFF0, "\xEA"))).empty() && console(Put(files / "a.wsc", marked(0x20000, 0x1FFF0, "\xEA"))).empty());
        for (const char* name : { "a.3ds", "a.CCI" }) CHECK(console(Put(files / name, marked(0x200, 0x100, "NCSD"))).empty());
        CHECK(console(Put(files / "a.cxi", marked(0x200, 0x100, "NCCH"))).empty() && console(Put(files / "a.cia", marked(0x200, 0, "\x20\x20"))).empty() &&
              console(Put(files / "a.3dsx", marked(0x200, 0, "3DSX"))).empty());
        // through the .cue: a PlayStation 2 disc. A PlayStation's can be played (sets.cpp), so it isn't named here, not even one
        // without its program
        const auto sheet = [&](const char* name, const std::string& s) { return Put(files / name, Bytes(s.begin(), s.end())); };
        for (const bool two : { true, false })
        {
            const Bytes track = playstation(2352, 24, two ? "BOOT2 = cdrom0:\\OWN.ELF;1" : "BOOT = cdrom:\\OWN.EXE;1");
            const fs::path bin = Put(files / "ps.bin", track), cue = sheet("ps.cue", "FILE \"ps.bin\" BINARY\r\n  TRACK 01 MODE2/2352\r\n");
            const std::string want;   // (both consoles' discs can be played)
            CHECK(console(bin) == want && console(cue) == want);
        }
        CHECK(console(sheet("gone.cue", "FILE \"gone.bin\" BINARY\r\n")).empty() && console(sheet("cut.cue", "FILE \"ps.b")).empty());
        // a damaged folder that points outside the file, or at itself, ends the search
        Bytes lost = playstation(2048, 0, "BOOT2 = x");
        lost[16 * 2048 + 161] = 0xFF;
        CHECK(console(Put(files / "lost.iso", lost)).empty());
        // what can't be told, or is a game here, stays as it was
        CHECK(console(Put(files / "none.iso", Bytes(17 * 2048))).empty() && console(Put(files / "none.chd", marked(0x200, 0, "MComprHD"))).empty());
        CHECK(console(Put(files / "none.xyz", marked(0x200, 0x100, "NCSD"))).empty() && console(files / "Not there.3ds").empty());
        CHECK(console(Put(files / "Own Game.bin", GenesisFile("OWN GAME", "GM 00000000-00"))).empty());
        CHECK(console(Put(files / "Own Game.gb", GameFile("OWN", false, 1))).empty());
        fs::remove_all(files);
        ShowUnfinished(true);
    }

    // ---- a Wii disc without the player's key: told from a damaged file, with the ID and name from its header, which
    // isn't encrypted. Made up here: a header, a table with one partition and that partition's ticket, with no title key in it
    {
        PlayerKey_SetFolder(hub / "no keys");
        std::vector<uint8_t> disc(0x100000);
        const auto be32 = [](std::vector<uint8_t>& v, size_t at, uint32_t x) { for (int i = 0; i < 4; i++) v[at + i] = (uint8_t)(x >> (24 - 8 * i)); };
        std::memcpy(&disc[0], "RZZP01", 6);
        be32(disc, 0x18, 0x5D1C9EA3);
        std::memcpy(&disc[0x20], "Caf\xE9 Wren", 9);
        be32(disc, 0x40000, 1), be32(disc, 0x40004, 0x40020 >> 2), be32(disc, 0x40020, 0x50000 >> 2);
        be32(disc, 0x50000, 0x00010001);
        const char issuer[] = "Root-CA00000001-XS00000003";   // (the name of who issued it, which says what kind of key it asks for)
        std::memcpy(&disc[0x50140], issuer, sizeof(issuer));
        be32(disc, 0x502B8, 0x20000 >> 2), be32(disc, 0x502BC, 0x40000 >> 2);
        // the same disc in the formats that keep the header as it is
        std::vector<uint8_t> ciso(0x8000), wbfs(0x200000), rvz(0x200);
        std::memcpy(&ciso[0], "CISO\0\0\x10\0", 8);   // (blocks of 1 MB, the first one there)
        ciso[8] = 1;
        ciso.insert(ciso.end(), disc.begin(), disc.end());
        std::memcpy(&wbfs[0], "WBFS", 4);
        be32(wbfs, 4, 0x400000 / 0x200);
        wbfs[8] = 9, wbfs[9] = 21, wbfs[12] = 1;
        std::memcpy(&wbfs[0x200], &disc[0], 0x100);
        wbfs[0x301] = 1;   // (the disc's first 2 MB: the file's second)
        wbfs.insert(wbfs.end(), disc.begin(), disc.end());
        wbfs.resize(0x400000);
        std::memcpy(&rvz[0], "RVZ\1", 4);
        std::memcpy(&rvz[0x58], &disc[0], 0x80);
        const fs::path files = hub / "files";
        std::string id, name;
        for (const auto& [file, image] : { std::pair{ "Wren.iso", &disc }, { "Wren.nkit.iso", &disc }, { "Wren.ciso", &ciso }, { "Wren.wbfs", &wbfs } })
        {
            const fs::path p = Put(files / file, *image);
            printf("%s: %s\n", file, Install_OpenError(p).c_str());
            CHECK(Install_GameId(p).empty());
            CHECK(Install_NeedsKey(p, id, name) == (PlayerKey_Supported() ? "Wii" : ""));
            if (PlayerKey_Supported()) CHECK(id == "RZZP01" && name == "Caf\xC3\xA9 Wren");
        }
        uint8_t h[kWiiHeaderBytes];
        CHECK(GameFile_WiiHeader(Put(files / "Wren.rvz", rvz), h) && !std::memcmp(h, "RZZP01", 6));
        // damaged, no disc at all, a GameCube disc's number: none of them is said to need the key
        CHECK(Install_NeedsKey(files / "Wren.rvz", id, name).empty() && Install_NeedsKey(files / "Not there.iso", id, name).empty());
        CHECK(Install_NeedsKey(Put(files / "Text.iso", std::vector<uint8_t>(0x60000, 'x')), id, name).empty() && id.empty() && name.empty());
        be32(disc, 0x18, 0), be32(disc, 0x1C, 0xC2339F3D);
        CHECK(Install_NeedsKey(Put(files / "Cube.iso", disc), id, name).empty() && !GameFile_WiiHeader(files / "Cube.iso", h));
        PlayerKey_SetFolder({});
    }

    // ---- files that no console takes, but one says which to take instead: only while it is shown
    {
        const fs::path disc = Put(hub / "files" / "Own Homebrew.NRG", std::vector<uint8_t>(0x4000)), bin = Put(hub / "files" / "Own Homebrew.bin", std::vector<uint8_t>(0x4000, 9));
        CHECK(!Rom_IsFile(disc) && !Rom_IsFile(bin));
        const std::string why = Install_OpenError(disc), why2 = Install_OpenError(bin);
        CHECK(!why.empty() && (why.find(".elf") != std::string::npos) == Shown("dc"));
        CHECK(!why2.empty() && (why2.find(".elf") != std::string::npos) == Shown("dc"));
        CHECK(Install_OpenError(Put(hub / "files" / "Own Homebrew.iso", std::vector<uint8_t>(0x4000))).find(".elf") == std::string::npos);
#ifdef _WIN32
        _putenv_s("RECOMP_UNFINISHED_CONSOLES", "");
#else
        unsetenv("RECOMP_UNFINISHED_CONSOLES");
#endif
        CHECK((Install_OpenError(disc).find(".elf") != std::string::npos) == Shown("dc"));
#ifdef _WIN32
        _putenv_s("RECOMP_UNFINISHED_CONSOLES", "1");
#else
        setenv("RECOMP_UNFINISHED_CONSOLES", "1", 1);
#endif
    }

    // ---- a Dreamcast program: an ELF file for the SH processor with the lower byte first, that starts where a disc's program does
    if (Shown("dc"))
    {
        std::vector<uint8_t> elf(0x200);
        const uint8_t head[52] = { 0x7F, 'E', 'L', 'F', 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 42, 0, 1, 0, 0, 0, 0, 0, 1, 0x8C, 52 };
        std::memcpy(elf.data(), head, sizeof head);
        RomInfo dc;
        const fs::path game = Put(hub / "files" / "Own Program (World).elf", elf);
        CHECK(Rom_IsFile(game) && Rom_Read(game, dc, error) && dc.title == "Own Program" && !std::strcmp(dc.console->console, "dc"));
        CHECK(!std::strcmp(dc.console->core, "core_dc") && dc.id.size() == 10 && dc.id.compare(0, 2, "DC") == 0 && Rom_IsId(dc.id));
        const struct { size_t at; uint8_t is; } others[] = { { 5, 2 }, { 4, 2 }, { 18, 8 }, { 26, 2 }, { 16, 3 } };    // the Saturn's byte order,
        for (const auto& o : others)                                    // 64 bits, a MIPS processor, another start, a library
        {
            std::vector<uint8_t> not_it = elf;
            not_it[o.at] = o.is;
            CHECK(!Rom_Read(Put(hub / "files" / "Other.elf", not_it), dc, error) || std::strcmp(dc.console->console, "dc"));
        }
    }

    // ---- a Wii U program: a big-endian PowerPC ELF file of Nintendo's own kind, whose last section says that it is the program
    if (Shown("wiiu"))
    {
        std::vector<uint8_t> rpx(0x100);
        std::memcpy(&rpx[0], "\x7F" "ELF\x01\x02\x01\xCA\xFE", 9);
        rpx[0x10] = 0xFE, rpx[0x11] = 1, rpx[0x13] = 0x14;
        rpx[0x23] = 0x40, rpx[0x2F] = 0x28, rpx[0x31] = 1;           // one section, listed at 40
        rpx[0x44] = 0x80, rpx[0x47] = 4, rpx[0x53] = 0x80;           // the file's own facts, at 80
        rpx[0x80 + 0x37] = 2;                                        // a program
        RomInfo wiiu;
        const fs::path game = Put(hub / "files" / "Own Garden (World).rpx", rpx);
        CHECK(Rom_IsFile(game) && Rom_Read(game, wiiu, error) && wiiu.title == "Own Garden" && !std::strcmp(wiiu.console->console, "wiiu"));
        CHECK(wiiu.id.size() == 12 && wiiu.id.compare(0, 4, "WIIU") == 0 && RomConsole_OfId(wiiu.id) == wiiu.console);
        {
            // a decrypted game: its program lies in code/, and its whole folder is installed under the folder's name
            const fs::path folder = hub / "files" / "Own Orchard (World)";
            fs::create_directories(folder / "Code"), fs::create_directories(folder / "content" / "deep");
            fs::rename(folder / "content", folder / "later");
            const fs::path program = Put(folder / "Code" / "orchard.rpx", rpx);
            RomSet set;
            CHECK(Rom_Read(program, wiiu, error, nullptr, &set) && set.files.empty());           // (a folder that is only called code)
            Put(folder / "Code" / "cos.xml", { '<', 'a', '>' });
            fs::rename(folder / "later", folder / "content");
            Put(folder / "content" / "deep" / "tree.bin", std::vector<uint8_t>(300, 7));
            CHECK(Rom_Read(program, wiiu, error, nullptr, &set) && wiiu.title == "Own Orchard" && wiiu.id.compare(0, 4, "WIIU") == 0);
            CHECK(set.main == "folder/Code/orchard.rpx" && set.files.size() == 3);
            CHECK(std::any_of(set.files.begin(), set.files.end(), [](const RomSet::File& f) { return f.to == "folder/content/deep/tree.bin" && f.size == 300; }));
        }
        rpx[0x80 + 0x37] = 0;                                        // one of a program's libraries
        CHECK(!Rom_Read(Put(hub / "files" / "part.rpx", rpx), wiiu, error) && error.find("library of a program") != std::string::npos);
        CHECK(Install_OpenError(Put(hub / "files" / "part.rpl", rpx)).find("decrypted .rpx") != std::string::npos);
        CHECK(Install_OpenError(Put(hub / "files" / "Disc.wux", std::vector<uint8_t>(0x1000))).find("decrypted .rpx") != std::string::npos);
        rpx[0x11] = 0, rpx[0x10] = 0;                                // another console's program
        CHECK(!Rom_IsFile(Put(hub / "files" / "elf.rpx", rpx)) && !Rom_Read(hub / "files" / "elf.rpx", wiiu, error));
    }

    // ---- the Nintendo 3DS (where this program has the console): homebrew, a program, a card image; up to 4 GB
    if (LibraryConsole_Find("n3ds"))
    {
        RomInfo n3ds;
        std::vector<uint8_t> homebrew(0x40), program(0x1000), card(0x6000);
        std::memcpy(&homebrew[0], "3DSX\x20", 5);
        std::memcpy(&program[0x100], "NCCH", 4), std::memcpy(&program[0x118], "OWNGAME1", 8);
        program[0x18D] = 2, program[0x18F] = 4;     // (can be run; not encrypted)
        std::memcpy(&card[0x100], "NCSD", 4), card[0x120] = 0x20;
        std::copy(program.begin(), program.end(), card.begin() + 0x4000);
        const struct { const char* name; const std::vector<uint8_t>& file; } games[] = { { "Own Sky (World).3dsx", homebrew }, { "Own Sky (World).cxi", program },
                                                                                          { "Own Sky (World).3ds", card }, { "Own Sky (World).cci", card } };
        for (const auto& g : games)
        {
            const fs::path file = Put(hub / "files" / g.name, g.file);
            CHECK(Rom_IsFile(file) && Rom_Read(file, n3ds, error) && n3ds.title == "Own Sky");
            CHECK(n3ds.console && !std::strcmp(n3ds.console->console, "n3ds") && n3ds.id.size() == 12 && RomConsole_OfId(n3ds.id) == n3ds.console);
        }
        const auto refused = [&](std::vector<uint8_t> file, size_t at, uint8_t is, const char* says) {
            file[at] = is;
            return !Rom_Read(Put(hub / "files" / "Own Night.3ds", file), n3ds, error) && error.find(says) != std::string::npos;
        };
        CHECK(refused(card, 0x418F, 0, "encrypted") && refused(card, 0x418D, 0, "only data") && refused(card, 0x120, 0x28, "no game in it") && refused(card, 0x121, 0xFF, "no game in it"));
        CHECK(refused(card, 0x18E, 60, "no game in it") && refused(card, 0x100, 'X', "3DS"));
        std::memcpy(&card[0x4000 + 0x400], "OWNGAME1", 8);      // (not marked, but it can be read)
        card[0x418F] = 0;
        CHECK(Rom_Read(Put(hub / "files" / "Own Night.3ds", card), n3ds, error));
        CHECK(Install_OpenError(Put(hub / "files" / "Own Night.cia", std::vector<uint8_t>(0x3000))).find(".cci") != std::string::npos);
        // homebrew whose icon lies behind the part that is held of a large file: named after its file
        homebrew.resize(0x40), homebrew[4] = 0x2C, homebrew[0x23] = 0x05;     // (at 80 MB)
        const fs::path far = Put(hub / "files" / "Own Far (World).3dsx", homebrew);
        fs::resize_file(far, 96ull << 20, ec);
        CHECK(!ec && Rom_IsFile(far) && Rom_Look(far, n3ds, error) && n3ds.title == "Own Far");
        fs::remove(far, ec);
        // the largest there is: every size and count takes 4 GB (the file is mostly a hole; Windows would have to fill it, so there it is only looked at)
        const fs::path most = hub / "files" / "Own Most (World).3ds";
        Put(most, card);
        fs::resize_file(most, 4ull << 30, ec);
        CHECK(!ec && Rom_IsFile(most) && Rom_Look(most, n3ds, error) && n3ds.title == "Own Most");
#ifndef _WIN32
        std::atomic<uint64_t> read{ 0 };
        CHECK(Rom_Read(most, n3ds, error, nullptr, nullptr, &read) && read == 4ull << 30);
        // installed: a file that was checked isn't read again at every look, the full check reads all of it
        const fs::path data = hub / "games" / "Own_Most" / "game" / n3ds.id;
        fs::create_directories(data);
        fs::rename(most, data / kRetroGameFile, ec);
        std::ofstream(data / kReleaseMarker, std::ios::binary) << Rom_MarkerText(n3ds) << Rom_CheckedLine(data / kRetroGameFile) << "\n";
        const auto time = fs::last_write_time(data / kRetroGameFile);
        std::string what;
        CHECK(Install_QuickCheck(data, what) == DataStatus::Ok);
        std::fstream(data / kRetroGameFile, std::ios::binary | std::ios::in | std::ios::out).seekp(3ull << 30).put(1);
        fs::last_write_time(data / kRetroGameFile, time);
        CHECK(Install_QuickCheck(data, what) == DataStatus::Ok);
        VerifyProgress verify;
        CHECK(Install_FullCheck(data, verify, what) == DataStatus::Corrupt && verify.done == 4ull << 30 && verify.total == 4ull << 30);
        fs::resize_file(data / kRetroGameFile, (4ull << 30) - 1, ec);
        CHECK(Install_QuickCheck(data, what) == DataStatus::Corrupt);
        fs::rename(data / kRetroGameFile, most, ec), fs::remove_all(hub / "games" / "Own_Most", ec);
#endif
        fs::resize_file(most, (4ull << 30) + 1, ec);
        CHECK(!ec && !Rom_Look(most, n3ds, error) && error == "this file has 4097 MB, and no Nintendo 3DS game is larger than 4096 MB");
        fs::remove(most, ec);
    }

    // ---- a PlayStation 3 program (where this program has the console): ELF, 64 bits, big end first, an executable for PowerPC
    if (LibraryConsole_Find("ps3"))
    {
        std::vector<uint8_t> elf(0x200);
        std::memcpy(&elf[0], "\x7F" "ELF\x02\x02\x01", 7);
        elf[17] = 2, elf[19] = 21;
        RomInfo ps3;
        const fs::path game = Put(hub / "files" / "Own Stars (World).elf", elf);
        CHECK(Rom_IsFile(game) && Rom_Read(game, ps3, error) && ps3.title == "Own Stars");
        CHECK(ps3.console && !std::strcmp(ps3.console->console, "ps3") && !std::strcmp(ps3.console->core, "core_ps3") && !std::strcmp(ps3.console->library, "recomparch_ps3") && ps3.console->pads == 4);
        CHECK(ps3.id.size() == 11 && ps3.id.compare(0, 3, "PS3") == 0 && RomConsole_OfId(ps3.id) == ps3.console);
        const struct { int at; uint8_t value; } others_elf[] = { { 4, 1 }, { 5, 1 }, { 17, 1 }, { 19, 20 }, { 19, 62 }, { 18, 1 }, { 0, 'S' } }; // 32 bits; little end first; a library; other processors
        for (const auto& o : others_elf)
        {
            std::vector<uint8_t> file = elf;
            file[size_t(o.at)] = o.value;
            CHECK(!Rom_Read(Put(hub / "files" / "other.elf", file), ps3, error) || std::strcmp(ps3.console->console, "ps3"));
        }
        CHECK(!Rom_Read(Put(hub / "files" / "cut.elf", std::vector<uint8_t>(elf.begin(), elf.begin() + 40)), ps3, error));
        // what can't be played says what it is, whatever it is called
        std::vector<uint8_t> locked(0x300), wrapped, package(0x300), disc(0x1000);
        std::memcpy(&locked[0], "SCE\0\0\0\0\x02\0\x1C", 10);
        wrapped = locked, wrapped[8] = 0x80;
        std::memcpy(&package[0], "\x7FPKG\x80\0\0\x01", 8), std::memcpy(&disc[0x800], "PlayStation3", 12);
        const struct { const char* name; const std::vector<uint8_t>& file; const char* says; } forms[] = {
            { "EBOOT.BIN", locked, "locked PlayStation 3 program" }, { "a.self", wrapped, "wrapping" }, { "b.pkg", package, "package" }, { "c.iso", disc, "PlayStation 3 disc" } };
        for (const auto& f : forms)
        {
            const fs::path file = Put(hub / "files" / f.name, f.file);
            CHECK(Rom_Instead(file).find(f.says) != std::string::npos);
            // (with player keys the installer takes these by another step: tools/locked_test)
            if (PlayerKey_Supported() && std::strcmp(f.name, "b.pkg")) { CHECK(LockedGame_Is(file) && !Rom_IsFile(file)); continue; }
            CHECK(!Rom_IsFile(file) && Install_GameId(file).empty());
            CHECK(Install_OpenError(file).find(f.says) != std::string::npos);
            CHECK(Install_Run(file, hub / "games" / "Ps3" / "game" / "x", progress, error, true) == InstallResult::OpenFailed && error.find(f.says) != std::string::npos);
        }
        locked[7] = 3, package[7] = 2;   // (the PS Vita's programs, and packages for the PSP and the Vita)
        // (another console may say something about their endings)
        CHECK(Rom_Instead(Put(hub / "files" / "eboot.bin", locked)).find("PlayStation 3") == std::string::npos && Rom_Instead(Put(hub / "files" / "d.pkg", package)).empty());
        CHECK(Rom_Instead(game).empty() && Rom_Instead(plain).empty() && Rom_Instead(hub / "files" / "none.iso").empty());
    }


    // ---- the check, and what a reinstall must not do
    std::string problem;
    CHECK(Install_QuickCheck(to, problem) == DataStatus::Ok);
    CHECK(Install_Run(color, to, progress, error, true) == InstallResult::WrongVersion);
    CHECK(Install_Run(bad, hub / "games" / "Broken" / "game" / "x", progress, error, true) == InstallResult::OpenFailed);
    CHECK(Install_QuickCheck(to, problem) == DataStatus::Ok);
    Put(to / kRetroGameFile, GameFile("SKYQUEST", false, 9));
    CHECK(Install_QuickCheck(to, problem) == DataStatus::Corrupt && !problem.empty());
    CHECK(Install_Run(plain, to, progress, error, true) == InstallResult::Ok && Install_QuickCheck(to, problem) == DataStatus::Ok);
    fs::remove(to / kRetroGameFile, ec);
    CHECK(Install_QuickCheck(to, problem) == DataStatus::Missing);

    fs::remove_all(hub, ec);
    printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
