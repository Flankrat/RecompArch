// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_config_test: checks that config.ini keeps the program folder portable
// (runtime/config.cpp): paths inside the folder are written relative to it and read back
// relative to the folder config.ini is in, so a copied or moved folder uses its own game
// data, not the original's. Also the settings in layers (Config_UseLayered: global settings,
// a game's own differences on top). Works in a temporary folder; needs no game data.
//   recomparch_config_test     prints PASS/FAIL per check; exit code 1 if any failed
#include "config.h"
#include "app_info.h"
#include "consoles.h"
#include "credits.h"
#include "game.h"
#include "install/game_file.h"
#include "install/tested_games.h"
#include "settings_table.h"
#include "ui/found_games.h"
#include "ui/game_status.h"
#include "input/press_mode.h"
#include "platform/text_end.h"
#include "family/family_settings.h"
#include "install/library_consoles.h"
#include "../test_harness/half_library.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <process.h>   // (_getpid)
#else
#include <fcntl.h>
#include <unistd.h>    // (getpid)
#endif

namespace fs = std::filesystem;
#ifdef _WIN32
extern "C" __declspec(dllimport) unsigned int __stdcall GetACP(void);
#endif

static int s_failed = 0;
#define CHECK(c) do { bool ok_ = (c); printf("%s %s\n", ok_ ? "PASS" : "FAIL", #c); if (!ok_) s_failed++; } while (0)

// what config.cpp needs from the rest of the runtime
void Log_Write(int, const std::string& s) { printf("  log: %s\n", s.c_str()); }
static std::string s_lastTemporary;   // the name of the last temporary file a save made
bool Platform_ReplaceFile(const std::string& from, const std::string& to)
{
    std::error_code ec;
    s_lastTemporary = fs::path(from).filename().string();
    fs::rename(from, to, ec);   // replaces the target on Windows and POSIX
    return !ec;
}

// the value of "key = ..." in config.ini's [Paths] section
static std::string PathsValue(const fs::path& ini, const std::string& key)
{
    std::ifstream f(ini);
    std::string line;
    bool inPaths = false;
    while (std::getline(f, line))
    {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("[", 0) == 0) inPaths = line == "[Paths]";
        else if (inPaths && line.rfind(key + " =", 0) == 0)
            return line.size() > key.size() + 3 ? line.substr(key.size() + 3) : "";
    }
    return "<missing>";
}

static bool SamePath(const std::string& a, const fs::path& b)
{
    return fs::weakly_canonical(fs::path(a)) == fs::weakly_canonical(b);
}

// ---- round trips (relicense unit B6): every setting survives Config_Text -> Config_ParseText,
// the read rules of each key (clamps, value names, old keys) and the line format other readers
// rely on (the Android app, tools/build_game_code.py). Written from the B6 interface note.

// ---- easier ways to press a button (runtime/input/press_mode.h)
static void PressModes()
{
    PressState n, r, k;
    CHECK(PressMode_Apply(PressMode::Normal, n, 0.3f, 1) == 0.3f && !n.down);
    // Repeat: while held, down and up in turn, starting down; asking twice changes nothing
    int presses = 0;
    float last = 0;
    for (int i = 0; i < 60; i++)   // a second at 60 fps
    {
        const float v = PressMode_Apply(PressMode::Repeat, r, 1, 100 + i / 60.0);
        if (i == 0) CHECK(v == 1);
        CHECK(v == PressMode_Apply(PressMode::Repeat, r, 1, 100 + i / 60.0));
        presses += v > 0 && last == 0;
        last = v;
    }
    CHECK(presses == 10);
    CHECK(PressMode_Apply(PressMode::Repeat, r, 0, 102) == 0 && PressMode_Apply(PressMode::Repeat, r, 1, 102.07) == 1);
    presses = 0, last = 0;
    PressState slow;
    for (int i = 0; i < 30; i++)   // and at 30 fps
    {
        const float v = PressMode_Apply(PressMode::Repeat, slow, 1, 7 + i / 30.0);
        presses += v > 0 && last == 0;
        last = v;
    }
    CHECK(presses >= 9);
    // Keep: held after letting go, until the next press
    CHECK(PressMode_Apply(PressMode::Keep, k, 0, 1) == 0 && PressMode_Apply(PressMode::Keep, k, 1, 2) == 1);
    CHECK(PressMode_Apply(PressMode::Keep, k, 1, 3) == 1 && PressMode_Apply(PressMode::Keep, k, 0, 4) == 1);
    CHECK(PressMode_Apply(PressMode::Keep, k, 1, 5) == 0 && PressMode_Apply(PressMode::Keep, k, 0, 6) == 0);
    // held, then the controller is gone: let go, and still so when it is back, until the next press
    CHECK(PressMode_Apply(PressMode::Keep, k, 1, 7) == 1 && PressMode_Apply(PressMode::Keep, k, 0, 8) == 1);
    CHECK(PressMode_Apply(PressMode::Keep, k, 0, 9, false) == 0 && PressMode_Apply(PressMode::Keep, k, 0, 10) == 0);
    CHECK(PressMode_Apply(PressMode::Keep, k, 1, 11) == 1);
}

// ---- what is found in an added folder (runtime/ui/found_games.h)
static void FoundGames()
{
    using S = FoundGame::State;
    const fs::path a = fs::path("lib") / "Games", b = fs::path("lib") / "Games2";
    const std::vector<KnownGame> games = { { "GAAE01", "Kite", "GameCube", {}, true, false },
                                           { "RBBE01", "Moth", "Wii", a / "moth.rvz", false, false },
                                           { "GCCE01", "Lamp", "GameCube", a / "sub" / "lamp.iso", false, false },
                                           { "12345678", "Tram", "Xbox", a / "tram" / "default.xbe", false, true } };
    const std::vector<FoundImage> images = { { a / "moth.rvz", "RBBE01" }, { a / "moth2.iso", "RBBE01" }, { a / "kite.iso", "GAAE01" },
                                             { a / "sub" / "lamp.iso", "GCCE01" }, { a / "tram" / "default.xbe", "12345678" },
                                             { b / "other.iso", "RBBE01" } };
    const std::vector<FoundGame> f = FoundGames_List({ a }, images, { a / "linux.iso", b / "x.iso" }, { a / "bad.iso" }, { a / "shut.iso", b / "shut.iso" }, games);
    const S want[] = { S::Ready, S::Ready, S::Installed, S::Copy, S::NoRecipe, S::Locked, S::Unreadable, S::Unknown };
    CHECK(f.size() == std::size(want));   // (nothing of Games2, though its name starts the same)
    if (f.size() != std::size(want)) return;
    for (size_t i = 0; i < f.size(); i++) CHECK(f[i].state == want[i]);
    CHECK(f[0].title == "Lamp" && f[1].title == "Moth" && f[3].file == a / "moth2.iso" && f[4].console == "Xbox");
    CHECK(FoundGames_List({ a / "" }, images, {}, {}, {}, games).size() == 5);   // (a folder written with a "/" at its end)
    CHECK(FoundGames_List({}, images, {}, {}, {}, games).empty());
    // a folder and one inside it, both searched: every file comes twice, and is listed once
    std::vector<FoundImage> twice = images;
    twice.insert(twice.end(), images.begin(), images.end());
    CHECK(FoundGames_List({ a, a / "sub" }, twice, { a / "linux.iso", a / "linux.iso" }, { a / "bad.iso", a / "bad.iso" }, { a / "shut.iso", a / "shut.iso" }, games).size() == f.size());
    // Wii discs that wait for the key file: the console and why, also without an ID or a recipe, not once installed
    std::vector<KnownGame> wii = games;
    wii.push_back({ "SMAE01", "Wren", "Wii", {}, true, false });
    wii.push_back({ "", "packed", "Wii", a / "packed.gcz", false, false });
    const std::vector<FoundGame> k = FoundGames_List({ a }, { { a / "moth.rvz", "RBBE01", "Wii" }, { a / "new.wbfs", "RZZE01", "Wii" },
                                                              { a / "packed.gcz", "", "Wii" }, { a / "wren.iso", "SMAE01", "Wii" } }, {}, {}, {}, wii);
    CHECK(k.size() == 4);
    for (size_t i = 0; i < k.size(); i++) CHECK(k[i].console == "Wii" && k[i].state == (i < 3 ? S::NeedsKey : S::Installed));
    CHECK(k.size() == 4 && k[0].file == a / "new.wbfs" && k[1].title == "Moth" && k[2].title == "packed");
    CHECK(k.size() == 4 && FoundGame_StateText(k[0]) == "Needs your Wii key file" && k[0].why.find("Key files...") != std::string::npos &&
          k[3].why.empty() && FoundGame_StateText(k[3]) == "Already installed");
    // another console's key: its own name
    const std::vector<FoundGame> v = FoundGames_List({ a }, { { a / "swift.bin", "", "Vita" } }, {}, {}, {}, {});
    CHECK(v.size() == 1 && v[0].console == "Vita" && FoundGame_StateText(v[0]) == "Needs your Vita key file" && v[0].why.find("Vita key file") != std::string::npos);
    // under a failed build: its log; without the key nothing was built, so where to add the key and no log that isn't there
    CHECK(FoundGame_BuildFailedHint(false, "x/y-build.log") == "Its log: x/y-build.log");
    CHECK(FoundGame_BuildFailedHint(true, "x/y-build.log").find("Key files...") != std::string::npos &&
          FoundGame_BuildFailedHint(true, "x/y-build.log").find("y-build.log") == std::string::npos);
    CHECK(!*FoundGame_Why(S::Ready) && *FoundGame_Why(S::Copy) && *FoundGame_Why(S::Locked) && *FoundGame_Why(S::Unknown));
    // a console that can't be played yet: named, with its own reason, once, before what isn't recognized; not from another folder
    const std::vector<FoundGame> n = FoundGames_List({ a }, {}, { a / "linux.iso", a / "own.3ds" }, {}, {}, {},
                                                     { { a / "own.3ds", "Nintendo 3DS", "Not yet." }, { b / "own.wux", "Wii U", "Not yet." } });
    CHECK(n.size() == 2 && n[0].file == a / "own.3ds" && n[0].console == "Nintendo 3DS" && n[0].why == "Not yet." &&
          FoundGame_StateText(n[0]) == "Not supported yet" && n[1].state == S::Unknown && n[1].console.empty());
    // the Android app's folders and files are addresses, not paths: the same rules hold
    const std::string games1 = "content://documents/tree/primary%3AGames", games2 = games1 + "2";
    const std::vector<FoundGame> u = FoundGames_List({ games1 }, { { games1 + "/document/primary%3AGames%2Fmoth.rvz", "RBBE01" },
                                                                   { games2 + "/document/primary%3AGames2%2Flamp.iso", "GCCE01" } },
                                                     { games1 + "/document/primary%3AGames%2Fx.iso" }, {}, {},
                                                     { { "RBBE01", "Moth", "Wii", games1 + "/document/primary%3AGames%2Fmoth.rvz", false, false } });
    CHECK(u.size() == 2 && u[0].state == S::Ready && u[1].state == S::Unknown);
}

// ---- a path in the progress window (runtime/platform/text_end.h)
static void TextEnds()
{
    const std::string path = "/home/someone/a folder/" + std::string(60, 'x') + "/the game";
    const std::string cut = Text_End(path, 49);
    CHECK(cut.size() == 49 && cut.substr(0, 3) == "..." && cut.ends_with("x/the game"));
    CHECK(Text_End("/short", 49) == "/short" && Text_End(std::string(49, 'a'), 49) == std::string(49, 'a') && Text_End(std::string(50, 'a'), 49) == "..." + std::string(46, 'a'));
    // letters of several bytes count as one, and none is cut in two
    CHECK(Text_End("\xE3\x82\xB2\xE3\x83\xBC\xE3\x83\xA0", 3) == "\xE3\x82\xB2\xE3\x83\xBC\xE3\x83\xA0");
    CHECK(Text_End("aaa\xE3\x82\xB2\xC3\xA9z", 5) == "...\xC3\xA9z" && Text_End("abcdef", 2) == ".." && Text_End("", 0).empty());
}

// ---- what a list says about a game (runtime/ui/game_status.h)
static void GameStatuses()
{
    GameInfo gc{}, own{}, x360{}, bk{};
    gc.console = "gc"; gc.id = "kite";
    own.console = "wii"; own.experimental = true;
    x360.console = "x360"; x360.program = "cores/x360/Tram";
    bk.console = "wii"; bk.id = "blackknight";
    GameStatus s = GameStatus_Installed(&gc, "GAAE01", true, false);
    CHECK(s.status == "Ready" && s.compat == "Functional" && s.ready && !s.experimental && !s.unplayable);
    s = GameStatus_Installed(&gc, "GAAE01", false, false);
    CHECK(s.status == "Not built yet" && s.compat == "Functional" && !s.ready);
    s = GameStatus_Installed(&own, "ZZZZ99", true, false);
    CHECK(s.status == "Ready" && s.compat == "Experimental" && s.experimental && !s.tested);
    s = GameStatus_Installed(&x360, "12345678", true, true);
    CHECK(s.status == "Update available" && s.compat == "In progress" && s.ready);
    CHECK(GameStatus_Installed(&x360, "12345678", false, true).status == "Not built yet");
    // half a library isn't "ready to play", though the file is there
    s = GameStatus_Installed(&gc, "GAAE01", true, false, true);
    CHECK(s.status == "Rebuild needed" && !s.ready);
    s = GameStatus_Installed(&x360, "12345678", true, true, true);
    CHECK(s.status == "Rebuild needed" && !s.ready);
#ifndef __APPLE__   // (library_check.h leaves its libraries to the system)
    {
        std::random_device random;
        const fs::path lib = fs::temp_directory_path() / ("recomparch_config_test_" + std::to_string(random()) + ".lib");
        CHECK(!GameStatus_LibraryDamaged(lib));   // (not there)
        fs::copy_file(ThisProgram(), lib);   // (a program is of the same format)
        fs::resize_file(lib, fs::file_size(lib) / 2);
        CHECK(GameStatus_LibraryDamaged(lib) && GameStatus_LibraryDamaged(lib));
        fs::copy_file(ThisProgram(), lib, fs::copy_options::overwrite_existing);   // (built again: looked at again)
        CHECK(!GameStatus_LibraryDamaged(lib));
        std::error_code ec;
        fs::remove(lib, ec);
    }
#endif
    CHECK(GameStatus_Installed(&bk, "RENE8P", false, false).compat == "Playable" && GameStatus_NotInstalled(&bk, "RENE8P").compat == "Playable");
    s = GameStatus_Installed(nullptr, "GAAE01", true, false);
    CHECK(s.status == "Unknown release" && s.compat.empty() && !s.ready);
    s = GameStatus_NotInstalled(&gc, "GAAE01");
    CHECK(s.status == "Not installed" && s.compat == "Functional" && !s.ready && !s.experimental);
    s = GameStatus_NotInstalled(nullptr, "ZZZZ99");
    CHECK(s.status == "Not installed" && s.compat == "Experimental" && s.experimental && !s.unplayable);
    s = GameStatus_NotInstalled(nullptr, "12345678");
    CHECK(s.status == "Not supported" && s.compat.empty() && s.unplayable && !s.experimental);
    CHECK(GameStatus_NotInstalled(&x360, "FRRUSA").compat == "In progress");
    // a disc without a recipe that we have played is Functional, one that only started stays Experimental
    int plays = 0, others = 0;
    for (char a = 'A'; a <= 'Z'; a++)
        for (char b = 'A'; b <= 'Z'; b++)
            for (const char* tail : { "E01", "P01", "E41", "E69", "E08" })
                for (char c : { 'G', 'R', 'S' })
                {
                    const std::string id = std::string{ c, a, b } + tail;
                    const TestedGame* t = TestedGames_Find(id);
                    if (!t) continue;
                    const bool good = t->status == TestedStatus::Plays;
                    (good ? plays : others)++;
                    s = GameStatus_NotInstalled(nullptr, id);
                    if ((s.compat == "Functional") != good || s.experimental == good || s.tested != t || GameStatus_TestedFunctional(id) != good)
                    {
                        printf("  %s\n", id.c_str());
                        CHECK(!"a tested game's compatibility");
                    }
                }
    printf("  tested games looked at: %d play, %d other\n", plays, others);
    CHECK(others > 0);
    CHECK(GameStatus_Console(&own, "GAAE01") == "wii" && GameStatus_Console(nullptr, "GAAE01") == "gc" &&
          GameStatus_Console(nullptr, "RAAE01") == "wii" && GameStatus_Console(nullptr, "SAAE01") == "wii" &&
          GameStatus_Console(nullptr, "12345678") == "xbox" && GameStatus_Console(nullptr, "").empty());
    CHECK(GameStatus_RunsWell("Playable") && GameStatus_RunsWell("Functional") && !GameStatus_RunsWell("In progress") &&
          !GameStatus_RunsWell("Experimental") && !GameStatus_RunsWell(""));
}

// ---- game files by contents and by descriptor (runtime/install/game_file.h). The files are made here:
// a few marks in zeros
static std::string KindOf(const std::vector<uint8_t>& f)
{
    const GameFileKind k = GameFile_KindOf(f.data(), std::min(f.size(), kGameFileStart), f.size());
    return k.console ? k.console : "";
}
static void Put32(std::vector<uint8_t>& f, size_t at, uint32_t v)
{
    for (int i = 0; i < 4; i++) f[at + i] = (uint8_t)(v >> (24 - 8 * i));
}
static std::vector<uint8_t> GameBoyFile(uint8_t color, int sizeByte)
{
    std::vector<uint8_t> f((size_t)0x8000 << sizeByte);
    for (int i = 0; i < 4; i++) f[0x134 + i] = "KITE"[i];
    f[0x143] = color;
    f[0x148] = (uint8_t)sizeByte;
    for (int i = 0x134; i <= 0x14C; i++) f[0x14D] = (uint8_t)(f[0x14D] - f[i] - 1);
    return f;
}
static void GameFiles(const fs::path& tmp)
{
    std::vector<uint8_t> gc(0x9000), wii(0x9000);
    Put32(gc, 0x1C, 0xC2339F3D);
    Put32(wii, 0x18, 0x5D1C9EA3);
    CHECK(KindOf(gc) == "gc" && KindOf(wii) == "wii");
    // the same discs in their containers
    for (const char* magic : { "RVZ\x01", "WIA\x01" })
        for (const auto* disc : { &gc, &wii })
        {
            std::vector<uint8_t> f(0x9000);
            std::copy(magic, magic + 4, f.begin());
            std::copy(disc->begin(), disc->begin() + 0x80, f.begin() + 0x58);
            CHECK(KindOf(f) == (disc == &gc ? "gc" : "wii"));
        }
    std::vector<uint8_t> ciso(0x10000);
    std::copy_n("CISO", 4, ciso.begin());
    std::copy(gc.begin(), gc.begin() + 0x80, ciso.begin() + 0x8000);
    CHECK(KindOf(ciso).empty());   // (its table says the first block isn't there)
    ciso[8] = 1;
    CHECK(KindOf(ciso) == "gc");
    std::vector<uint8_t> tgc(0x9000), wbfs(0x9000);
    Put32(tgc, 0, 0xAE0F38A2);
    std::copy_n("WBFS", 4, wbfs.begin());
    CHECK(KindOf(tgc) == "gc" && KindOf(wbfs) == "wii");
    // Game Boy: the checksum and the size have to fit; the Color's bit
    CHECK(KindOf(GameBoyFile(0, 0)) == "gb" && KindOf(GameBoyFile(0x80, 1)) == "gbc" && KindOf(GameBoyFile(0xC0, 5)) == "gbc");
    std::vector<uint8_t> bad = GameBoyFile(0, 0);
    bad[0x134]++;
    CHECK(KindOf(bad).empty());
    bad = GameBoyFile(0, 1);
    bad.resize(0x8000);   // (cut short)
    CHECK(KindOf(bad).empty());
    bad = GameBoyFile(0, 0);
    bad[0x148] = 0xFF;    // (no such size)
    CHECK(KindOf(bad).empty());
    // not games: nothing, a few bytes, zeros and other fillings of a cartridge's size, text
    CHECK(KindOf({}).empty() && KindOf({ 'R', 'V', 'Z', 1 }).empty() && KindOf(std::vector<uint8_t>(0x1F)).empty());
    for (int fill = 0; fill < 256; fill++)
        if (!KindOf(std::vector<uint8_t>(0x8000, (uint8_t)fill)).empty()) CHECK(!"a file of one byte is no game");
    // any start of a file, however short, is read within its bounds
    for (const auto* f : { &gc, &ciso, &tgc })
        for (size_t n = 0; n < 0x200; n++) KindOf(std::vector<uint8_t>(f->begin(), f->begin() + n));

    // an ordinary path has its own name
    const fs::path file = tmp / "Kite (World).gb";
    const std::vector<uint8_t> kite = GameBoyFile(0, 0);
    std::ofstream(file, std::ios::binary).write((const char*)kite.data(), (std::streamsize)kite.size());
    CHECK(GameFile_Name(file) == "Kite (World).gb" && GameFile_Descriptor(file) == -1 && GameFile_Size(file) == 0x8000);
    CHECK(GameFile_Kind(file).console && std::string(GameFile_Kind(file).console) == "gb");
    CHECK(!GameFile_Kind(tmp / "not there.gb").console && GameFile_Size(tmp / "not there.gb") == 0 && !GameFile_Open(tmp / "not there.gb"));
#ifndef _WIN32
    // an open file, as the Android app hands it over
    const int fd = open(file.c_str(), O_RDONLY);
    const fs::path opened = "/proc/self/fd/" + std::to_string(fd);
    CHECK(GameFile_Descriptor(opened) == fd && GameFile_Descriptor("/proc/self/fd/") == -1 && GameFile_Descriptor("/proc/self/fd/1x") == -1 &&
          GameFile_Descriptor("/proc/self/fd/99999999999999999999") == -1 && GameFile_Descriptor("/data/proc/self/fd/1") == -1);
    CHECK(GameFile_Name(opened).empty() && GameFile_Size(opened) == 0x8000);
    {
        GameFile_Named named(opened, "Kite (World).gb");
        CHECK(GameFile_Name(opened) == "Kite (World).gb" && GameFile_Name(opened).extension() == ".gb" &&
              GameFile_Name(opened).stem() == "Kite (World)");
    }
    CHECK(GameFile_Name(opened).empty());   // (the number is used again for another file)
    auto name = [&](const std::string& given) {
        GameFile_Named named(opened, given);
        const std::u8string u = GameFile_Name(opened).u8string();
        return std::string(u.begin(), u.end());
    };
    // names come from other apps: one plain file name is left of them
    CHECK(name("../../config.ini") == "config.ini" && name("a\\b.gb") == "b.gb" && name("a\tb\n.gb") == "a b .gb");
    CHECK(name("..").empty() && name("folder/").empty() && name("").empty());
    CHECK(name("\xE5\x87\xA7.gb") == "\xE5\x87\xA7.gb");
    std::string longName;
    for (int i = 0; i < 200; i++) longName += "\xE5\x87\xA7";
    const std::string cut = name(longName + ".gb");
    CHECK(cut.size() <= 255 && cut.size() > 240 && cut.substr(cut.size() - 3) == ".gb" && (cut.size() - 3) % 3 == 0);
    // its contents, wherever it was read to before, and also when it may not be opened again
    lseek(fd, 0x100, SEEK_SET);
    CHECK(GameFile_Kind(opened).console && std::string(GameFile_Kind(opened).console) == "gb");
    CHECK(lseek(fd, 0, SEEK_CUR) == 0x100);
    fs::permissions(file, fs::perms::none);
    if (FILE* again = fopen(opened.c_str(), "rb"))
    {
        printf("  (this user may open anything again: the refusal isn't tested)\n");
        fclose(again);
    }
    FILE* f = GameFile_Open(opened);
    CHECK(f != nullptr);
    char title[5] = {};
    CHECK(f && fseek(f, 0x134, SEEK_SET) == 0 && fread(title, 1, 4, f) == 4 && std::string(title) == "KITE");
    if (f) fclose(f);
    CHECK(GameFile_Kind(opened).console != nullptr && fcntl(fd, F_GETFD) != -1);   // (the app's own descriptor stays open)
    fs::permissions(file, fs::perms::owner_all);
    close(fd);
    CHECK(!GameFile_Kind(opened).console && !GameFile_Open(opened));
#endif
}

// ---- the credits as the hub shows them (runtime/credits.h)
static void CreditsText()
{
    const std::string text = "# Credits\n\nIntro with [a link](https://x.example).\n\n## First\n\n"
                             "- **[One](https://one.example)** by Somebody\n  (MIT): used for `this`\n  and [that](https://t.example).\n\n"
                             "  | Our file | Theirs | How |\n  |---|---|---|\n  | `a.cpp` | `b.cpp` | ported |\n"
                             "- Two: only a name\r\n\n## Second\n\n| Library | Used for | Licence |\n|---|---|---|\n"
                             "| [Three](https://three.example) by X | drawing | MIT |\n\nA paragraph with [Four\nand](https://four.example) and [Three](https://three.example).\n";
    const std::vector<CreditEntry> c = Credits_Parse(text);
    CHECK(c.size() == 5);
    if (c.size() != 5) return;
    CHECK(c[0].section == "First" && c[0].name == "One" && c[0].url == "https://one.example");
    CHECK(c[0].text == "by Somebody (MIT): used for this and that.");
    CHECK(c[1].name == "Two" && c[1].text == "only a name" && c[1].url.empty());
    // (linked further inside an entry, or in a paragraph: by name at the section's end, once each)
    CHECK(c[2].section == "First" && c[2].name == "that" && c[2].url == "https://t.example");
    CHECK(c[3].section == "Second" && c[3].name == "Three by X" && c[3].text == "drawing" && c[3].licence == "MIT" &&
          c[3].url == "https://three.example");
    CHECK(c[4].section == "Second" && c[4].name == "Four and" && c[4].url == "https://four.example");
    CHECK(Credits_Parse("").empty());
    // the real file: whoever must not be missing is there, with a link
    std::ifstream f(TEST_CREDITS_FILE, std::ios::binary);
    const std::vector<CreditEntry> real = Credits_Parse(std::string((std::istreambuf_iterator<char>(f)), {}));
    for (const char* name : { "Dolphin", "GameTDB", "Dear ImGui", "BlackKnightRecomp", "MAME", "Moira", "XenosRecomp" })
    {
        bool found = false;
        for (const CreditEntry& e : real) found |= e.name == name && !e.url.empty() && !e.text.empty();
        printf("%s credits: %s\n", found ? "PASS" : "FAIL", name);
        s_failed += !found;
    }
    CHECK(real.size() > 40);
}

// ---- a game keeps what was chosen for it, also while its console or the global settings happen to say the same
static void OwnLinesStay(const fs::path& tmp)
{
    const fs::path hub = tmp / "OwnLines", game = hub / "games" / "G", ini = hub / "config.ini", gi = game / "config.ini", ci = hub / "consoles" / "wii.ini";
    std::error_code ec;
    fs::create_directories(game, ec);
    fs::create_directories(hub / "consoles", ec);
    auto read = [](const fs::path& p) {
        std::ifstream f(p, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(f)), {});
    };
    std::ofstream(ini) << "[Video]\ninternal_scale = 1\n[System]\nsettings_version = 6\n";
    std::ofstream(gi) << "; game settings: only what differs from the global settings\n[Video]\ninternal_scale = 3\nbackend = vulkan\n"
                         "msaa = nonsense\n[System]\ngame_covers = true\n[x360]\nanisotropy = 4\n";
    auto useGame = [&] { Config_UseLayered(ini.string(), gi.string(), ci.string()); };
    auto useConsole = [&] { Config_UseConsole(ini.string(), ci.string()); };
    // the console gets the game's values, something else is saved for the game, the console goes back
    useConsole();
    g_config.internalScale = 3;
    g_config.gfxBackend = "vulkan";
    CHECK(Config_SetFamily("x360.anisotropy", "4") && Config_Save());
    useGame();
    CHECK(Config_IsGameOverride(&g_config.internalScale, sizeof(int)) && Config_IsGameOverride(&g_config.gfxBackend) &&
          Config_FamilyIsGameOverride("x360.anisotropy"));
    CHECK(!Config_IsGameOverride(&g_config.msaa, sizeof(int)) && !Config_IsGameOverride(&g_config.xboxScale, sizeof(int)));
    CHECK(Config_BelowIsConsoles(&g_config.internalScale, sizeof(int)));
    g_config.vsync = true;
    CHECK(Config_Save());
    std::string text = read(gi);
    CHECK(text.find("internal_scale = 3") != std::string::npos && text.find("backend = vulkan") != std::string::npos &&
          text.find("anisotropy = 4") != std::string::npos && text.find("vsync = true") != std::string::npos);
    CHECK(text.find("game_covers") == std::string::npos && text.find("xbox_scale") == std::string::npos);
    useConsole();
    Config_ResetToGlobal(&g_config.internalScale, sizeof(int));
    Config_ResetToGlobal(&g_config.gfxBackend);
    Config_FamilyResetToGlobal("x360.anisotropy");
    CHECK(read(ci).find("internal_scale") == std::string::npos && read(ci).find("backend") == std::string::npos &&
          read(ci).find("anisotropy") == std::string::npos);
    useGame();
    CHECK(g_config.internalScale == 3 && g_config.gfxBackend == "vulkan" && Config_Family(g_config, "x360.anisotropy") == "4");
    // the other way round: the global value chosen against the console's
    useConsole();
    g_config.internalScale = 2;
    CHECK(Config_Save());
    useGame();
    g_config.internalScale = 1;
    CHECK(Config_Save());
    useConsole();
    Config_ResetToGlobal(&g_config.internalScale, sizeof(int));   // (console and global: 1, as the game)
    useGame();
    CHECK(Config_IsGameOverride(&g_config.internalScale, sizeof(int)) && Config_Save());
    CHECK(read(gi).find("internal_scale = 1") != std::string::npos);
    // until it is put back; a line of several values: only the value that differs is marked
    Config_ResetToGlobal(&g_config.internalScale, sizeof(int));
    CHECK(!Config_IsGameOverride(&g_config.internalScale, sizeof(int)) && read(gi).find("internal_scale") == std::string::npos);
    g_config.crop[2] = 8;
    CHECK(Config_Save() && Config_IsGameOverride(&g_config.crop[2], sizeof(int)) && !Config_IsGameOverride(&g_config.crop[0], sizeof(int)));
    Config_ResetToGlobal(&g_config.crop[2], sizeof(int));
    CHECK(read(gi).find("crop_pixels") == std::string::npos);
    Config_Switch(ini.string());
}

// The sections of the consoles whose family is a library (install/library_consoles.h), with their rows' defaults or without. One that
// the hub hides has none
static std::string LibrarySections(bool rows)
{
    std::string s;
    for (size_t i = 0; const LibraryConsole* c = LibraryConsole_At(i); i++)
    {
        if (!c->settingCount || c->rom.unfinished) continue;
        s += std::string("[") + c->rom.family + "]" + (rows ? "\n" : "");
        for (uint32_t k = 0; rows && k < c->settingCount; k++)
        {
            const RaSetting& r = c->settings[k];
            const std::string def = r.type == RA_SETTING_BOOL ? (std::string(r.def) == "1" ? "true" : "false") : r.def;
            s += std::string(r.key) + " =" + (def.empty() ? "" : " " + def) + "\n";
        }
    }
    return s;
}

// ---- the table of consoles (runtime/consoles.h)
// (the switch that shows unfinished consoles: "1" on, "" off)
static void UnfinishedConsoles(const char* v)
{
#ifdef _WIN32
    _putenv_s("RECOMP_UNFINISHED_CONSOLES", v);
#else
    if (*v) setenv("RECOMP_UNFINISHED_CONSOLES", v, 1);
    else unsetenv("RECOMP_UNFINISHED_CONSOLES");
#endif
}

static void ConsoleTableOnce(bool unfinishedShown)
{
    const bool built[] = { AppInfo::kHasGameCube, AppInfo::kHasWii, AppInfo::kHasXbox360, AppInfo::kHasXbox, AppInfo::kHasGameBoy, AppInfo::kHasGameBoy,
                           AppInfo::kHasGba, AppInfo::kHasNes, AppInfo::kHasSnes, AppInfo::kHasGenesis, AppInfo::kHasVirtualBoy, AppInfo::kHasPlayStation,
                           AppInfo::kHasNds };
    const char* const ids[] = { "gc", "wii", "x360", "xbox", "gb", "gbc", "gba", "nes", "snes", "md", "vb", "ps1", "nds" };
    const char* const names[] = { "GameCube", "Wii", "Xbox 360", "Xbox", "Game Boy", "Game Boy Color", "Game Boy Advance", "NES", "SNES", "Genesis", "Virtual Boy", "PlayStation", "Nintendo DS" };
    size_t want = 0;
    // a hidden row gives way to the console's library once the hub shows that (consoles.cpp GivesWay): looked at below
    // (and where the program has no such row, the library is all there is of the console)
    const auto byLibrary = [&](int i) { const LibraryConsole* l = LibraryConsole_Find(ids[i]); return l && (!l->rom.unfinished || !built[i]); };
    for (int i = 0; i < (int)std::size(ids); i++)
    {
        if (byLibrary(i)) continue;
        want += built[i];
        const ConsoleInfo* c = Console_Find(ids[i]);
        // only this program's consoles, found by id and by name
        CHECK((c != nullptr) == built[i]);
        CHECK(c == Console_ByName(names[i]));
        CHECK(Console_Name(ids[i]) == (built[i] ? names[i] : ids[i]));
        // a console family's row leads to its settings rows, and the other way round (one family can have two
        // consoles: its rows name the first)
        const std::string first = c && !strcmp(c->id, "gbc") ? "gb" : ids[i];
        if (c && *c->family) CHECK(FamilySettings_ForId(c->family) && FamilySettings_ForConsole(first.c_str()) == FamilySettings_ForId(c->family));
    }
    // the consoles whose family is a library beside the program (install/library_consoles.h): from their own rows
    for (size_t i = 0; const LibraryConsole* l = LibraryConsole_At(i); i++)
    {
        const RomConsole& r = l->rom;
        // (hidden, with a row of its own in the table: that is the one the switch shows, looked at above)
        bool ownRow = false;
        for (int k = 0; k < (int)std::size(ids); k++) ownRow |= r.unfinished && built[k] && !strcmp(ids[k], r.console);
        if (ownRow) continue;
        const bool shown = unfinishedShown || !r.unfinished;
        const ConsoleInfo* c = Console_Find(r.console);
        want += shown;
        CHECK((c != nullptr) == shown && c == Console_ByName(r.name) && LibraryConsole_Find(r.console) == l);
        // (what the player needs no file for reaches the console's page)
        if (c) CHECK(*l->noSystemFiles ? c->noSystemFiles && !strcmp(c->noSystemFiles, l->noSystemFiles) : !c->noSystemFiles);
        CHECK(std::string(r.library).rfind("recomparch_", 0) == 0 && std::string(r.core).rfind("core_", 0) == 0 && *l->files);
        if (l->settingCount) CHECK(FamilySettings_ForConsole(r.console) == FamilySettings_ForId(r.family) && FamilySettings_ForId(r.family)->rows == l->settings);
    }
    CHECK(!LibraryConsole_Find("other") && !LibraryConsole_Find(nullptr));
    CHECK(Consoles_Count() == want);
    for (size_t i = 1; i < Consoles_Count(); i++) CHECK(std::string(Consoles_At(i - 1).name) < Consoles_At(i).name);
    size_t tables = 0;
    const FamilySettingsTable* t = FamilySettings_Tables(tables);
    for (size_t i = 0; i < tables; i++)
        if (const ConsoleInfo* c = Console_Find(t[i].console)) CHECK(std::string(c->name) == t[i].name);
    // the DS alone plays interpreted unless the player asks for more; the others' code is built
    for (size_t i = 0; i < tables; i++)
        if (const RaSetting* row = FamilySettings_Row(std::string(t[i].id) + ".compiled"))
            CHECK(std::string(row->def) == (!strcmp(t[i].id, "nds") ? "0" : "1"));
    CHECK(Console_Name(nullptr).empty() && Console_Name("other") == "other" && !Console_Find("other") && !Console_ByName(""));
    // the DS needs none of the player's system files, and its page says so in green; a console with a key file says
    // nothing of the kind (its page shows the key's state instead)
    if (const ConsoleInfo* ds = Console_Find("nds"))
        CHECK(!ds->needsKey && ds->noSystemFiles && std::string(ds->noSystemFiles).find("None needed") == 0 && !*ds->covers);
    // (a library console may have both: no system file, and a key file for its encrypted games, install/locked_games.h)
    if (const ConsoleInfo* psp = Console_Find("psp")) CHECK(psp->needsKey && psp->key == PlayerKey::Psp && psp->noSystemFiles);
    for (size_t i = 0; i < Consoles_Count(); i++)
        CHECK(!(Consoles_At(i).needsKey && Consoles_At(i).noSystemFiles) || LibraryConsole_Find(Consoles_At(i).id));
}

static void ConsoleTable()
{
    // both ways, then the switch as it was (the settings window shows a console's rows only for the table's consoles,
    // so an unfinished console's settings stay hidden with it)
    const char* was = getenv("RECOMP_UNFINISHED_CONSOLES");
    const std::string before = was ? was : "";
    UnfinishedConsoles("");
    ConsoleTableOnce(false);
    UnfinishedConsoles("1");
    ConsoleTableOnce(true);
    UnfinishedConsoles("0");   // (only "1" shows them, as in the hub's RomConsole_At)
    ConsoleTableOnce(false);
    UnfinishedConsoles(before.c_str());
}

static std::string FileText(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), {});
}

// ---- a line put back by its name, as the Android app does it: it leaves the file, also when it says the same as
// the value below it
static void ResetLine(const fs::path& tmp)
{
    const fs::path hub = tmp / "ResetLine", game = hub / "g";
    fs::create_directories(game);
    const std::string ini = (hub / "config.ini").string(), gi = (game / "config.ini").string();
    std::ofstream(ini, std::ios::binary) << "[Video]\nvsync = true\nanisotropy = 4\n[System]\nsettings_version = 6\n";
    std::ofstream(gi, std::ios::binary) << "; game settings: only what differs from the global settings\n[Video]\nvsync = true\nanisotropy = 8\nshow_fps = true\n";
    Config_UseLayered(ini, gi);
    CHECK(Config_IsGameOverride(&g_config.vsync, sizeof(bool)) && g_config.anisotropy == 8);
    CHECK(Config_ResetLine("[video]", "vsync") && Config_ResetLine("[Video]", "anisotropy") && !Config_ResetLine("[Video]", "no_such"));
    CHECK(!Config_IsGameOverride(&g_config.vsync, sizeof(bool)) && g_config.vsync && g_config.anisotropy == 4 && g_config.showFps);
    const std::string kept = FileText(gi);
    CHECK(kept.find("vsync") == std::string::npos && kept.find("anisotropy") == std::string::npos && kept.find("show_fps = true") != std::string::npos);
    Config_Switch(ini);
    CHECK(!Config_ResetLine("[Video]", "vsync"));   // (nothing below the global file)
}

// ---- three layers: global, console (Options > Consoles), game. The nearest wins; files from before
// there was a console layer mean what they meant.
static void ConsoleLayer(const fs::path& tmp)
{
    const fs::path hub = tmp / "ConsoleLayer", game = hub / "games" / "G", ini = hub / "config.ini", gi = game / "config.ini",
                   ci = hub / "consoles" / "wii.ini";
    std::error_code ec;
    fs::create_directories(game, ec);
    fs::create_directories(hub / "consoles", ec);
    const std::string globalText = "[Video]\ninternal_scale = 4\nvsync = true\n[System]\nsettings_version = 6\n";
    const std::string gameText = "; game settings: only what differs from the global settings\n[Video]\nanisotropy = 8\n"
                                 "[Mods]\non = Hat\n[Options]\nG.x = on\n[x360]\nanisotropy = 4\n";
    std::ofstream(ini, std::ios::binary) << globalText;
    std::ofstream(gi) << gameText;
    // 1. no console file: the same settings, marks and saved file as without the layer
    Config_UseLayered(ini.string(), gi.string());
    const std::string before = Config_Text(g_config);
    CHECK(Config_Save());
    const std::string savedBefore = FileText(gi);
    std::ofstream(gi, std::ios::trunc) << gameText;
    Config_Switch(ini.string());
    Config_UseLayered(ini.string(), gi.string(), ci.string());
    CHECK(Config_Text(g_config) == before);
    CHECK(Config_Text(Config_Below()) == Config_Text(Config_Global()));
    CHECK(Config_IsGameOverride(&g_config.anisotropy, sizeof(int)) && !Config_IsGameOverride(&g_config.internalScale, sizeof(int)));
    CHECK(!Config_BelowIsConsoles(&g_config.internalScale, sizeof(int)) && !Config_BelowIsConsoles(&g_config.gfxBackend));
    CHECK(Config_Save() && FileText(gi) == savedBefore);
    CHECK(!fs::exists(ci));   // (nothing was set for the console: no file)
    // 2. the console's page: starts at the global values, saves only what differs, no mods or options
    Config_UseConsole(ini.string(), ci.string());
    CHECK(Config_EditsConsole() && Config_Layered() && Config_Path() == ci.string());
    CHECK(g_config.internalScale == 4 && g_config.vsync && g_config.anisotropy == 1 && !fs::exists(ci));
    g_config.internalScale = 2;
    g_config.anisotropy = 2;
    g_config.gfxBackend = "vulkan";
    CHECK(Config_SetFamily("x360.anisotropy", "2"));
    CHECK(Config_IsGameOverride(&g_config.internalScale, sizeof(int)) && !Config_BelowIsConsoles(&g_config.internalScale, sizeof(int)));
    CHECK(Config_Save());
    const std::string own = FileText(ci);
    CHECK(own.find("internal_scale = 2") != std::string::npos && own.find("vsync") == std::string::npos &&
          own.find("[Mods]") == std::string::npos && own.find("[Options]") == std::string::npos && own.find("settings_version") == std::string::npos);
    CHECK(FileText(ini) == globalText);   // (the global file isn't touched)
    // 3. a game of it: its own over the console's over the global
    Config_UseLayered(ini.string(), gi.string(), ci.string());
    CHECK(!Config_EditsConsole() && g_config.internalScale == 2 && g_config.vsync && g_config.anisotropy == 8 && g_config.gfxBackend == "vulkan");
    CHECK(Config_Family(g_config, "x360.anisotropy") == "4" && Config_FamilyIsGameOverride("x360.anisotropy") &&
          Config_FamilyBelowIsConsoles("x360.anisotropy"));
    CHECK(Config_Global().internalScale == 4 && Config_Below().internalScale == 2);
    CHECK(!Config_IsGameOverride(&g_config.internalScale, sizeof(int)) && Config_BelowIsConsoles(&g_config.internalScale, sizeof(int)));
    CHECK(Config_BelowIsConsoles(&g_config.gfxBackend) && !Config_BelowIsConsoles(&g_config.vsync, sizeof(bool)));
    CHECK(g_config.mods.size() == 1 && g_config.gameOptions.count("G.x"));
    // the running game reads the same three files
    Config read;
    CHECK(Config_ReadInUse(read) && Config_Text(read) == Config_Text(g_config));
    // 4. back: to the console's value, and it leaves the game's file
    Config_ResetToGlobal(&g_config.anisotropy, sizeof(int));
    Config_FamilyResetToGlobal("x360.anisotropy");
    CHECK(g_config.anisotropy == 2 && Config_Family(g_config, "x360.anisotropy") == "2" && FileText(gi).find("anisotropy") == std::string::npos);
    // the global value chosen against the console's is the game's own, and stays
    g_config.internalScale = 4;
    CHECK(Config_Save() && FileText(gi).find("internal_scale = 4") != std::string::npos);
    Config_Switch(ini.string());
    CHECK(g_config.internalScale == 4 && g_config.anisotropy == 1 && !Config_Layered());
    Config_UseLayered(ini.string(), gi.string(), ci.string());
    CHECK(g_config.internalScale == 4 && Config_IsGameOverride(&g_config.internalScale, sizeof(int)));
    // the hub's own settings reach neither file
    Config_ChangeGlobal([](Config& c) { c.consoleList = false; });
    CHECK(FileText(gi).find("console_list") == std::string::npos && FileText(ci) == own && !Config_Below().consoleList);
    // 5. the console's page again: back to the global value
    Config_UseConsole(ini.string(), ci.string());
    CHECK(g_config.internalScale == 2 && g_config.mods.empty() && g_config.gameOptions.empty());
    Config_ResetToGlobal(&g_config.internalScale, sizeof(int));
    CHECK(g_config.internalScale == 4 && FileText(ci).find("internal_scale") == std::string::npos);
    // a file without the first line (empty, or written by hand) is read as it stands: opening the page
    // writes nothing, least of all the shader mode an old full copy of the settings would be moved to
    for (const char* text : { "", "[Video]\nanisotropy = 8\n" })
    {
        std::ofstream(ini, std::ios::binary | std::ios::trunc) << globalText << "[Video]\nshader_mode = specialized\n";
        std::ofstream(ci, std::ios::binary | std::ios::trunc) << text;
        Config_Switch(ini.string());
        Config_UseConsole(ini.string(), ci.string());
        CHECK(g_config.shaderMode == 0 && g_config.anisotropy == (*text ? 8 : 1) && g_config.internalScale == 4);
        CHECK(FileText(ci) == text);
        // the game that was played last isn't the console's: only the change is saved
        g_config.dataDir = (hub / "games" / "G" / "game" / "AAAE01").string();
        g_config.isoPath = (hub / "a.iso").string();
        g_config.vsync = false;
        CHECK(Config_Save());
        const std::string saved = FileText(ci);
        CHECK(saved.find("vsync = false") != std::string::npos && saved.find("[Paths]") == std::string::npos &&
              saved.find("shader_mode") == std::string::npos);
        CHECK((saved.find("anisotropy = 8") != std::string::npos) == (*text != 0));
    }
    // (nor when an earlier version wrote it there)
    std::ofstream(ci, std::ios::binary | std::ios::trunc) << "; game settings: x\n[Paths]\ndata = old\niso = old.iso\n";
    Config_UseLayered(ini.string(), gi.string(), ci.string());
    CHECK(Config_Below().dataDir == Config_Global().dataDir && Config_Below().isoPath == Config_Global().isoPath);
    std::ofstream(ini, std::ios::binary | std::ios::trunc) << globalText;
    Config_Switch(ini.string());
    // what isn't a console's is ignored in its file
    std::ofstream(ci, std::ios::trunc) << "; game settings: x\n[System]\nsettings_version = 1\n[Mods]\non = No\n[Options]\nG.y = on\n";
    Config_UseLayered(ini.string(), gi.string(), ci.string());
    CHECK(g_config.settingsVersion == 6 && g_config.mods.size() == 1 && !g_config.gameOptions.count("G.y"));
    Config_Switch(ini.string());
}

// Every member of two Configs equal; the names of the ones that differ go to out
static bool SameConfig(const Config& x, const Config& y, std::string& out)
{
    out.clear();
#define SAME(m) if (!(x.m == y.m)) out += #m " "
#define SAME_ARR(m, n) for (int i_ = 0; i_ < (n); i_++) if (!(x.m[i_] == y.m[i_])) { out += #m " "; break; }
    SAME(frameRate); SAME(internalScale); SAME(xboxScale); SAME(windowWidth); SAME(windowHeight);
    SAME(fullscreen); SAME(renderToMain); SAME(vsync); SAME(keepOnTop); SAME(mouseCursor);
    SAME(aspectRatio); SAME(customAspectW); SAME(customAspectH); SAME(autoAdjustWindow); SAME(showFps);
    SAME(showGxStats); SAME(cropCustom); SAME_ARR(crop, 4); SAME(widescreen); SAME(widescreenHack);
    SAME(anisotropy); SAME(textureFilter); SAME(disableFog); SAME(perPixelLighting); SAME(msaa); SAME(ssaa);
    SAME(postProcessingShader); SAME(correctColorSpace); SAME(gameColorSpace); SAME(correctGamma);
    SAME(gameGamma); SAME(sdrDisplayGammaSRGB); SAME(sdrDisplayCustomGamma); SAME(freeLook);
    SAME(freeLookControl); SAME(graphicsMods); SAME(stereoMode); SAME(stereoDepth); SAME(stereoConvergence);
    SAME(stereoSwapEyes); SAME(gcSlotA); SAME(gcSlotB); SAME(usbSkylanderPortal); SAME(usbInfinityBase);
    SAME(usbWiiSpeak); SAME(wiiSpeakMuted); SAME(wiiSpeakVolume); SAME_ARR(usbLogitechMic, 4);
    SAME_ARR(logitechMicMuted, 4); SAME_ARR(logitechMicVolume, 4); SAME(usbPassthroughDevices);
    SAME(usbDisguisePlayStation); SAME(arbitraryMipmaps); SAME(scaledEfbCopies); SAME(shaderMode);
    SAME(gfxBackend); SAME(gpuThread); SAME(efbCopies); SAME(texturePack); SAME(texturePackDir);
    SAME(language); SAME(pauseOnFocusLoss); SAME(fullyNative); SAME(emulationSpeed); SAME(fastForwardSpeed);
    SAME(volume); SAME(dumpTextures); SAME(settingsVersion); SAME(checkUpdates); SAME(gameCovers); SAME(consoleList);
    SAME(rumble); SAME(rumbleStrength); SAME(remoteSpeaker); SAME(wiimoteScan); SAME(dsuEnabled); SAME(dsuServers);
    SAME_ARR(controllerType, 4); SAME_ARR(wiimoteType, 4); SAME_ARR(padProfile, 4); SAME_ARR(wiimoteProfile, 4);
    SAME_ARR(xboxProfile, 4); SAME_ARR(bind, 12); SAME_ARR(keys, 21); SAME(gameOptions); SAME(dataDir);
    SAME(isoPath); SAME(modsDir); SAME(gbaBios); SAME_ARR(gbaRom, 4);
    // mods: folder and on/off, in order
    if (x.mods.size() != y.mods.size()) out += "mods ";
    else
        for (size_t i = 0; i < x.mods.size(); i++)
            if (x.mods[i].folder != y.mods[i].folder || x.mods[i].enabled != y.mods[i].enabled) { out += "mods "; break; }
#undef SAME
#undef SAME_ARR
    return out.empty();
}

// A Config with every setting away from its default (and inside its valid range)
static fs::path s_outside;   // a folder outside the config.ini folder in use (absolute on every OS)
static Config Unusual()
{
    Config c;
    c.frameRate = 60; c.internalScale = 5; c.xboxScale = 3; c.windowWidth = 1600; c.windowHeight = 900;
    c.fullscreen = true; c.renderToMain = false; c.vsync = true; c.keepOnTop = true; c.mouseCursor = 2;
    c.aspectRatio = 4; c.customAspectW = 32; c.customAspectH = 10; c.autoAdjustWindow = true; c.showFps = true;
    c.showGxStats = true; c.cropCustom = true; c.crop[0] = 1; c.crop[1] = 2; c.crop[2] = 3; c.crop[3] = 200;
    c.widescreen = false; c.widescreenHack = true; c.anisotropy = 16; c.textureFilter = 2; c.disableFog = true;
    c.perPixelLighting = true; c.msaa = 4; c.ssaa = true; c.postProcessingShader = "crt_lottes_fast";
    c.correctColorSpace = true; c.gameColorSpace = 2; c.correctGamma = true; c.gameGamma = 2.6f;
    c.sdrDisplayGammaSRGB = false; c.sdrDisplayCustomGamma = 2.4f; c.freeLook = true; c.freeLookControl = 2;
    c.graphicsMods = true; c.stereoMode = 4; c.stereoDepth = 77; c.stereoConvergence = 999; c.stereoSwapEyes = true;
    c.gcSlotA = 2; c.gcSlotB = 1; c.usbSkylanderPortal = true; c.usbInfinityBase = true; c.usbWiiSpeak = true;
    c.wiiSpeakMuted = true; c.wiiSpeakVolume = -50;
    for (int i = 0; i < 4; i++) { c.usbLogitechMic[i] = i & 1; c.logitechMicMuted[i] = !(i & 1); c.logitechMicVolume[i] = 10 * i - 15; }
    c.usbPassthroughDevices = "057e:0306, 1430:0150"; c.usbDisguisePlayStation = false; c.arbitraryMipmaps = 2;
    c.scaledEfbCopies = 1; c.shaderMode = 3; c.gfxBackend = "vulkan"; c.gpuThread = false; c.efbCopies = 2;
    c.texturePack = false; c.texturePackDir = "D:/packs"; c.language = 6; c.pauseOnFocusLoss = true;
    c.fullyNative = true; c.emulationSpeed = 250; c.fastForwardSpeed = 1000; c.volume = 0; c.dumpTextures = true;
    c.settingsVersion = 9; c.checkUpdates = false; c.gameCovers = false; c.consoleList = false; c.rumble = false; c.rumbleStrength = 40; c.remoteSpeaker = false;
    c.wiimoteScan = true; c.dsuEnabled = true; c.dsuServers = "10.0.0.2:26760;10.0.0.3:26761";
    const int pads[4] = { 1, 5, 6, 7 }, remotes[4] = { 2, 3, 4, 0 };
    for (int i = 0; i < 4; i++)
    {
        c.controllerType[i] = pads[i];
        c.wiimoteType[i] = remotes[i];
        c.padProfile[i] = "pad " + std::to_string(i);
        c.wiimoteProfile[i] = "remote " + std::to_string(i);
        c.xboxProfile[i] = i == 2 ? "" : "xbox " + std::to_string(i);
    }
    const char* const buttons[12] = { "B", "A", "Y", "X", "LB", "RB", "BACK", "START", "UP", "DOWN", "LT", "NONE" };
    for (int i = 0; i < 12; i++) c.bind[i] = buttons[i];
    for (int i = 0; i < 21; i++) c.keys[i] = i % 3 ? "F" + std::to_string(i % 12 + 1) : "NUMPAD" + std::to_string(i % 10) + ", MOUSE3";
    c.mods = { { "Big Mod", false }, { "Small", true }, { "z", true } };
    c.gameOptions["GALE01.ucf"] = true;
    c.gameOptions["RMCE01.option_x"] = false;
    // (absolute paths outside the folder of the config.ini in use are kept as they are)
    c.dataDir = (s_outside / "game" / "RMCE01").string();
    c.isoPath = (s_outside / "disc.iso").string();
    c.modsDir = (s_outside / "mods").string();
    c.gbaBios = (s_outside / "gba" / "bios.bin").string();
    c.gbaRom[0] = (s_outside / "gba" / "a.gba").string(); c.gbaRom[3] = (s_outside / "gba" / "d.gba").string();
    return c;
}

// The [Video] etc. value of "key" in text (first match in that section); "<missing>" when absent
static std::string TextValue(const std::string& text, const std::string& section, const std::string& key)
{
    std::istringstream ss(text);
    std::string line, sec;
    while (std::getline(ss, line))
    {
        if (!line.empty() && line[0] == '[') sec = line;
        else if (sec == section && line.rfind(key + " = ", 0) == 0) return line.substr(key.size() + 3);
    }
    return "<missing>";
}

// Parse one section's lines into a copy of start
static Config Parsed(const std::string& text, const Config& start = Config{})
{
    Config c = start;
    Config_ParseText(text, c);
    return c;
}

static void RoundTrips(const fs::path& tmp)
{
    std::string diff;
    // a config.ini in use in its own folder; the paths of Unusual() lie outside it
    fs::create_directories(tmp / "RoundTrip");
    s_outside = fs::weakly_canonical(tmp) / "Elsewhere";
    g_config = Config{};
    Config_Switch((tmp / "RoundTrip" / "config.ini").string());
    // 1. defaults -> text -> a Config with every setting changed: back to the defaults (the text
    //    sets every member)
    {
        Config d;
        Config back = Parsed(Config_Text(d), Unusual());
        back.mods.clear();   // ([Mods] adds to a list: the defaults have none)
        back.gameOptions.clear();
        bool ok = SameConfig(back, d, diff);
        CHECK(ok);
        if (!ok) printf("  differ: %s\n", diff.c_str());
    }
    // 2. every setting changed -> text -> defaults: the same settings
    {
        Config u = Unusual();
        bool ok = SameConfig(Parsed(Config_Text(u)), u, diff);
        CHECK(ok);
        if (!ok) printf("  differ: %s\n", diff.c_str());
        // and the text is stable: written again it is the same
        CHECK(Config_Text(Parsed(Config_Text(u))) == Config_Text(u));
    }
    // 3. line format: sections in order, "key = value" lines, comments with ';'
    {
        std::string t = Config_Text(Unusual());
        std::istringstream ss(t);
        std::string line, order;
        bool shapeOk = true;
        while (std::getline(ss, line))
        {
            char first = line.empty() ? ';' : line.front();   // (blank lines count as comments here)
            if (first == ';') continue;
            if (first == '[')
            {
                order += line;
                continue;
            }
            size_t eq = line.find(" = ");
            if (eq == std::string::npos || eq == 0 || line[eq - 1] == ' ' || line.find('=') != eq + 1) shapeOk = false;
        }
        CHECK(shapeOk);
        CHECK(order == std::string("[Video][System][Input][Keyboard][Mods][Options][Paths][GBA]") +
                           (AppInfo::kHasXbox360 ? "[x360]" : "") + (AppInfo::kHasXbox ? "[xbox]" : "") +
                           (AppInfo::kHasGameBoy ? "[gb]" : "") + (AppInfo::kHasGba ? "[advance]" : "") + (AppInfo::kHasNes ? "[nes]" : "") + (AppInfo::kHasSnes ? "[snes]" : "") + (AppInfo::kHasGenesis ? "[md]" : "") + (AppInfo::kHasVirtualBoy ? "[vb]" : "") +
                           (AppInfo::kHasPlayStation ? "[ps1]" : "") + (AppInfo::kHasNds ? "[nds]" : "") + LibrarySections(false));
        CHECK(t.find('\r') == std::string::npos);
        CHECK(TextValue(t, "[Video]", "frame_rate") == "60");
        CHECK(TextValue(t, "[Video]", "custom_aspect_ratio") == "32:10");
        CHECK(TextValue(t, "[Video]", "crop_pixels") == "1, 2, 3, 200");
        CHECK(TextValue(t, "[Video]", "aspect_ratio") == "custom");
        CHECK(TextValue(t, "[Video]", "game_gamma") == "2.6");
        CHECK(TextValue(t, "[Video]", "shader_mode") == "ubershaders");
        CHECK(TextValue(t, "[Video]", "backend") == "vulkan");
        CHECK(TextValue(t, "[Video]", "fullscreen") == "true");
        CHECK(TextValue(t, "[System]", "language") == "dutch");
        CHECK(TextValue(t, "[System]", "gc_slot_a") == "microphone");
        CHECK(TextValue(t, "[System]", "logitech_mic4_volume") == "15");
        CHECK(TextValue(t, "[Input]", "controller2") == "gc_adapter");
        CHECK(TextValue(t, "[Input]", "wiimote2") == "realwiiremote");
        CHECK(TextValue(t, "[Input]", "jump") == "B");
        CHECK(TextValue(t, "[Keyboard]", "move_right") == Unusual().keys[20]);
        CHECK(TextValue(t, "[Mods]", "off") == "Big Mod");
        CHECK(TextValue(t, "[Options]", "GALE01.ucf") == "on");
        CHECK(TextValue(t, "[Options]", "RMCE01.option_x") == "off");
        Config d;
        std::string td = Config_Text(d);
        CHECK(TextValue(td, "[Video]", "backend") == "auto");
        CHECK(TextValue(td, "[Input]", "dsu_servers") == "127.0.0.1:26760");
        CHECK(TextValue(td, "[Keyboard]", "slash") == "J, MOUSE1");
        // out-of-range values are written as the nearest valid name
        d.aspectRatio = 99; d.controllerType[0] = -3; d.language = 40;
        td = Config_Text(d);
        CHECK(TextValue(td, "[Video]", "aspect_ratio") == "custom");
        CHECK(TextValue(td, "[Input]", "controller1") == "auto");
        CHECK(TextValue(td, "[System]", "language") == "dutch");
    }
    // 4. the read rules of single keys
    {
        CHECK(Parsed("[Video]\nframe_rate = 45\n").frameRate == 30);
        CHECK(Parsed("[Video]\nframe_rate = 61\n").frameRate == 60);
        CHECK(Parsed("[Video]\ninternal_scale = 0\n").internalScale == 1);
        CHECK(Parsed("[Video]\ninternal_scale = 12\n").internalScale == 8);
        CHECK(Parsed("[Video]\nxbox_scale = 9\n").xboxScale == 4);
        CHECK(Parsed("[Video]\nwindow_width = 100\nwindow_height = 5\n").windowWidth == 320);
        CHECK(Parsed("[Video]\nwindow_height = 5\n").windowHeight == 240);
        CHECK(Parsed("[Video]\nmsaa = 3\n").msaa == 2);
        CHECK(Parsed("[Video]\nmsaa = 7\n").msaa == 4);
        CHECK(Parsed("[Video]\nmsaa = 64\n").msaa == 8);
        CHECK(Parsed("[Video]\nmsaa = x\n").msaa == 1);
        CHECK(Parsed("[Video]\nanisotropy = 0\n").anisotropy == 1);
        CHECK(Parsed("[Video]\nanisotropy = 99\n").anisotropy == 16);
        Config a = Parsed("[Video]\ncustom_aspect_ratio = 0:9\n");
        CHECK(a.customAspectW == 21 && a.customAspectH == 9);
        a = Parsed("[Video]\ncustom_aspect_ratio = 2000:3\n");
        CHECK(a.customAspectW == 1000 && a.customAspectH == 3);
        Config cp = Parsed("[Video]\ncrop_pixels = 1,2 , 3,  300\n");
        CHECK(cp.crop[0] == 1 && cp.crop[1] == 2 && cp.crop[2] == 3 && cp.crop[3] == 200);
        Config start;
        start.crop[0] = 9;
        CHECK(Parsed("[Video]\ncrop_pixels = 1, 2, 3\n", start).crop[0] == 9);
        CHECK(Parsed("[Video]\ngame_gamma = abc\n").gameGamma == 1.0f);
        CHECK(Parsed("[Video]\ngame_gamma = 9\n").gameGamma == 4.0f);
        CHECK(Parsed("[Video]\nsdr_display_custom_gamma = 0.5\n").sdrDisplayCustomGamma == 1.0f);
        CHECK(Parsed("[Video]\nstereo_depth = 101\nstereo_convergence = -4\n").stereoDepth == 100);
        CHECK(Parsed("[Video]\nstereo_convergence = -4\n").stereoConvergence == 0);
        // names: any case; an unknown name gives the fallback, not the old value
        start = Config{};
        start.mouseCursor = 2;
        CHECK(Parsed("[Video]\nmouse_cursor = ALWAYS\n").mouseCursor == 1);
        CHECK(Parsed("[Video]\nmouse_cursor = sometimes\n", start).mouseCursor == 0);
        start.gcSlotA = 0;
        CHECK(Parsed("[System]\ngc_slot_a = floppy\n", start).gcSlotA == 1);
        CHECK(Parsed("[System]\ngc_slot_b = Microphone\n").gcSlotB == 2);
        CHECK(Parsed("[Video]\nefb_copies = RAM\n").efbCopies == 1);
        CHECK(Parsed("[Video]\ntexture_filtering = Linear\n").textureFilter == 2);
        CHECK(Parsed("[Video]\nstereo_mode = top-and-bottom\n").stereoMode == 2);
        CHECK(Parsed("[Video]\nfree_look_control = first-person\n").freeLookControl == 1);
        CHECK(Parsed("[Video]\ngame_color_space = NTSC-J\n").gameColorSpace == 1);
        CHECK(Parsed("[Video]\nscaled_efb_copies = off\narbitrary_mipmap_detection = on\n").scaledEfbCopies == 2);
        CHECK(Parsed("[Video]\narbitrary_mipmap_detection = on\n").arbitraryMipmaps == 1);
        // shader_mode: exact names only; an unknown one keeps the old value; the old key async_shaders
        start = Config{};
        start.shaderMode = 1;
        CHECK(Parsed("[Video]\nshader_mode = hybrid\n", start).shaderMode == 2);
        CHECK(Parsed("[Video]\nshader_mode = Hybrid\n", start).shaderMode == 1);
        CHECK(Parsed("[Video]\nasync_shaders = false\n", start).shaderMode == 0);
        CHECK(Parsed("[Video]\nasync_shaders = true\n", start).shaderMode == 1);
        // backend: lower-cased, empty is auto
        CHECK(Parsed("[Video]\nbackend = Vulkan\n").gfxBackend == "vulkan");
        start.gfxBackend = "d3d11";
        CHECK(Parsed("[Video]\nbackend =\n", start).gfxBackend == "auto");
        // bools
        CHECK(Parsed("[Video]\nvsync = YES\n").vsync);
        CHECK(Parsed("[Video]\nvsync = 1\n").vsync);
        CHECK(Parsed("[Video]\nvsync = On\n").vsync);
        start.vsync = true;
        CHECK(!Parsed("[Video]\nvsync = maybe\n", start).vsync);
        // language: a name, a number, or english with a warning
        CHECK(Parsed("[System]\nlanguage = German\n").language == 2);
        CHECK(Parsed("[System]\nlanguage = 3\n").language == 3);
        CHECK(Parsed("[System]\nlanguage = 9\n").language == 6);
        start.language = 0;
        CHECK(Parsed("[System]\nlanguage = klingon\n", start).language == 1);
        // [System] ranges
        CHECK(Parsed("[System]\nemulation_speed = 5\n").emulationSpeed == 10);
        CHECK(Parsed("[System]\nfast_forward_speed = 5000\n").fastForwardSpeed == 1000);
        CHECK(Parsed("[System]\nvolume = 150\n").volume == 100);
        CHECK(Parsed("[System]\nwii_speak_volume = -90\n").wiiSpeakVolume == -50);
        CHECK(Parsed("[System]\nlogitech_mic3_volume = 70\n").logitechMicVolume[2] == 50);
        CHECK(Parsed("[System]\nemulate_logitech_mic2 = true\n").usbLogitechMic[1]);
        CHECK(Parsed("[System]\nlogitech_mic4_muted = true\n").logitechMicMuted[3]);
        CHECK(Parsed("[System]\nsettings_version = 7\n").settingsVersion == 7);
        CHECK(Parsed("[System]\nrecompiled_sound = off\n").settingsVersion == Config{}.settingsVersion);
        // controllers: an old Wii Remote value in controllerN moves to wiimoteN
        Config w = Parsed("[Input]\ncontroller2 = realwiiremote\n");
        CHECK(w.wiimoteType[1] == 3 && w.controllerType[1] == 0);
        w = Parsed("[Input]\ncontroller1 = gba_emu\nwiimote1 = none\n");
        CHECK(w.controllerType[0] == 7 && w.wiimoteType[0] == 4);
        start = Config{};
        start.controllerType[0] = 5;
        start.wiimoteType[0] = 3;
        w = Parsed("[Input]\ncontroller1 = GameCube\nwiimote1 = gamecube\n", start);
        CHECK(w.controllerType[0] == 5 && w.wiimoteType[0] == 3);   // (case sensitive; gamecube is no Wii Remote kind)
        // sections and keys in any case, '#' comments, CRLF, a value holding '=', a section without ']'
        Config m = Parsed("# comment\r\n[VIDEO]\r\n  Frame_Rate =  60  \r\n[Input]\r\ndsu_servers = a=b;c\r\n[Paths\r\ndata = x\r\n");
        CHECK(m.frameRate == 60);
        CHECK(m.dsuServers == "a=b;c");
        // ("[Paths" without its ']' is the section "paths": data = x is read there, relative to
        // the folder of the config.ini in use)
        CHECK(SamePath(m.dataDir, tmp / "RoundTrip" / "x"));
        // [Mods] adds to the list; [Options] keeps the key's case
        start = Config{};
        start.mods = { { "first", true } };
        Config md = Parsed("[mods]\nON = second\noff = third\nmaybe = fourth\non =\n", start);
        const ModSetting expectMods[] = { { "first", true }, { "second", true }, { "third", false } };
        bool modsOk = md.mods.size() == std::size(expectMods);
        for (size_t i = 0; modsOk && i < md.mods.size(); i++)
            modsOk = md.mods[i].folder == expectMods[i].folder && md.mods[i].enabled == expectMods[i].enabled;
        CHECK(modsOk);
        Config op = Parsed("[Options]\nGALE01.Ucf = yes\n");
        auto opt = op.gameOptions.find("GALE01.Ucf");
        CHECK(opt != op.gameOptions.end() && opt->second);
        // lines before any section and unknown keys change nothing
        bool same = SameConfig(Parsed("frame_rate = 60\n[Video]\nno_such_key = 1\n[Nowhere]\nvsync = true\n"), Config{}, diff);
        CHECK(same);
    }
    // 5. Config_ReadInUse leaves g_config alone and starts from the defaults
    {
        fs::path dir = tmp / "ReadInUse";
        fs::create_directories(dir);
        std::ofstream(dir / "config.ini") << "[Video]\nframe_rate = 60\n";
        g_config = Config{};
        Config_Switch((dir / "config.ini").string());
        g_config.vsync = true;   // (changed in memory, not saved)
        Config other = Unusual();
        CHECK(Config_ReadInUse(other));
        CHECK(other.frameRate == 60 && !other.vsync && other.internalScale == Config{}.internalScale);
        CHECK(g_config.vsync);
        // Config_SetDataIn changes only another file's data line
        fs::path second = tmp / "SetDataIn";
        fs::create_directories(second / "game" / "X");
        std::ofstream(second / "config.ini") << "[Video]\nframe_rate = 60\nvsync = true\n";
        CHECK(Config_SetDataIn((second / "config.ini").string(), (second / "game" / "X").string()));
        CHECK(Config_Path() == (dir / "config.ini").string() && g_config.vsync);
        CHECK(PathsValue(second / "config.ini", "data") == "game/X");
        std::ifstream f(second / "config.ini");
        std::string text((std::istreambuf_iterator<char>(f)), {});
        CHECK(Parsed(text).vsync && Parsed(text).frameRate == 60);
    }
    // 6. a hidden run: nothing real connected, never saved
    {
        fs::path dir = tmp / "Hidden";
        fs::create_directories(dir);
        std::string orig = "[Video]\nfullscreen = true\nkeep_window_on_top = true\n[Input]\ncontroller1 = gamecube\nwiimote2 = realwiiremote\nwiimote_scan = true\ndsu_enabled = true\n";
        std::ofstream(dir / "config.ini") << orig;
        g_hiddenRun = true;
        g_config = Config{};
        Config_Load((dir / "config.ini").string());
        CHECK(!g_config.fullscreen && !g_config.keepOnTop && !g_config.wiimoteScan && !g_config.dsuEnabled);
        CHECK(g_config.controllerType[0] == 0 && g_config.wiimoteType[1] == 0);
        CHECK(!Config_Save());
        g_hiddenRun = false;
        std::ifstream f(dir / "config.ini");
        std::string text((std::istreambuf_iterator<char>(f)), {});
        CHECK(text == orig);   // (not even the settings version was written)
    }
    // 7. a layered game file starts with the marker line older files are recognised by
    {
        fs::path hub = tmp / "MarkHub", game = hub / "games" / "G";
        fs::create_directories(game);
        g_config = Config{};
        Config_Switch((hub / "config.ini").string());
        Config_UseLayered((hub / "config.ini").string(), (game / "config.ini").string());
        g_config.volume = 40;
        CHECK(Config_Save());
        std::ifstream f(game / "config.ini");
        std::string first;
        std::getline(f, first);
        CHECK(first == "; game settings: only what differs from the global settings");
        f.close();
        Config_Switch((hub / "config.ini").string());
        g_config = Config{};
        Config_UseLayered((hub / "config.ini").string(), (game / "config.ini").string());
        CHECK(g_config.volume == 40 && Config_Global().volume == 100);
        Config_Switch((hub / "config.ini").string());
    }
}

// ---- rules no earlier check pinned (found by the B6 review's mutation run, b6b4-h): each check
// fails when the rule is changed. All are the old config.cpp's rules, except the last block's
// Config_ReadInUse check, which pins the accepted difference D1 of B6.
static void UnpinnedRules(const fs::path& tmp)
{
    // the top ends of two ranges (the bottom ends are checked above)
    CHECK(Parsed("[System]\nemulation_speed = 5000\n").emulationSpeed == 1000);
    CHECK(Parsed("[System]\nwii_speak_volume = 90\n").wiiSpeakVolume == 50);
    // an old Wii Remote value in controllerN also puts that port back to auto, whatever it was
    {
        Config start;
        start.controllerType[0] = 1;
        Config w = Parsed("[Input]\ncontroller1 = wiiremote\n", start);
        CHECK(w.controllerType[0] == 0 && w.wiimoteType[0] == 2);
    }
    // a '#' line is a comment in every section, also when it holds '=' ([Options] keeps any key)
    CHECK(Parsed("[Options]\n# GALE01.x = on\n").gameOptions.empty());
    // settings_version 4 (hybrid is the default): a file from before it that holds hybrid stays
    // hybrid and is brought to the current version (5)
    {
        fs::path dir = tmp / "Version2";
        fs::create_directories(dir);
        std::ofstream(dir / "config.ini") << "[Video]\nshader_mode = hybrid\n[System]\nsettings_version = 2\n";
        g_config = Config{};
        Config_Switch((dir / "config.ini").string());
        CHECK(g_config.shaderMode == 2 && g_config.settingsVersion == 6);
        std::ifstream f(dir / "config.ini");
        std::string text((std::istreambuf_iterator<char>(f)), {});
        CHECK(text.find("settings_version = 6") != std::string::npos);
    }
    // the other modes were always a choice: skip and exclusive ubershaders stay, at any old version
    for (int version : { 0, 2, 3 })
        for (const char* mode : { "skip", "ubershaders" })
        {
            fs::path dir = tmp / (std::string("Keep") + mode + std::to_string(version));
            fs::create_directories(dir);
            std::ofstream(dir / "config.ini") << "[Video]\nshader_mode = " << mode
                                              << "\n[System]\nsettings_version = " << version << "\n";
            g_config = Config{};
            Config_Switch((dir / "config.ini").string());
            CHECK(g_config.shaderMode == (std::string(mode) == "skip" ? 1 : 3) && g_config.settingsVersion == 6);
        }
    // a fresh start (no file) is hybrid at the current version, and the file written says so
    {
        fs::path dir = tmp / "FreshStart";
        fs::create_directories(dir);
        g_config = Config{};
        Config_Switch((dir / "config.ini").string());
        CHECK(g_config.shaderMode == 2 && g_config.settingsVersion == 6);
        std::ifstream f(dir / "config.ini");
        std::string text((std::istreambuf_iterator<char>(f)), {});
        CHECK(text.find("shader_mode = hybrid") != std::string::npos);
        CHECK(text.find("settings_version = 6") != std::string::npos);
    }
    // settings_version 5 (the graphics card is the original Xbox's default renderer): a hub file
    // from before it that holds the old default, software, moves to the graphics card once; software
    // chosen again after the move stays; a game's own file is never moved
    int xboxRun = 0;
    for (const char* oldVersion : { "", "[System]\nsettings_version = 2\n", "[System]\nsettings_version = 4\n" })
    {
        fs::path dir = tmp / ("XboxRenderer" + std::to_string(xboxRun++)), game = dir / "games" / "G";
        fs::create_directories(game);
        std::ofstream(dir / "config.ini") << "[xbox]\nrenderer = software\n" << oldVersion;
        g_config = Config{};
        Config_Switch((dir / "config.ini").string());
        CHECK(Config_Family(g_config, "xbox.renderer") == "gpu" && g_config.settingsVersion == 6);
        {
            std::ifstream f(dir / "config.ini");
            std::string text((std::istreambuf_iterator<char>(f)), {});
            CHECK(text.find("renderer = gpu") != std::string::npos && text.find("settings_version = 6") != std::string::npos);
        }
        // software chosen again after the move: it stays (the file is of the new version now)
        CHECK(Config_SetFamily("xbox.renderer", "software"));
        CHECK(Config_Save());
        g_config = Config{};
        Config_Switch((game / "x.ini").string());   // (switch away and back: loads the file again)
        Config_Switch((dir / "config.ini").string());
        CHECK(Config_Family(g_config, "xbox.renderer") == "software");
        // a game's own settings file asking for software keeps it, below it the hub's graphics card. (It has an
        // old version line of its own: without one it takes the hub file's version and the move's version
        // gate alone would keep it, so the "not a game's own file" rule would go untested.)
        std::ofstream(game / "config.ini") << "; game settings: only what differs from the global settings\n[xbox]\nrenderer = software\n"
                                           << "[System]\nsettings_version = 4\n";
        CHECK(Config_SetFamily("xbox.renderer", "gpu"));
        CHECK(Config_Save());
        Config_UseLayered((dir / "config.ini").string(), (game / "config.ini").string());
        CHECK(Config_Family(g_config, "xbox.renderer") == "software" && Config_Family(Config_Global(), "xbox.renderer") == "gpu");
        Config_Switch((dir / "config.ini").string());
    }
    // a version 5 file that holds software keeps it
    {
        fs::path dir = tmp / "XboxRendererKept";
        fs::create_directories(dir);
        std::ofstream(dir / "config.ini") << "[xbox]\nrenderer = software\n[System]\nsettings_version = 5\n";
        g_config = Config{};
        Config_Switch((dir / "config.ini").string());
        CHECK(Config_Family(g_config, "xbox.renderer") == "software" && g_config.settingsVersion == 6);
    }
    // settings_version 6 (the Wii U's cores: Automatic by default): the old default, turns, in a hub file from before it moves once,
    // also from version 5; what else was chosen stays, and so do turns chosen after the move and those of a game's own file
    // (a program without the Wii U, as a Mac's, doesn't know the setting)
    int coresRun = 0;
    for (const char* version : { "", "settings_version = 4\n", "settings_version = 5\n" })
        for (const char* chosen : { "turns", "side" })
        {
            if (!LibraryConsole_Find("wiiu")) continue;
            fs::path dir = tmp / ("WiiUCores" + std::to_string(coresRun++)), game = dir / "games" / "G";
            fs::create_directories(game);
            const std::string after = std::string(chosen) == "side" ? "side" : "auto";
            std::ofstream(dir / "config.ini") << "[wiiu]\ncores = " << chosen << "\n[System]\n" << version;
            g_config = Config{};
            Config_Switch((dir / "config.ini").string());
            CHECK(Config_Family(g_config, "wiiu.cores") == after && g_config.settingsVersion == 6);
            CHECK(Config_SetFamily("wiiu.cores", "turns") && Config_Save());
            g_config = Config{};
            Config_Switch((game / "x.ini").string());
            Config_Switch((dir / "config.ini").string());
            CHECK(Config_Family(g_config, "wiiu.cores") == "turns");
            CHECK(Config_SetFamily("wiiu.cores", "auto") && Config_Save());
            std::ofstream(game / "config.ini") << "; game settings: only what differs from the global settings\n[wiiu]\ncores = turns\n"
                                               << "[System]\nsettings_version = 5\n";
            Config_UseLayered((dir / "config.ini").string(), (game / "config.ini").string());
            CHECK(Config_Family(g_config, "wiiu.cores") == "turns" && Config_Family(Config_Global(), "wiiu.cores") == "auto");
            Config_Switch((dir / "config.ini").string());
        }
    // the settings_version 5 move on its other paths: a game's own file loaded by itself, a file re-read before a
    // save (it gave nothing at the load: ReadUnread), and a hub file read for the console pages (SettingsOfConsole)
    {
        fs::path dir = tmp / "XboxRendererPaths", game = dir / "g";
        fs::create_directories(game);
        // (write a whole file; read a whole file)
        auto put = [](const fs::path& f, const std::string& s) { std::ofstream(f, std::ios::binary | std::ios::trunc) << s; };
        auto text = [](const fs::path& f) { std::ifstream i(f, std::ios::binary); return std::string((std::istreambuf_iterator<char>(i)), {}); };
        const std::string oldSoftware = "[xbox]\nrenderer = software\n[System]\nsettings_version = 4\n";
        const std::string gameMarker = "; game settings: only what differs from the global settings\n";
        // a game's own file with an old version line of its own, in use by itself, keeps software
        put(game / "config.ini", gameMarker + oldSoftware);
        Config_Switch((game / "x.ini").string());
        g_config = Config{};
        Config_Switch((game / "config.ini").string());
        CHECK(Config_Family(g_config, "xbox.renderer") == "software");
        CHECK(text(game / "config.ini").find("renderer = software") != std::string::npos);
        // a game's own file that gave nothing at the load and holds an old software line by the save keeps it
        put(dir / "config.ini", "[xbox]\nrenderer = gpu\n[System]\nsettings_version = 6\n");
        put(game / "config.ini", "");
        Config_Switch((game / "x.ini").string());
        Config_UseLayered((dir / "config.ini").string(), (game / "config.ini").string());
        put(game / "config.ini", gameMarker + oldSoftware);
        g_config.volume = 41;
        CHECK(Config_Save() && Config_Family(g_config, "xbox.renderer") == "software");
        CHECK(text(game / "config.ini").find("renderer = software") != std::string::npos);
        Config_Switch((game / "x.ini").string());
        // a hub file empty at the load that holds an old software line by the save, software chosen meanwhile: it
        // stays, the file is of the new version, and it is still software when loaded again
        put(dir / "config.ini", "");
        g_config = Config{};
        Config_Load((dir / "config.ini").string());
        CHECK(Config_Family(g_config, "xbox.renderer") == "gpu");
        put(dir / "config.ini", oldSoftware);
        CHECK(Config_SetFamily("xbox.renderer", "software"));
        CHECK(Config_Save() && Config_Family(g_config, "xbox.renderer") == "software");
        CHECK(text(dir / "config.ini").find("renderer = software") != std::string::npos);
        CHECK(text(dir / "config.ini").find("settings_version = 6") != std::string::npos);
        Config_Switch((game / "x.ini").string());
        Config_Switch((dir / "config.ini").string());
        CHECK(Config_Family(g_config, "xbox.renderer") == "software");
        // the same with only the volume changed meanwhile: the old line moves, the volume is kept
        put(dir / "config.ini", "");
        g_config = Config{};
        Config_Load((dir / "config.ini").string());
        put(dir / "config.ini", oldSoftware);
        g_config.volume = 31;
        CHECK(Config_Save() && Config_Family(g_config, "xbox.renderer") == "gpu" && g_config.volume == 31);
        CHECK(text(dir / "config.ini").find("renderer = gpu") != std::string::npos);
        // the console pages read a hub file that isn't in use: version 5 software stays, version 4 software moves
        Config_Switch((game / "x.ini").string());
        put(dir / "config.ini", "[xbox]\nrenderer = software\n[System]\nsettings_version = 5\n");
        CHECK(Config_ConsolesLine((dir / "config.ini").string(), (dir / "xbox.ini").string(), "[xbox]", "renderer") == "software");
        put(dir / "config.ini", oldSoftware);
        CHECK(Config_ConsolesLine((dir / "config.ini").string(), (dir / "xbox.ini").string(), "[xbox]", "renderer") == "gpu");
        // (the console page only reads: the file on disk is not moved by it)
        CHECK(text(dir / "config.ini") == oldSoftware);
    }
    // layered settings
    {
        fs::path hub = tmp / "LayerRules", game = hub / "games" / "G";
        fs::create_directories(game);
        std::ofstream(hub / "config.ini")
            << "[System]\nsettings_version = 7\n[Mods]\non = GlobalMod\n[Options]\nGALE01.ucf = on\n[Paths]\ndata = game/X\n";
        std::ofstream(game / "config.ini")
            << "; game settings: only what differs from the global settings\n[System]\nvolume = 40\n[Mods]\non = GameMod\n";
        g_config = Config{};
        Config_UseLayered((hub / "config.ini").string(), (game / "config.ini").string());
        // a game file without a version line has the global file's version
        CHECK(g_config.settingsVersion == 7);
        // the game's mod list is its own entries only, not the global ones as well
        CHECK(g_config.mods.size() == 1 && g_config.mods[0].folder == "GameMod" && g_config.mods[0].enabled);
        // (D1) Config_ReadInUse takes the global file's relative paths from the global file's folder
        Config inUse;
        CHECK(Config_ReadInUse(inUse));
        CHECK(SamePath(inUse.dataDir, hub / "game" / "X"));
        // [Options] lines are always written to the game's file, also when equal to the global ones
        CHECK(Config_Save());
        std::ifstream f(game / "config.ini");
        std::string text((std::istreambuf_iterator<char>(f)), {});
        f.close();
        CHECK(text.find("GALE01.ucf = on") != std::string::npos);
        CHECK(text.find("volume = 40") != std::string::npos);
        Config_Switch((hub / "config.ini").string());
    }
}

// ---- golden defaults: the settings lines (section names and key = value, comments left out) that
// Config_Text writes for a default Config, in order. The list is the old build's output (a586697's
// config.cpp, fix2\default_old.txt); it pins every default value and every written name, which no
// round trip can see (a written name that reads back to the same value passes a round trip).
static std::string SettingsLines(const std::string& text)
{
    std::istringstream in(text);
    std::string line, out;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == ' ' || line.back() == '\r')) line.pop_back();   // trailing blanks
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;                         // comments
        out += line + "\n";
    }
    return out;
}

static void GoldenDefaults()
{
    static const char* const kGolden =
        "[Video]\n" "frame_rate = 30\n" "internal_scale = 3\n" "xbox_scale = 1\n"
        "window_width = 1280\n" "window_height = 720\n" "fullscreen = false\n" "vsync = false\n"
        "widescreen = true\n" "render_to_main_window = true\n" "keep_window_on_top = false\n"
        "mouse_cursor = movement\n" "aspect_ratio = auto\n" "custom_aspect_ratio = 21:9\n"
        "auto_adjust_window_size = false\n" "show_fps = false\n" "show_graphics_stats = false\n"
        "crop = false\n" "crop_pixels = 0, 0, 0, 0\n" "anisotropy = 1\n" "texture_filtering = default\n"
        "disable_fog = false\n" "per_pixel_lighting = false\n" "msaa = 1\n" "ssaa = false\n"
        "post_processing_shader =\n" "correct_color_space = false\n" "game_color_space = ntsc-m\n"
        "correct_gamma = false\n" "game_gamma = 2.35\n" "sdr_display_gamma_srgb = true\n"
        "sdr_display_custom_gamma = 2.2\n" "free_look = false\n" "free_look_control = six-axis\n"
        "graphics_mods = false\n" "stereo_mode = off\n" "stereo_depth = 20\n"
        "stereo_convergence = 20\n" "stereo_swap_eyes = false\n" "widescreen_hack = false\n"
        "arbitrary_mipmap_detection = auto\n" "scaled_efb_copies = auto\n" "gpu_thread = true\n"
        "shader_mode = hybrid\n" "efb_copies = auto\n" "backend = auto\n" "texture_pack = true\n"
        "texture_pack_dir =\n" "[System]\n" "language = english\n" "pause_on_focus_loss = false\n"
        "fully_native = false\n" "emulation_speed = 100\n" "fast_forward_speed = 300\n"
        "gc_slot_a = memory-card\n" "gc_slot_b = nothing\n" "emulate_skylander_portal = false\n"
        "emulate_infinity_base = false\n" "emulate_wii_speak = false\n" "wii_speak_muted = false\n"
        "wii_speak_volume = 0\n" "emulate_logitech_mic1 = false\n" "logitech_mic1_muted = false\n"
        "logitech_mic1_volume = 0\n" "emulate_logitech_mic2 = false\n" "logitech_mic2_muted = false\n"
        "logitech_mic2_volume = 0\n" "emulate_logitech_mic3 = false\n" "logitech_mic3_muted = false\n"
        "logitech_mic3_volume = 0\n" "emulate_logitech_mic4 = false\n" "logitech_mic4_muted = false\n"
        "logitech_mic4_volume = 0\n" "usb_passthrough_devices =\n"
        "usb_passthrough_disguise_playstation = true\n" "volume = 100\n" "dump_textures = false\n"
        "check_updates = true\n" "game_covers = true\n" "console_list = true\n" "settings_version = 6\n" "[Input]\n"
        "rumble = true\n" "rumble_strength = 100\n" "remote_speaker = true\n" "wiimote_scan = false\n" "dsu_enabled = false\n"
        "dsu_servers = 127.0.0.1:26760\n" "controller1 = auto\n" "controller2 = auto\n"
        "controller3 = auto\n" "controller4 = auto\n" "wiimote1 = auto\n" "wiimote2 = auto\n"
        "wiimote3 = auto\n" "wiimote4 = auto\n" "gcpad_profile1 =\n" "gcpad_profile2 =\n"
        "gcpad_profile3 =\n" "gcpad_profile4 =\n" "wiimote_profile1 =\n" "wiimote_profile2 =\n"
        "wiimote_profile3 =\n" "wiimote_profile4 =\n" "xbox_profile1 =\n" "xbox_profile2 =\n"
        "xbox_profile3 =\n" "xbox_profile4 =\n" "body_input = controller\n" "camera_device =\n"
        "camera_mirror = false\n" "jump = A\n" "slash = X\n" "wii_b = B\n"
        "shake_nunchuk = Y\n" "guard = RB\n" "nunchuk_c = LB\n" "plus = START\n" "minus = BACK\n"
        "button_1 = LS\n" "button_2 = RS\n" "thrust = RT\n" "pull_back = LT\n" "[Keyboard]\n"
        "jump = SPACE\n" "slash = J, MOUSE1\n" "wii_b = K\n" "shake_nunchuk = L\n"
        "guard = LSHIFT, MOUSE2\n" "nunchuk_c = Q\n" "plus = ENTER\n" "minus = BACKSPACE\n"
        "button_1 = NONE\n" "button_2 = NONE\n" "thrust = U\n" "pull_back = NONE\n" "home = H\n"
        "dpad_up = UP\n" "dpad_down = DOWN\n" "dpad_left = LEFT\n" "dpad_right = RIGHT\n"
        "move_up = W\n" "move_down = S\n" "move_left = A\n" "move_right = D\n" "[Mods]\n" "[Options]\n"
        "[Paths]\n" "data =\n" "iso =\n" "mods =\n" "[GBA]\n" "bios =\n" "rom1 =\n" "rom2 =\n"
        "rom3 =\n" "rom4 =\n";
    // (batch 8: the Xbox consoles' own rows follow, in a build that has those consoles; the
    // lines above, every console's and GameCube/Wii's, are unchanged)
    std::string want = kGolden;
    if (AppInfo::kHasXbox360)
        want += "[x360]\n" "graphics_api = auto\n" "anisotropy = 3\n" "antialiasing = none\n" "readback_resolve = none\n"
                "language = 1\n";
    if (AppInfo::kHasXbox) want += "[xbox]\n" "renderer = gpu\n" "texture_filter = nearest\n" "widescreen = false\n" "raster_threads = 0\n" "hrtf = true\n";
    if (AppInfo::kHasGameBoy) want += "[gb]\n" "colours = grey\n" "screen_colours = true\n" "model = auto\n" "compiled = true\n";
    if (AppInfo::kHasGba) want += "[advance]\n" "screen_colours = false\n" "compiled = true\n";
    if (AppInfo::kHasNes) want += "[nes]\n" "edges = false\n" "compiled = true\n";
    if (AppInfo::kHasSnes) want += "[snes]\n" "edges = false\n" "compiled = true\n";
    if (AppInfo::kHasGenesis) want += "[md]\n" "region = auto\n" "pads = six\n" "compiled = true\n";
    if (AppInfo::kHasVirtualBoy) want += "[vb]\n" "view = left\n" "colour = red\n" "compiled = true\n";
    if (AppInfo::kHasPlayStation) want += "[ps1]\n" "region = auto\n" "bios = auto\n" "ask_bios = true\n" "card2 = false\n" "compiled = true\n";
    if (AppInfo::kHasNds) want += "[nds]\n" "compiled = false\n" "save_memory = 0\n";
    want += LibrarySections(true);
    std::string got = SettingsLines(Config_Text(Config{}));
    CHECK(got == want);
    if (got != want) {
        const char* kGolden = want.c_str();
        // name the first differing line so a failure says what changed
        std::istringstream g(got), w(kGolden);
        std::string gl, wl;
        int n = 1;
        while (true) {
            bool hg = (bool)std::getline(g, gl), hw = (bool)std::getline(w, wl);
            if (!hg && !hw) break;
            if (!hg || !hw || gl != wl) { printf("  line %d: got \"%s\", want \"%s\"\n", n, hg ? gl.c_str() : "(end)", hw ? wl.c_str() : "(end)"); break; }
            n++;
        }
    }
}

// ---- the console families' own rows ([x360], [xbox]; family/family_settings.h, batch 8 of the
// Xbox cores plan): read with their rows' checks, written back, kept per game in layers
static void FamilyRowsCases(const fs::path& tmp)
{
    // the rows' choices: "value=Label" pairs, the value stored
    const RaSetting* aniso = FamilySettings_Row("x360.anisotropy");
    CHECK(aniso && aniso->live == 1);
    if (aniso)
    {
        const auto choices = FamilySettings_Choices(*aniso);
        CHECK(choices.size() == 7 && choices[0].first == "-1" && choices[0].second == "As the game asks" &&
              choices[4].first == "3" && choices[4].second == "4x");
    }
    CHECK(!FamilySettings_Row("x360.no_such_row") && !FamilySettings_Row("gc_wii.anything") && !FamilySettings_Row("x360"));
    CHECK(FamilySettings_ForConsole("x360") && FamilySettings_ForConsole("xbox") && !FamilySettings_ForConsole("wii"));

    // reading: a value its row can hold is kept (on/off as 1/0, a number clamped into its range);
    // one it can't keeps the row's default; a key no row has is kept as written
    Config c = Parsed("[x360]\nanisotropy = 5\nlanguage = 99\nfuture_key = some text\n"
                      "[xbox]\nwidescreen = on\nraster_threads = 500\nhrtf = false\n");
    CHECK(Config_Family(c, "x360.anisotropy") == "5");
    CHECK(Config_Family(c, "x360.language") == "1" && !c.familySettings.count("x360.language"));
    CHECK(Config_Family(c, "x360.future_key") == "some text");
    CHECK(Config_Family(c, "x360.graphics_api") == "auto");   // (not in the text: its default)
    CHECK(Config_Family(c, "xbox.widescreen") == "1");
    CHECK(Config_Family(c, "xbox.raster_threads") == "64");
    CHECK(Config_Family(c, "xbox.hrtf") == "0");
    CHECK(Config_Family(c, "xbox.texture_filter") == "nearest");
    // the GameCube/Wii settings are untouched by these sections (same names in [Video] / [System])
    CHECK(c.anisotropy == Config{}.anisotropy && c.language == Config{}.language);

    // written back: every row with its value, unknown keys kept; read again, the same
    {
        const std::string t = Config_Text(c);
        CHECK(TextValue(t, "[x360]", "anisotropy") == "5");
        CHECK(TextValue(t, "[x360]", "language") == "1");
        CHECK(TextValue(t, "[x360]", "future_key") == "some text");
        CHECK(TextValue(t, "[xbox]", "widescreen") == "true");
        CHECK(TextValue(t, "[xbox]", "hrtf") == "false");
        CHECK(TextValue(t, "[Video]", "anisotropy") == "1");
        Config back = Parsed(t);
        bool same = true;
        for (const char* k : { "x360.anisotropy", "x360.language", "x360.future_key", "x360.graphics_api", "xbox.widescreen",
                               "xbox.raster_threads", "xbox.hrtf", "xbox.texture_filter" })
            same &= Config_Family(back, k) == Config_Family(c, k);
        CHECK(same);
        CHECK(Config_Text(back) == t);
    }

    // setting: only a value its row can hold
    {
        g_config = Config{};
        CHECK(Config_SetFamily("x360.readback_resolve", "fast") && Config_Family(g_config, "x360.readback_resolve") == "fast");
        CHECK(!Config_SetFamily("x360.readback_resolve", "everything") && Config_Family(g_config, "x360.readback_resolve") == "fast");
        CHECK(!Config_SetFamily("x360.no_such_row", "1"));
        CHECK(Config_SetFamily("xbox.widescreen", "true") && g_config.familySettings["xbox.widescreen"] == "1");
    }

    // the Game Boy Advance's settings beside the GameCube link's [GBA], which a file's reader takes without looking at capitals
    if (AppInfo::kHasGba)
    {
        const fs::path hub = tmp / "AdvanceHub", ini = hub / "config.ini";
        fs::create_directories(hub);
        g_config = Config{};
        Config_Switch(ini.string());
        const std::string bios = (hub / "link.bin").string(), linked = (hub / "linked.gba").string();
        g_config.gbaBios = bios;
        g_config.gbaRom[0] = linked;
        CHECK(Config_SetFamily("advance.compiled", "false") && Config_SetFamily("advance.screen_colours", "true"));
        CHECK(Config_Save());
        g_config = Config{};
        CHECK(Config_Family(g_config, "advance.compiled") == "1");
        Config_Load(ini.string());   // (Config_Switch does nothing for the file in use)
        CHECK(Config_Family(g_config, "advance.compiled") == "0" && Config_Family(g_config, "advance.screen_colours") == "1");
        CHECK(g_config.gbaBios == bios && g_config.gbaRom[0] == linked && g_config.gbaRom[1].empty());
        CHECK(!FamilySettings_ForId("gba") && FamilySettings_ForConsole("gba") == FamilySettings_ForId("advance"));
    }

    // layers: a game's own value, its mark, written only to the game's file, back to global
    {
        fs::path hub = tmp / "FamilyHub", game = hub / "games" / "FreeRiders";
        fs::create_directories(game);
        g_config = Config{};
        Config_Switch((hub / "config.ini").string());
        CHECK(Config_SetFamily("x360.antialiasing", "fxaa"));   // the global value
        CHECK(Config_Save());
        Config_UseLayered((hub / "config.ini").string(), (game / "config.ini").string());
        CHECK(Config_Family(g_config, "x360.antialiasing") == "fxaa" && !Config_FamilyIsGameOverride("x360.antialiasing"));
        CHECK(Config_SetFamily("x360.anisotropy", "5"));
        CHECK(Config_FamilyIsGameOverride("x360.anisotropy") && !Config_FamilyIsGameOverride("x360.language"));
        CHECK(Config_Save());
        std::ifstream f(game / "config.ini");
        std::string text((std::istreambuf_iterator<char>(f)), {});
        f.close();
        CHECK(TextValue(text, "[x360]", "anisotropy") == "5");
        CHECK(TextValue(text, "[x360]", "antialiasing") == "<missing>" && TextValue(text, "[x360]", "language") == "<missing>");
        // loaded again: the game's own value over the global ones
        g_config = Config{};
        Config_Switch((hub / "config.ini").string());
        Config_UseLayered((hub / "config.ini").string(), (game / "config.ini").string());
        CHECK(Config_Family(g_config, "x360.anisotropy") == "5" && Config_Family(Config_Global(), "x360.anisotropy") == "3");
        CHECK(Config_Family(g_config, "x360.antialiasing") == "fxaa");
        Config_FamilyResetToGlobal("x360.anisotropy");
        CHECK(!Config_FamilyIsGameOverride("x360.anisotropy") && Config_Family(g_config, "x360.anisotropy") == "3");
        Config_Switch((hub / "config.ini").string());
    }
    // a config.ini from before batch 8 (no [x360] / [xbox]): every row at its default, the version
    // brought to the current one (nothing to move: the sections are new)
    {
        fs::path hub = tmp / "FamilyOld";
        fs::create_directories(hub);
        std::ofstream(hub / "config.ini") << "[Video]\nxbox_scale = 2\n[System]\nsettings_version = 4\n";
        g_config = Config{};
        Config_Switch((hub / "config.ini").string());
        CHECK(g_config.xboxScale == 2 && g_config.settingsVersion == 6 && g_config.familySettings.empty());
        CHECK(Config_Family(g_config, "x360.anisotropy") == "3" && Config_Family(g_config, "xbox.hrtf") == "1");
        g_config = Config{};
    }
}

// ---- the table of settings (runtime/settings_table.h): nothing a settings file holds is missing from
// it, nothing in it is made up, and what it offers to pick is what the file takes
static void SettingsTable()
{
    // every line of a file, of the families too
    Config all;
    size_t families = 0;
    const FamilySettingsTable* tables = FamilySettings_Tables(families);
    for (size_t t = 0; t < families; t++)
        for (uint32_t i = 0; i < tables[t].count; i++)
            all.familySettings[std::string(tables[t].id) + "." + tables[t].rows[i].key] = tables[t].rows[i].def;
    const std::string text = Config_Text(all);
    std::set<std::string> held;   // "[Video] vsync"
    {
        std::istringstream in(text);
        std::string section;
        for (std::string line; std::getline(in, line);)
        {
            if (line.empty() || line[0] == ';') continue;
            if (line[0] == '[') section = line;
            else held.insert(section + " " + line.substr(0, line.find(" =")));
        }
    }
    CHECK(held.size() > 150);
    auto names = Setting_Keys;
    std::map<std::string, std::set<std::string>> rowsOf;   // a file's line -> the rows that name it
    std::set<std::string> ids, consoles = { "gc", "wii", "x360", "xbox", "gb", "gbc", "gba", "nes", "snes", "md", "vb", "ps1", "nds" };
    for (size_t i = 0; const LibraryConsole* c = LibraryConsole_At(i); i++) consoles.insert(c->rom.console);
    bool complete = true, real = true, known = true;
    for (const SettingRow& r : Settings_Rows())
    {
        complete &= ids.insert(r.id).second && !r.name.empty() && !r.help.empty() && !r.heading.empty() && !r.lines.empty();
        for (const SettingLine& l : r.lines)
        {
            for (const std::string& k : names(l))
            {
                rowsOf[l.section + " " + k].insert(r.id);
                if (!held.count(l.section + " " + k)) { printf("  not in a settings file: %s %s (%s)\n", l.section.c_str(), k.c_str(), r.id.c_str()); real = false; }
                real &= Settings_RowOfLine(l.section, k) == &r;
            }
            std::istringstream in(l.consoles);
            for (std::string c; in >> c;) known &= consoles.count(c) == 1;
            // (a general page's row is every console's; a console's page needs to know whose it is)
            known &= (r.page == SettingsPage::Shared || r.page == SettingsPage::Console) == !l.consoles.empty();
        }
    }
    CHECK(complete);
    CHECK(real);
    CHECK(known);
    bool once = true;
    for (const std::string& line : held)
    {
        const size_t sp = line.find(' ');
        const std::string why = Settings_WithoutRow(line.substr(0, sp), line.substr(sp + 1));
        const size_t n = rowsOf[line].size();
        if (n == (why.empty() ? 1u : 0u)) continue;
        printf("  %s: %zu rows%s%s\n", line.c_str(), n, why.empty() ? "" : ", but named as one without: ", why.c_str());
        once = false;
    }
    CHECK(once);
    // what can be picked is written back as it stands, and is all different; the value a new file starts with is one of them
    bool picks = true, start = true, limits = true;
    for (const SettingRow& r : Settings_Rows())
        for (const SettingLine& l : r.lines)
        {
            const std::string key = names(l).front(), head = l.section + "\n" + key + " = ";
            const auto choices = Setting_Choices(l);
            picks &= (r.kind != SettingKind::Choice || choices.size() > 1);
            std::set<std::string> values, labels;
            for (const auto& [value, label] : choices)
            {
                Config c;
                Config_ParseText(head + value + "\n", c);
                const std::string back = TextValue(Config_Text(c), l.section, key);
                if (back != value) { printf("  %s %s = %s comes back as %s\n", l.section.c_str(), key.c_str(), value.c_str(), back.c_str()); picks = false; }
                picks &= !label.empty() && values.insert(value).second && labels.insert(label).second;
            }
            const std::string first = TextValue(text, l.section, key);
            if (r.kind == SettingKind::Choice) start &= values.count(first) == 1;
            // (an on/off setting is a switch, and nothing else is one)
            if (r.kind != SettingKind::Special) start &= (first == "true" || first == "false") == (r.kind == SettingKind::Switch);
            // a console family says itself what a running game takes at once
            if (const RaSetting* f = FamilySettings_Row(l.section.substr(1, l.section.size() - 2) + "." + key))
            {
                start &= l.restart == !f->live;
                // (and all its choices are there, also where the table names them itself)
                std::set<std::string> offered;
                std::istringstream list(f->choices ? f->choices : "");
                for (std::string item; std::getline(list, item, '|');) offered.insert(item.substr(0, item.find('=')));
                picks &= offered == values;
            }
            if (l.high > l.low && l.section[1] != 'x')
                for (const double v : { l.low - 1, l.high + 1 })
                {
                    Config c;
                    Config_ParseText(head + std::to_string((int)v) + "\n", c);
                    limits &= TextValue(Config_Text(c), l.section, key) == std::to_string((int)(v < l.low ? l.low : l.high));
                }
        }
    CHECK(picks);
    CHECK(start);
    CHECK(limits);
    // the names of the languages are the values' own
    for (const auto& [value, label] : Setting_Choices(*Setting_LineFor(*Settings_Find("console_language"), "wii")))
        CHECK(value.substr(1) == label.substr(1) && std::toupper((unsigned char)value[0]) == label[0]);
    CHECK(Setting_Choices(*Setting_LineFor(*Settings_Find("console_language"), "wii")).size() == 7);
    // one row, another line for each console
    const SettingRow* res = Settings_Find("internal_resolution");
    CHECK(res && Setting_LineFor(*res, "wii")->keys == "internal_scale" && Setting_LineFor(*res, "x360")->keys == "xbox_scale" && !Setting_LineFor(*res, "xbox"));
    CHECK(Setting_Keys(*Setting_LineFor(*Settings_Find("players"), "wii")).size() == 16 && Setting_Keys(res->lines[0]).size() == 1);
    // the search: every word, in any case, also in the help, the other words and the choices of that console
    auto found = [](const char* id, const char* console, const char* words, bool* inName = nullptr) {
        const SettingRow& r = *Settings_Find(id);
        return Setting_Matches(r, *Setting_LineFor(r, console), words, inName);
    };
    bool inName = false;
    CHECK(found("internal_resolution", "wii", "INTERNAL", &inName) && inName && found("internal_resolution", "wii", "sharp", &inName) && !inName);
    CHECK(found("internal_resolution", "wii", "resolution  4k") && !found("internal_resolution", "wii", "resolution penguin") && found("vsync", "", " "));
    CHECK(found("internal_resolution", "wii", "528") && !found("internal_resolution", "x360", "528") && found("slot_a", "gc", "memory card"));
    // a family that plays several consoles: its rows are on the page of each (consoles.h has the same families)
    for (size_t i = 0; i < Consoles_Count(); i++)
    {
        const ConsoleInfo& c = Consoles_At(i);
        const FamilySettingsTable* t = *c.family ? FamilySettings_ForId(c.family) : nullptr;
        for (uint32_t k = 0; t && k < t->count; k++)
        {
            const SettingRow* r = Settings_RowOfLine(std::string("[") + t->id + "]", t->rows[k].key);
            CHECK(r && Setting_LineFor(*r, c.id));
        }
        CHECK(Setting_LineFor(*Settings_Find("players"), c.id));
    }
    for (const char* c : { "gb", "gbc" }) CHECK(Setting_LineFor(*Settings_Find("gb_model"), c) && !Setting_LineFor(*res, c));
    CHECK(!Setting_LineFor(*res, "wii")->restart && Setting_LineFor(*res, "x360")->restart && Setting_LineFor(*Settings_Find("anti_aliasing"), "gc")->restart);
    CHECK(Setting_LineFor(*Settings_Find("vsync"), "xbox") && !Settings_Find("no_such") && !Settings_RowOfLine("[Input]", "wiimote5"));
}

// ---- settings by their line (Config_Line and the rest): what the Settings window reads and writes with
static void ByLine(const fs::path& tmp)
{
    const fs::path hub = tmp / "ByLine", game = hub / "games" / "G";
    fs::create_directories(game);
    const std::string ini = (hub / "config.ini").string(), gi = (game / "config.ini").string(), ci = (hub / "consoles" / "wii.ini").string();
    const std::string mark = "; game settings: only what differs from the global settings\n";
    const std::string V = "[Video]", scale = "internal_scale";
    std::ofstream(ini, std::ios::binary) << "[Video]\ninternal_scale = 2\n[System]\nsettings_version = 6\n";
    std::ofstream(gi, std::ios::binary) << mark << "[Video]\nanisotropy = 8\n";
    Config_Switch(ini);
    CHECK(Config_Line(g_config, V, scale) == "2" && Config_Line(g_config, V, "no_such").empty() && Config_Line(g_config, "[video]", "VSync") == "false");
    CHECK(!Config_LineIsOwn(V, scale) && !Config_LineBelowIsConsoles(V, scale));
    // what a setting can't hold isn't taken, nor turned into something else
    const std::string before = Config_Text(g_config);
    CHECK(!Config_SetLine(V, scale, "99") && !Config_SetLine(V, "mouse_cursor", "sometimes") && !Config_SetLine(V, "no_such", "1") &&
          !Config_SetLine("[x360]", "language", "99") && Config_Text(g_config) == before);
    CHECK(Config_SetLine(V, "aspect_ratio", "16:9") && g_config.aspectRatio == 1 && Config_SetLine(V, "aspect_ratio", "auto"));
    // a console's value while the global file is in use: only its file changes
    bool own = true;
    CHECK(Config_ConsolesLine(ini, ci, V, scale, &own) == "2" && !own && !fs::exists(ci));
    const std::string three = "3", bad = "99", two = "2", globalText = FileText(ini);
    CHECK(!Config_SetConsolesLine(ini, ci, V, scale, &bad) && !fs::exists(ci));
    CHECK(Config_SetConsolesLine(ini, ci, V, scale, &three) && Config_ConsolesLine(ini, ci, V, scale, &own) == "3" && own);
    CHECK(Config_Path() == ini && !Config_Layered() && g_config.internalScale == 2 && FileText(ini) == globalText);
    CHECK(FileText(ci).find("internal_scale = 3") != std::string::npos && FileText(ci).find("vsync") == std::string::npos);
    // the same while a game of that console is in use: it gets the new value at once, and keeps its own
    Config_UseLayered(ini, gi, ci);
    CHECK(Config_Line(g_config, V, scale) == "3" && Config_LineBelowIsConsoles(V, scale) && !Config_LineIsOwn(V, scale) && Config_LineIsOwn(V, "anisotropy"));
    CHECK(Config_SetConsolesLine(ini, ci, V, scale, &two));
    CHECK(Config_Path() == gi && Config_Layered() && !Config_EditsConsole() && g_config.internalScale == 2 && g_config.anisotropy == 8);
    CHECK(Config_LineBelowIsConsoles(V, scale) && FileText(ci).find("internal_scale = 2") != std::string::npos);   // (chosen: it stays, though the global one is the same)
    // all lines at once say the same
    auto same = [](const ConfigLines& all) {
        size_t wrong = 0;
        for (const auto& [name, line] : all)
            wrong += line.value != Config_Line(g_config, name.first, name.second) || line.own != Config_LineIsOwn(name.first, name.second) ||
                     line.consoles != (!line.own && Config_LineBelowIsConsoles(name.first, name.second));
        return !all.empty() && !wrong;
    };
    CHECK(same(Config_Lines()));
    CHECK(Config_Lines().at({ "[video]", scale }).consoles && Config_Lines().at({ "[video]", "anisotropy" }).own);
    {
        const ConfigLines wii = Config_ConsolesLines(ini, ci);
        CHECK(wii.at({ "[video]", scale }).own && !wii.at({ "[video]", "anisotropy" }).own && wii.at({ "[video]", "anisotropy" }).value == "1");
        CHECK(Config_Path() == gi && g_config.anisotropy == 8);
    }
    // the game's own, and back to the console's
    CHECK(Config_SetLine(V, scale, "4") && Config_Save() && Config_LineIsOwn(V, scale) && FileText(gi).find("internal_scale = 4") != std::string::npos);
    Config_ResetLine(V, scale);
    CHECK(g_config.internalScale == 2 && !Config_LineIsOwn(V, scale) && FileText(gi).find("internal_scale") == std::string::npos);
    // on the console's own page, then its value taken out again: the global one counts
    Config_UseConsole(ini, ci);
    CHECK(same(Config_Lines()));
    CHECK(Config_LineIsOwn(V, scale) && Config_SetConsolesLine(ini, ci, V, scale, &three) && g_config.internalScale == 3 && Config_EditsConsole());
    CHECK(Config_SetConsolesLine(ini, ci, V, scale, nullptr) && g_config.internalScale == 2 && !Config_LineIsOwn(V, scale));
    CHECK(FileText(ci).find("internal_scale") == std::string::npos && Config_ConsolesLine(ini, ci, V, scale, &own) == "2" && !own);
    // the global value chosen for the console is its own too
    CHECK(Config_SetConsolesLine(ini, ci, V, scale, &two) && Config_LineIsOwn(V, scale) && FileText(ci).find("internal_scale = 2") != std::string::npos);
    Config_Switch(ini);
    CHECK(FileText(ini) == globalText);

    // a console's value while a game is in use whose console or own settings have changes not saved yet (the
    // volume keys): they stay, whichever console the value is for, and nothing but the value changes
    const std::string gc = (hub / "consoles" / "gc.ini").string(), five = "5";
    std::ofstream(ci, std::ios::binary) << mark << "[Video]\ninternal_scale = 3\nvsync = true\n";
    std::ofstream(gi, std::ios::binary) << mark << "[Video]\nanisotropy = 8\n";
    Config_UseLayered(ini, gi, ci);
    g_config.volume = 25;
    g_config.bind[0] = "Y";
    const std::string inUse = Config_Text(g_config), below = Config_Text(Config_Below()), global = Config_Text(Config_Global()), gameText = FileText(gi);
    auto untouched = [&] {
        return Config_Text(g_config) == inUse && Config_Text(Config_Below()) == below && Config_Text(Config_Global()) == global && Config_Path() == gi &&
               Config_Layered() && !Config_EditsConsole() && Config_LineIsOwn(V, "anisotropy") && Config_LineBelowIsConsoles(V, "vsync") && !Config_LineIsOwn(V, "vsync");
    };
    CHECK(Config_SetConsolesLine(ini, gc, V, scale, &five) && untouched());   // (another console's)
    CHECK(Config_ConsolesLine(ini, gc, V, scale, &own) == "5" && own && Config_ConsolesLine(ini, gc, V, "vsync", &own) == "false" && !own && untouched());
    CHECK(Config_SetConsolesLine(ini, gc, V, scale, nullptr) && untouched());
    CHECK(Config_SetConsolesLine(ini, ci, V, scale, &five) && g_config.internalScale == 5 && Config_Below().internalScale == 5);   // (its own console's)
    g_config.internalScale = 3;
    CHECK(g_config.volume == 25 && g_config.bind[0] == "Y" && Config_Text(g_config) == inUse && FileText(gi) == gameText && FileText(ini) == globalText);
    g_config.internalScale = 5;
    // where the game has a value of its own, that one stays
    const std::string two16 = "16";
    CHECK(Config_SetConsolesLine(ini, ci, V, "anisotropy", &two16) && g_config.anisotropy == 8 && Config_Below().anisotropy == 16);
    CHECK(Config_SetConsolesLine(ini, ci, V, "anisotropy", nullptr) && g_config.anisotropy == 8 && Config_Below().anisotropy == 1);
    // no such line, whatever the value: nothing is set or made
    const std::string empty;
    fs::remove(gc);
    CHECK(!Config_SetLine(V, "no_such", "") && !Config_SetConsolesLine(ini, gc, V, "no_such", &empty) && !fs::exists(gc));
    CHECK(Config_SetConsolesLine(ini, gc, V, scale, nullptr) && !fs::exists(gc));   // (nothing to take out: no file for it)
    // one value of a console family: the others of it don't become the console's own
    CHECK(Config_SetConsolesLine(ini, gc, "[x360]", "anisotropy", &two) && FileText(gc).find("anisotropy = 2") != std::string::npos && FileText(gc).find("language") == std::string::npos);
    // a file that can't be written (its folder is gone, and a file has the name): said so both ways, and nothing changes
    const fs::path lost = hub / "lost";
    const std::string page = (lost / "wii.ini").string();
    fs::create_directories(lost);
    std::ofstream(page, std::ios::binary) << mark << "[Video]\ninternal_scale = 3\n";
    Config_UseConsole(ini, page);
    fs::remove_all(lost);
    std::ofstream(lost) << "x";
    CHECK(!Config_SetConsolesLine(ini, page, V, scale, &five) && !Config_SetConsolesLine(ini, page, V, scale, nullptr));
    CHECK(g_config.internalScale == 3 && Config_LineIsOwn(V, scale) && !Config_ResetLine(V, scale));
    Config_Switch(ini);
    // a global value not saved yet counts for the consoles too
    g_config.volume = 40;
    CHECK(Config_ConsolesLine(ini, gc, "[System]", "volume") == "40");
    Config_Switch((hub / "other.ini").string());
    // reading without a global file makes none
    const fs::path none = tmp / "ByLineNone";
    CHECK(Config_ConsolesLine((none / "config.ini").string(), (none / "c.ini").string(), V, scale) == "3" && !fs::exists(none));
}

// ---- a settings file that gives nothing when it is read (another program is saving it, or it is damaged)
static void NothingToRead(const fs::path& tmp)
{
    const fs::path dir = tmp / "NothingToRead", game = dir / "game";
    fs::create_directories(game);
    const std::string ini = (dir / "config.ini").string(), gi = (game / "config.ini").string();
    auto text = [](const std::string& p) {
        std::ifstream f(p, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(f)), {});
    };
    auto put = [](const std::string& p, const std::string& t) { std::ofstream(p, std::ios::binary | std::ios::trunc) << t; };
    // an empty file: starting the program, or opening a game's settings, writes no defaults over it
    put(ini, "");
    g_config = Config{};
    Config_Load(ini);
    CHECK(text(ini).empty() && g_config.volume == Config{}.volume);
    // it is full again by the time something is changed: what it holds stays, with the change
    put(ini, "[System]\nsettings_version = 6\nvolume = 30\n[Video]\nvsync = true\n");
    g_config.fullscreen = true;
    CHECK(Config_Save() && g_config.volume == 30 && g_config.vsync && g_config.fullscreen);
    CHECK(text(ini).find("volume = 30") != std::string::npos && text(ini).find("fullscreen = true") != std::string::npos);
    // still empty then: the change is saved
    put(ini, " \n");
    g_config = Config{};
    Config_Load(ini);
    g_config.volume = 40;
    CHECK(text(ini) == " \n" && Config_Save() && text(ini).find("volume = 40") != std::string::npos);
    // a game's own file
    put(gi, "");
    Config_UseLayered(ini, gi);
    CHECK(text(gi).empty() && g_config.volume == 40);
    put(gi, "; game settings: only what differs from the global settings\n[Video]\nanisotropy = 8\n");
    g_config.vsync = true;
    CHECK(Config_Save() && g_config.anisotropy == 8 && text(gi).find("anisotropy = 8") != std::string::npos && text(gi).find("vsync = true") != std::string::npos &&
          text(gi).find("volume") == std::string::npos);
    Config_Switch(ini);
    // a console's file: the same, and a line of its own that says what the global file says stays its own
    const std::string ci = (dir / "console.ini").string();
    put(ci, "");
    Config_UseConsole(ini, ci);
    CHECK(text(ci).empty() && Config_EditsConsole());
    put(ci, "; game settings: only what differs from the global settings\n[System]\nvolume = 40\n[Video]\nanisotropy = 4\n");
    g_config.vsync = true;
    CHECK(Config_Save() && g_config.anisotropy == 4 && text(ci).find("anisotropy = 4") != std::string::npos && text(ci).find("vsync = true") != std::string::npos);
    CHECK(text(ci).find("volume = 40") != std::string::npos);
    // the global file changed while a game's settings are in use, after it gave nothing: only that change goes in
    put(ini, "");
    Config_UseLayered(ini, gi, ci);
    CHECK(text(ini).empty() && g_config.anisotropy == 8);
    put(ini, "[System]\nsettings_version = 6\ncheck_updates = true\nvolume = 35\n");
    Config_ChangeGlobal([](Config& c) { c.gameCovers = true; });
    CHECK(text(ini).find("volume = 35") != std::string::npos && text(ini).find("game_covers = true") != std::string::npos &&
          text(ini).find("check_updates = true") != std::string::npos);
    CHECK(text(gi).find("anisotropy = 8") != std::string::npos && text(gi).find("volume") == std::string::npos);
    Config_Switch(ini);
    CHECK(g_config.volume == 35 && g_config.gameCovers);
    // one value of a console's file (Config_SetConsolesLine): not over a file that gives nothing, whether it is in
    // use or not; the value goes in once the file can be read
    const std::string six = "6";
    fs::create_directories(dir / "shut-console.ini");
    CHECK(!Config_SetConsolesLine(ini, (dir / "shut-console.ini").string(), "[Video]", "internal_scale", &six) && fs::is_directory(dir / "shut-console.ini"));
    put(ci, "");
    Config_UseConsole(ini, ci);
    put(ci, "; game settings: only what differs from the global settings\n[Video]\nanisotropy = 4\n");
    CHECK(Config_SetConsolesLine(ini, ci, "[Video]", "internal_scale", &six) && g_config.anisotropy == 4 && g_config.internalScale == 6);
    CHECK(text(ci).find("anisotropy = 4") != std::string::npos && text(ci).find("internal_scale = 6") != std::string::npos);
    Config_Switch(ini);
    // (rev-hub3's R1) a game's own file that gave nothing at load and later lists a line of the program's own: the
    // save keeps the game's own lines, and check_updates stays the global file's (TakeUnread -> ProgramsOwn)
    put(ini, "[System]\nsettings_version = 6\ncheck_updates = true\n");
    put(gi, "");
    Config_UseLayered(ini, gi);
    put(gi, "; game settings: only what differs from the global settings\n[System]\ncheck_updates = false\n[Video]\nanisotropy = 2\n");
    g_config.vsync = true;
    CHECK(Config_Save() && g_config.checkUpdates && g_config.anisotropy == 2 && g_config.vsync);
    CHECK(text(gi).find("anisotropy = 2") != std::string::npos && text(gi).find("vsync = true") != std::string::npos);
    Config_Switch(ini);
    CHECK(g_config.checkUpdates);
    // (rev-hub3's R3) a console's file that isn't in use, with a line of the program's own in it: setting one value
    // keeps its own volume and drops check_updates, which is never a console's (KeepGlobals)
    const std::string other = (dir / "other-console.ini").string();
    put(other, "; game settings: only what differs from the global settings\n[System]\ncheck_updates = false\nvolume = 33\n");
    CHECK(Config_SetConsolesLine(ini, other, "[Video]", "internal_scale", &six));
    CHECK(text(other).find("volume = 33") != std::string::npos && text(other).find("internal_scale = 6") != std::string::npos &&
          text(other).find("check_updates") == std::string::npos);
    CHECK(g_config.checkUpdates);
    // one that can't be opened (here a folder): never written, and saving says so
    const std::string shut = (dir / "shut.ini").string();
    fs::create_directories(shut);
    g_config = Config{};
    Config_Load(shut);
    CHECK(!Config_Save() && fs::is_directory(shut));
    // the temporary file is this program's own: another one's (as older versions name it) isn't touched
    fs::create_directories(ini + ".tmp");
    Config_Switch(ini);
    g_config.volume = 50;
    CHECK(Config_Save() && text(ini).find("volume = 50") != std::string::npos && fs::is_directory(ini + ".tmp"));
    size_t left = 0;
    for (const auto& e : fs::directory_iterator(dir)) left += e.path().extension() == ".tmp" && !e.is_directory();
    CHECK(left == 0);
    // another program with the same process number (each Flatpak start counts its own) has another name for it
#ifdef _WIN32
    const int process = _getpid();
#else
    const int process = (int)getpid();
#endif
    fs::create_directories(ini + "." + std::to_string(process) + ".tmp");
    g_config.volume = 60;
    CHECK(Config_Save() && text(ini).find("volume = 60") != std::string::npos);
    // a file that can never be replaced (here a folder that isn't empty; on Windows a read-only file is one too)
    // costs one wait, not one at every save, and is saved again as soon as it can be
    auto twenty = [] {
        const auto start = std::chrono::steady_clock::now();
        int saved = 0;
        for (int i = 0; i < 20; i++) saved += Config_Save();
        return std::pair(saved, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    };
    fs::remove(ini);
    fs::create_directories(fs::path(ini) / "full");
    auto [none, seconds] = twenty();
    CHECK(none == 0 && seconds < 2);   // (20 waits would be 6 seconds)
    fs::remove_all(ini);
    CHECK(Config_Save() && text(ini).find("volume = 60") != std::string::npos);
#ifdef _WIN32
    fs::permissions(ini, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove);
    g_config.volume = 70;
    const auto [readOnly, waited] = twenty();
    CHECK(readOnly == 0 && waited < 2 && text(ini).find("volume = 60") != std::string::npos);
    fs::permissions(ini, fs::perms::owner_write, fs::perm_options::add);
    CHECK(Config_Save() && text(ini).find("volume = 70") != std::string::npos);
#endif
}

// ---- the same, second part: what is put together from a file that could be read only later
static void ReadLater(const fs::path& tmp)
{
    const fs::path dir = tmp / "ReadLater", game = dir / "game";
    fs::create_directories(game);
    const std::string ini = (dir / "config.ini").string(), gi = (game / "config.ini").string(), ci = (dir / "console.ini").string();
    auto text = [](const std::string& p) {
        std::ifstream f(p, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(f)), {});
    };
    auto put = [](const std::string& p, const std::string& t) { std::ofstream(p, std::ios::binary | std::ios::trunc) << t; };
    auto has = [&](const std::string& p, const char* what) { return text(p).find(what) != std::string::npos; };
    const std::string marker = "; game settings: only what differs from the global settings\n";
    // mods: one was switched on meanwhile. The page listed the others as off, since it knew nothing of them
    put(ini, "");
    g_config = Config{};
    Config_Load(ini);
    put(ini, "[System]\nsettings_version = 6\n[Mods]\non = first\noff = second\non = third\n");
    g_config.mods = { { "first", false }, { "second", true }, { "third", false }, { "new", true }, { "newer", false } };
    CHECK(Config_Save() && has(ini, "on = first\non = second\non = third\non = new\n") && !has(ini, "newer"));
    // a game's file: its own mods stay, one of the global list is switched off, and the global ones aren't copied into it
    put(gi, "");
    Config_UseLayered(ini, gi);
    CHECK(g_config.mods.size() == 4);
    put(gi, marker + "[Mods]\non = own\n");
    g_config.mods.push_back({ "own2", true });
    CHECK(Config_Save() && has(gi, "[Mods]\non = own\non = own2\n") && !has(gi, "first"));
    put(gi, "");
    Config_Switch(ini);
    Config_UseLayered(ini, gi);
    put(gi, marker + "[Mods]\non = own\n");
    g_config.mods[0].enabled = false;
    CHECK(Config_Save() && has(gi, "[Mods]\non = own\noff = first\n"));
    Config_Switch(ini);
    // a file from before version 4 still moves to hybrid once (and is brought to version 5); what was chosen meanwhile stays, and so does a game's
    put(ini, "");
    g_config = Config{};
    Config_Load(ini);
    put(ini, "[Video]\nshader_mode = specialized\n[System]\nvolume = 30\n");
    CHECK(Config_Save() && g_config.shaderMode == 2 && g_config.volume == 30 && g_config.settingsVersion == 6);
    put(ini, "");
    g_config = Config{};
    Config_Load(ini);
    put(ini, "[Video]\nshader_mode = hybrid\n[System]\nsettings_version = 3\n");
    g_config.shaderMode = 0;
    CHECK(Config_Save() && g_config.shaderMode == 0 && has(ini, "settings_version = 6"));
    put(ini, "[System]\nsettings_version = 6\n");
    put(gi, "");
    Config_UseLayered(ini, gi);
    put(gi, marker + "[Video]\nshader_mode = specialized\n");
    CHECK(Config_Save() && g_config.shaderMode == 0 && has(gi, "shader_mode = specialized"));
    Config_Switch(ini);
    // a console's file can't change what belongs to the program, also when it is read later
    put(ci, "");
    Config_UseConsole(ini, ci);
    put(ci, "[Video]\nanisotropy = 4\n[Mods]\non = consoles\n[Paths]\ndata = elsewhere\n");
    CHECK(Config_Save() && g_config.anisotropy == 4 && g_config.mods.empty() && g_config.dataDir.empty() && !has(ci, "elsewhere") && !has(ci, "consoles\n"));
    Config_Switch(ini);
    // the game's folder set in a file that couldn't be read: the next save still doesn't write the defaults over it
    put(ini, "");
    g_config = Config{};
    Config_Load(ini);
    put(ini, "[System]\nsettings_version = 6\nvolume = 30\n");
    CHECK(Config_SetDataIn(ini, (dir / "data").string()) && g_config.volume == Config{}.volume && has(ini, "volume = 30") && has(ini, "data = data"));
    g_config.vsync = !Config{}.vsync;
    CHECK(Config_Save() && has(ini, "volume = 30") && has(ini, "data = data") && g_config.volume == 30 && g_config.vsync != Config{}.vsync);
    // a game's full copy from an older version, while the global file gives nothing: none of its lines is dropped,
    // though they say the same as the defaults
    put(ini, "");
    Config c;
    put(gi, Config_Text(c));
    Config_Switch(gi);   // (any other file in use)
    Config_UseLayered(ini, gi);
    CHECK(text(gi).starts_with(marker) && has(gi, "\nvolume = ") && has(gi, "\nanisotropy = ") && text(ini).empty());
    put(ini, "[System]\nsettings_version = 6\nvolume = 30\n");
    Config_Switch(ini);
    Config_UseLayered(ini, gi);
    CHECK(g_config.volume == Config{}.volume);
    // a running game that looks at the files while one can't be opened keeps what it has
    Config seen;
    seen.volume = 77;
    CHECK(Config_ReadInUse(seen) && seen.volume == Config{}.volume);
    seen.volume = 77;
    fs::remove(gi);
    fs::create_directories(gi);
    CHECK(!Config_ReadInUse(seen) && seen.volume == 77);
    fs::remove(gi);
    CHECK(Config_ReadInUse(seen) && seen.volume == 30);   // (gone: no settings of its own)
    // (rev-hubr's case from the review of #168) the same old full copy, but this time every file below it could be
    // read, a console's file among them: then it keeps only what differs, so "volume = <default>" goes and later
    // changes of the global volume reach this game. (Config_UseLayered's consoleRead: without it, a console file that
    // was read counted as one that couldn't be, and the copy kept all its lines.)
    put(ini, "[System]\nsettings_version = 4\n");
    put(ci, "[Video]\nanisotropy = 4\n");
    put(gi, Config_Text(Config{}));   // an old full copy, no marker
    Config_Switch(ini);
    Config_UseLayered(ini, gi, ci);   // the console's file is there and read
    CHECK(text(gi).starts_with(marker) && !has(gi, "\nvolume = "));
    Config_Switch(ini);
}

// ---- the temporary files of a save: their name, and old ones somebody left
static void TemporaryFiles(const fs::path& tmp)
{
    const fs::path dir = tmp / "TemporaryFiles";
    fs::create_directories(dir);
    const std::string ini = (dir / "config.ini").string();
    const auto old = fs::file_time_type::clock::now() - std::chrono::hours(2);
    auto make = [&](const char* name, bool isOld) {
        std::ofstream(dir / name) << "x";
        if (isOld) fs::last_write_time(dir / name, old);
    };
    const char* go[] = { "config.ini.4711.tmp", "config.ini.4711-0f3a99c1.tmp" };
    const char* stay[] = { "config.ini.tmp", "config.ini.mine.tmp", "config.ini.12-34.tmp", "config.ini.12-0f3a99cX.tmp", "config.ini.-0f3a99c1.tmp",
                           "config.ini.4711-0f3a99c1", "other.ini.4711-0f3a99c1.tmp", "config.ini.backup" };
    for (const char* n : go) make(n, true);
    for (const char* n : stay) make(n, true);
    make("config.ini.4712-0f3a99c1.tmp", false);   // (another program that is saving just now)
    g_config = Config{};
    Config_Load(ini);
    CHECK(fs::exists(ini));
    for (const char* n : go) CHECK(!fs::exists(dir / n));
    for (const char* n : stay) CHECK(fs::exists(dir / n));
    CHECK(fs::exists(dir / "config.ini.4712-0f3a99c1.tmp"));
    // its own: "config.ini.<process>-<8 digits, made up>.tmp"
    const size_t dash = s_lastTemporary.find('-');
    CHECK(s_lastTemporary.starts_with("config.ini.") && dash != std::string::npos && s_lastTemporary.size() == dash + 13);
    CHECK(s_lastTemporary.substr(dash + 1, 8) != "00000000");
}

int main()
{
    // (a folder of its own for each run: two at once, from two copies of the source, would undo each other's files)
    const fs::path tmp = fs::temp_directory_path() / ("recomparch_config_test-" + std::to_string(std::random_device{}()) + "-" +
                                                      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    fs::path a = tmp / "ProgramA", b = tmp / "ProgramB", outside = tmp / "Downloads";
    fs::create_directories(a / "game" / "RENE8P" / "sys");
    fs::create_directories(outside);

    // first start writes the defaults: empty paths
    Config_Load((a / "config.ini").string());
    CHECK(fs::exists(a / "config.ini"));
    CHECK(PathsValue(a / "config.ini", "data").empty());

    // the launcher remembers the game (absolute path, as it gets it) and a disc image elsewhere
    g_config.dataDir = (a / "game" / "RENE8P").string();
    g_config.isoPath = (outside / "disc.rvz").string();
    g_config.modsDir = (a / "mods").string();
    CHECK(Config_Save());
    CHECK(PathsValue(a / "config.ini", "data") == "game/RENE8P");   // inside the folder: relative
    CHECK(PathsValue(a / "config.ini", "mods") == "mods");
    CHECK(SamePath(PathsValue(a / "config.ini", "iso"), outside / "disc.rvz"));   // outside: absolute

    // reading it back resolves against the folder of config.ini
    g_config = Config{};
    Config_Load((a / "config.ini").string());
    CHECK(SamePath(g_config.dataDir, a / "game" / "RENE8P"));
    CHECK(SamePath(g_config.modsDir, a / "mods"));
    CHECK(SamePath(g_config.isoPath, outside / "disc.rvz"));

    // copy the whole folder: the copy uses ITS game folder, not the original's
    fs::copy(a, b, fs::copy_options::recursive);
    g_config = Config{};
    Config_Load((b / "config.ini").string());
    CHECK(SamePath(g_config.dataDir, b / "game" / "RENE8P"));
    CHECK(!SamePath(g_config.dataDir, a / "game" / "RENE8P"));
    CHECK(SamePath(g_config.isoPath, outside / "disc.rvz"));

    // an older config.ini with an absolute data path is still read as it is, and saving
    // turns it into a relative one
    {
        std::ofstream f(b / "config.ini", std::ios::trunc);
        f << "[Paths]\ndata = " << (b / "game" / "RENE8P").string() << "\n";
    }
    g_config = Config{};
    Config_Load((b / "config.ini").string());
    CHECK(SamePath(g_config.dataDir, b / "game" / "RENE8P"));
    CHECK(Config_Save());
    CHECK(PathsValue(b / "config.ini", "data") == "game/RENE8P");

    // game options ([Options]): saved and read back by "<game ID>.<id>", keys kept as written
    g_config = Config{};
    Config_Load((a / "config.ini").string());
    g_config.gameOptions["GALE01.ucf"] = true;
    g_config.gameOptions["GALE01.salty_runback"] = false;
    CHECK(Config_Save());
    g_config = Config{};
    Config_Load((a / "config.ini").string());
    CHECK(g_config.gameOptions.size() == 2);
    CHECK(g_config.gameOptions.count("GALE01.ucf") && g_config.gameOptions["GALE01.ucf"]);
    CHECK(g_config.gameOptions.count("GALE01.salty_runback") && !g_config.gameOptions["GALE01.salty_runback"]);

    // a folder whose name only starts like the program folder ("ProgramA2") is outside it
    fs::create_directories(tmp / "ProgramA2" / "game");
    g_config = Config{};
    Config_Load((a / "config.ini").string());
    g_config.dataDir = (tmp / "ProgramA2" / "game").string();
    CHECK(Config_Save());
    CHECK(SamePath(PathsValue(a / "config.ini", "data"), tmp / "ProgramA2" / "game"));

    // settings in layers (Config_UseLayered): a game's file holds only what differs from the
    // global settings, and a global change reaches the game unless it set its own
    {
        fs::path hub = tmp / "Hub", game = hub / "games" / "Melee";
        fs::create_directories(game);
        // the global settings: vsync off, frame rate 30
        g_config = Config{};
        Config_Load((hub / "config.ini").string());
        g_config.vsync = false;
        g_config.frameRate = 30;
        CHECK(Config_Save());
        // an old-style game file: a full copy with one difference (frame rate 60)
        g_config.frameRate = 60;
        { std::ofstream f(game / "config.ini", std::ios::binary); f << Config_Text(g_config); }
        Config_UseLayered((hub / "config.ini").string(), (game / "config.ini").string());
        CHECK(Config_Layered());
        CHECK(g_config.frameRate == 60);                      // the game's own value
        CHECK(Config_IsGameOverride(&g_config.frameRate, sizeof(int)));
        CHECK(!Config_IsGameOverride(&g_config.vsync, sizeof(bool)));
        // cut down to its difference: only frame_rate under [Video]
        std::ifstream f(game / "config.ini");
        std::string text((std::istreambuf_iterator<char>(f)), {});
        f.close();
        CHECK(text.find("frame_rate = 60") != std::string::npos);
        CHECK(text.find("vsync") == std::string::npos);
        CHECK(text.find("internal_scale") == std::string::npos);
        // a global change reaches the game (it didn't set vsync itself)
        Config_Switch((hub / "config.ini").string());
        CHECK(!Config_Layered());
        g_config.vsync = true;
        CHECK(Config_Save());
        Config_UseLayered((hub / "config.ini").string(), (game / "config.ini").string());
        CHECK(g_config.vsync && g_config.frameRate == 60);
        // putting a setting back to the global value takes it out of the game's file
        Config_ResetToGlobal(&g_config.frameRate, sizeof(int));
        CHECK(g_config.frameRate == 30 && !Config_IsGameOverride(&g_config.frameRate, sizeof(int)));
        std::ifstream f2(game / "config.ini");
        std::string text2((std::istreambuf_iterator<char>(f2)), {});
        CHECK(text2.find("frame_rate") == std::string::npos);
        f2.close();
        // a text setting (a button binding) of the game's own, and back to the global one
        g_config.bind[0] = "B";
        CHECK(Config_IsGameOverride(&g_config.bind[0]));
        CHECK(!Config_IsGameOverride(&g_config.bind[1]));
        Config_ResetToGlobal(&g_config.bind[0]);
        CHECK(g_config.bind[0] == Config_Global().bind[0] && !Config_IsGameOverride(&g_config.bind[0]));
        // a game's controller profile (only in the game's file) survives saving and loading
        g_config.padProfile[1] = "My Pad";
        g_config.xboxProfile[2] = "My Xbox Pad";   // (Xbox 360 / Xbox games' controllers)
        CHECK(Config_IsGameOverride(&g_config.padProfile[1]));
        CHECK(Config_IsGameOverride(&g_config.xboxProfile[2]));
        CHECK(Config_Save());
        Config_UseLayered((hub / "config.ini").string(), (game / "config.ini").string());
        CHECK(g_config.padProfile[1] == "My Pad" && Config_Global().padProfile[1].empty());
        CHECK(g_config.xboxProfile[2] == "My Xbox Pad" && Config_Global().xboxProfile[2].empty());
        CHECK(g_config.wiimoteProfile[1].empty() && !Config_IsGameOverride(&g_config.wiimoteProfile[1]));
        Config_Switch((hub / "config.ini").string());
    }

    // settings_version 4: hybrid is the default everywhere. A file from before it (no version
    // line, or 2 or 3) that saved the old PC default, specialized, gets hybrid once (a saved file
    // cannot tell the default from a choice of specialized); saved files keep a later choice;
    // a game's own settings file is never moved.
    int migrateRun = 0;
    for (const char* oldVersion : { "", "[System]\nsettings_version = 2\n", "[System]\nsettings_version = 3\n" })
    {
        fs::path hub = tmp / (std::string("MigrateHub") + std::to_string(migrateRun++)),
                 game = hub / "games" / "Sunshine";
        fs::create_directories(game);
        std::ofstream(hub / "config.ini") << "[Video]\nshader_mode = specialized\nvsync = true\n" << oldVersion;
        Config_Switch((hub / "config.ini").string());
        CHECK(g_config.shaderMode == 2 && g_config.vsync && g_config.settingsVersion == 6);
        std::ifstream f(hub / "config.ini");
        std::string text((std::istreambuf_iterator<char>(f)), {});
        f.close();
        CHECK(text.find("shader_mode = hybrid") != std::string::npos);
        CHECK(text.find("settings_version = 6") != std::string::npos);
        // specialized chosen again after the change: it stays
        g_config.shaderMode = 0;
        CHECK(Config_Save());
        g_config = Config{};
        Config_Switch((game / "x.ini").string());   // (switch away and back: loads the file again)
        Config_Switch((hub / "config.ini").string());
        CHECK(g_config.shaderMode == 0 && g_config.settingsVersion == 6);
        g_config.shaderMode = 2;
        CHECK(Config_Save());
        // a game's own settings file asking for specialized keeps it
        std::ofstream(game / "config.ini") << "; game settings: only what differs from the global settings\n[Video]\nshader_mode = specialized\n";
        Config_UseLayered((hub / "config.ini").string(), (game / "config.ini").string());
        CHECK(g_config.shaderMode == 0 && Config_Global().shaderMode == 2);
        Config_Switch((hub / "config.ini").string());
    }
    // the hub's own settings (Config_ChangeGlobal) while a game's are in use: saved for the hub, and
    // not as the game's own, whose other differences stay
    {
        fs::path hub = tmp / "ChangeGlobal", game = hub / "games" / "G";
        fs::create_directories(game);
        fs::create_directories(hub / "data");
        std::ofstream(hub / "config.ini") << "[Video]\nframe_rate = 60\n[System]\nsettings_version = 6\n[Paths]\ndata = data\n";
        std::ofstream(game / "config.ini") << "; game settings: only what differs from the global settings\n[Video]\nvsync = true\n"
                                              "[System]\ngame_covers = false\n";
        Config_UseLayered((hub / "config.ini").string(), (game / "config.ini").string());
        CHECK(g_config.gameCovers && Config_Global().gameCovers);   // (the program's own setting: not a game's)
        Config_ChangeGlobal([](Config& c) { c.consoleList = false; c.gameCovers = false; });
        CHECK(Config_Layered() && Config_Path() == (game / "config.ini").string() && g_config.vsync && !g_config.consoleList);
        std::string text;
        {
            // (closed again at once: Windows doesn't replace a file somebody has open, and it is saved again below)
            std::ifstream f(game / "config.ini");
            text.assign(std::istreambuf_iterator<char>(f), {});
        }
        CHECK(text.find("vsync = true") != std::string::npos && text.find("console_list") == std::string::npos &&
              text.find("game_covers") == std::string::npos);
        CHECK(PathsValue(hub / "config.ini", "data") == "data");
        Config_Switch((hub / "config.ini").string());
        CHECK(!g_config.consoleList && !g_config.gameCovers && g_config.frameRate == 60 && !g_config.vsync);
        // switched as the menu does it (the opposite of what is shown), with a game's file from v0.1.54
        // that holds another value than the global one: the new value counts for everybody
        for (const bool global : { true, false })
        {
            std::ofstream(hub / "config.ini", std::ios::trunc) << "[System]\nsettings_version = 6\ngame_covers = " << (global ? "true\n" : "false\n");
            std::ofstream(game / "config.ini", std::ios::trunc) << "; game settings: only what differs from the global settings\n[System]\n"
                                                                   "game_covers = " << (global ? "false\n" : "true\n");
            Config_Switch((hub / "other.ini").string());
            Config_UseLayered((hub / "config.ini").string(), (game / "config.ini").string());
            CHECK(g_config.gameCovers == global);
            Config_ChangeGlobal([on = !g_config.gameCovers](Config& c) { c.gameCovers = on; });
            CHECK(g_config.gameCovers == !global && Config_Global().gameCovers == !global);
            Config_Switch((hub / "config.ini").string());
            CHECK(g_config.gameCovers == !global);
            Config_UseLayered((hub / "config.ini").string(), (game / "config.ini").string());
            CHECK(g_config.gameCovers == !global);
            Config_Switch((hub / "config.ini").string());
        }
    }
    ResetLine(tmp);
    ConsoleLayer(tmp);
    OwnLinesStay(tmp);
    // the settings table with and without unfinished consoles (an unfinished one's rows are checked once it is shown)
    {
        const char* was = getenv("RECOMP_UNFINISHED_CONSOLES");
        const std::string before = was ? was : "";
        UnfinishedConsoles("");
        SettingsTable();
        UnfinishedConsoles("1");
        SettingsTable();
        UnfinishedConsoles(before.c_str());
    }
    ByLine(tmp);
    // a new Config starts with the new default
    {
        g_config = Config{};
        CHECK(g_config.shaderMode == 2);
    }

    ConsoleTable();
    CreditsText();
    FoundGames();
    TextEnds();
    GameStatuses();
    GameFiles(tmp);
    PressModes();

#ifdef _WIN32
    // paths in the encoding of a Western European Windows (written before the program's code page was
    // UTF-8, or by an editor): read as the letters they stand for. Making a path of them as they are throws.
    {
        CHECK(GetACP() == 65001);   // (the program's manifest is in this test too)
        const fs::path dir = tmp / "Encoding";
        fs::create_directories(dir);
        std::ofstream(dir / "config.ini", std::ios::binary) << "[Paths]\ndata = C:\\Spiele\\Pok\xE9mon\nmods = M\xF6" "ds\n";
        g_config = Config{};
        Config_Load((dir / "config.ini").string());
        CHECK(g_config.dataDir == "C:\\Spiele\\Pok\xC3\xA9mon");
        CHECK(SamePath(g_config.modsDir, dir / fs::path(L"M\x00F6" L"ds")));
        CHECK(Config_Save());
        g_config = Config{};
        Config_Load((dir / "config.ini").string());
        CHECK(g_config.dataDir == "C:\\Spiele\\Pok\xC3\xA9mon");
        CHECK(PathsValue(dir / "config.ini", "mods") == "M\xC3\xB6" "ds");
    }
#endif

    RoundTrips(tmp);
    UnpinnedRules(tmp);
    GoldenDefaults();
    FamilyRowsCases(tmp);

    NothingToRead(tmp);
    ReadLater(tmp);
    TemporaryFiles(tmp);

    fs::remove_all(tmp, ec);
    printf(s_failed ? "%d FAILED\n" : "ALL PASSED (0 failed)\n", s_failed);
    return s_failed ? 1 : 0;
}
