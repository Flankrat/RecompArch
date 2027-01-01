// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_rom_test's part for games that come as a folder (runtime/install/folder_games.h, disc_folder.h), with folders made here: what
// is found in a folder that was picked, what a scan leaves out, and an unpacked GameCube and Wii disc from folder to install.
#include "install/disc_folder.h"
#include "install/folder_games.h"
#include "install/install.h"
#include "install/library_consoles.h"
#include "install/locked_games.h"
#include "install/rom_games.h"
#include "install/rom_sets.h"
#include "install/xbox_disc.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using Data = std::vector<uint8_t>;

static int* s_checks;
static int* s_failed;
#define CHECK(x) (++*s_checks, (x) ? 0 : (++*s_failed, printf("folders.cpp line %d: %s\n", __LINE__, #x)))

static fs::path Put(const fs::path& file, const Data& data)
{
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary).write((const char*)data.data(), (std::streamsize)data.size());
    return file;
}
static fs::path Put(const fs::path& file, const std::string& text) { return Put(file, Data(text.begin(), text.end())); }
static Data Get(const fs::path& file)
{
    std::ifstream f(file, std::ios::binary);
    return Data((std::istreambuf_iterator<char>(f)), {});
}
static bool Shown(const char* console)
{
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
        if (!std::strcmp(c->console, console)) return true;
    return false;
}
static std::string s_why;
// The file found in what is given, "" for none (then s_why says why)
static fs::path Found(const std::vector<fs::path>& given)
{
    fs::path game;
    return FolderGame_Find(given, game, s_why) ? game : fs::path();
}
static std::string Utf8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}
static bool Same(const fs::path& a, const fs::path& b)
{
    std::error_code ec;
    return !a.empty() && fs::equivalent(a, b, ec);
}
static bool Says(const char* part) { return s_why.find(part) != std::string::npos; }

static Data GameBoy(const char* name)
{
    Data rom(0x8000);
    std::memcpy(&rom[0x134], name, std::strlen(name));
    uint8_t sum = 0;
    for (int i = 0x134; i <= 0x14C; i++) sum = (uint8_t)(sum - rom[i] - 1);
    rom[0x14D] = sum;
    return rom;
}

static void AnyFolder(const fs::path& at)
{
    const fs::path one = Put(at / "One" / "Sky Quest (World).gb", GameBoy("SKYQUEST"));
    CHECK(Same(Found({ at / "One" }), one) && s_why.empty());
    CHECK(Same(Found({ one }), one) && Same(Found({ at / "One" / "" }), one));
    // a copy of the same game beside it is no second one; another game is
    Put(at / "One" / "Copy.gb", GameBoy("SKYQUEST"));
    CHECK(!Found({ at / "One" }).empty());
    Put(at / "One" / "Moon.gb", GameBoy("MOON"));
    CHECK(Found({ at / "One" }).empty() && Says("There are 2 games in it") && Says("Moon") && Says("Game folders..."));
    CHECK(Same(Found({ at / "One" / "Moon.gb" }), at / "One" / "Moon.gb"));
    // packed in other folders, and with things beside it; what lies deeper doesn't count
    const fs::path deep = Put(at / "Deep" / "a" / "b" / "Deep.gb", GameBoy("DEEP"));
    Put(at / "Deep" / "readme.txt", "made up"), Put(at / "Deep" / "a" / "b" / "extra" / "Other.gb", GameBoy("OTHER"));
    CHECK(Same(Found({ at / "Deep" }), deep));
    Put(at / "Too deep" / "a" / "b" / "c" / "d" / "e" / "Far.gb", GameBoy("FAR"));
    CHECK(Found({ at / "Too deep" }).empty() && Says("no game in this folder"));
    // a list with its track, picked as a folder or dropped as two files: the list is the game
    if (!RomSet_DiscEndings().empty())
    {
        const fs::path track = Put(at / "Disc" / "A Track.iso", Data(4096)), list = Put(at / "Disc" / "Own Disc.cue", "FILE \"a track.iso\" BINARY\n  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n");
        CHECK(Same(Found({ at / "Disc" }), list) && Same(Found({ track, list }), list));
    }
    // a list of a game's discs is those discs: only the ones beside or below it, whatever else it names
    Put(at / "List" / "one" / "Own.gb", GameBoy("OWN")), Put(at / "Secret.gb", GameBoy("SECRET")), Put(at / "List" / "notes.txt", "made up");
    const fs::path discs = Put(at / "List" / "Own.m3u", "\xEF\xBB\xBF#EXTM3U\r\n../Secret.gb\r\n" + Utf8(at / "Secret.gb") + "\r\nnone.gb\r\none\\Own.gb\r\n");
    CHECK(Same(Found({ discs }), at / "List" / "one" / "Own.gb"));
    Put(at / "List" / "Moon.gb", GameBoy("MOON"));
    Put(discs, "one/Own.gb\nMoon.gb\n");
    CHECK(Found({ discs }).empty() && Says("There are 2 games in it"));
    Put(discs, "#nothing\n");
    CHECK(Found({ discs }) == discs);   // (the installer says what it thinks of it)
    fs::create_directories(at / "Empty" / "in it");
    CHECK(Found({ at / "Empty" }).empty() && Says("no game in this folder") && Found({}).empty() && Found({ at / "nowhere" / "x" }) == at / "nowhere" / "x");
    // a disc's unpacked files, which can't be played
    Put(at / "Unpacked" / "SYSTEM.CNF", "BOOT = cdrom:\\OWN.EXE;1\r\n"), Put(at / "Unpacked" / "OWN.EXE", Data(100));
    CHECK(Found({ at / "Unpacked" }).empty() && Says("a disc's unpacked files") && Says(".cue"));
    Put(at / "Umd" / "UMD_DATA.BIN", "OWN-00001"), Put(at / "Umd" / "PSP_GAME" / "PARAM.SFO", Data(16));
    CHECK(Found({ at / "Umd" }).empty() && Says("a PSP disc's unpacked files") && Says(".iso"));
    // a link to a folder isn't followed (it can lead round in circles). Windows makes links only with a right that few have
    std::error_code ec;
    fs::create_directories(at / "Links");
    fs::create_directory_symlink(at / "Deep", at / "Links" / "away", ec);
    if (!ec) CHECK(Found({ at / "Links" }).empty() && Says("no game in this folder"));
    // stopped: no answer, and nothing to say
    FolderSearch watch;
    fs::path game;
    CHECK(FolderGame_Find({ at / "Deep" }, game, s_why, &watch) && watch.looked > 3);
    watch.cancel = true;
    s_why = "x";
    CHECK(!FolderGame_Find({ at / "Deep" }, game, s_why, &watch) && game.empty() && s_why.empty());
    // stopped after the files are known, while thousands of lists are compared with each other: that is heard too
    for (int i = 0; i < 1500; i++) Put(at / "Lists" / (std::to_string(i) + ".cue"), "FILE \"none.bin\" BINARY\n");
    const auto search = [&](bool stop) {   // the milliseconds from the last file looked at to the end
        FolderSearch lists;
        std::atomic<bool> done{ false };
        std::thread run([&] {
            fs::path none;
            std::string text;
            FolderGame_Find({ at / "Lists" }, none, text, &lists);
            done = true;
        });
        while (lists.looked < 1500 && !done) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const auto from = std::chrono::steady_clock::now();
        if (stop) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        lists.cancel = stop;
        run.join();
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
    };
    const double whole = search(false), cut = search(true);
    printf("1500 lists: %.0f ms, stopped after %.0f ms\n", whole, cut);
    CHECK(whole < 200 || cut < whole / 2);
    // hundreds of images that can't be read are many games, and not all of them are opened to find out
    for (int i = 0; i < 300; i++) Put(at / "Many" / (std::to_string(i) + ".iso"), "x");
    CHECK(Found({ at / "Many" }).empty() && Says("There are many games in it"));
    // half an install that was cut off is no game, nor is the one before it that a cut-off install put aside
    Put(at / "Hub" / "game" / "X1.partial" / "One.gb", GameBoy("ONE")), Put(at / "Hub" / "game" / "X1.old" / "One.gb", GameBoy("ONE"));
    CHECK(Found({ at / "Hub" }).empty() && FolderGame_IsLeftover(at / "Hub" / "game" / "X1.partial") && !FolderGame_IsLeftover(at / "Too.old") && !FolderGame_IsLeftover(at / "Hub"));
#ifndef _WIN32
    // a folder that can't be opened says so (not for root, who can open all of them)
    const fs::path shut = at / "Shut", inside = at / "Half shut";
    Put(shut / "Moon.gb", GameBoy("MOON")), Put(inside / "readme.txt", "made up"), Put(inside / "shut" / "Moon.gb", GameBoy("MOON"));
    for (const fs::path& f : { shut, inside / "shut" }) fs::permissions(f, fs::perms::none);
    if (fs::directory_iterator(shut, ec); ec)
    {
        CHECK(Found({ shut }).empty() && Says("can't be read") && !Says("no game"));
        CHECK(Found({ inside }).empty() && Says("no game in this folder") && Says("One folder in it can't be read"));
    }
    for (const fs::path& f : { shut, inside / "shut" }) fs::permissions(f, fs::perms::owner_all);
#endif
}

// The made-up console's games lie in the folder itself, as a PSP's do: its other programs there belong to it
static void ProgramsBeside(const fs::path& at)
{
    const std::string made("MADE-UP\0abcd", 12);
    const fs::path main = Put(at / "Own Kite" / "MAIN.madeup", made + "1"), part = Put(at / "Own Kite" / "part.madeup", made + "2");
    Put(at / "Own Kite" / "DATA" / "one.bin", "1");
    CHECK(Same(Found({ at / "Own Kite" }), main) && Same(Found({ at }), main) && Same(Found({ part }), part));
    const fs::path other = Put(at / "Own Kite" / "Sky.gb", GameBoy("SKY"));   // (another console's isn't part of it)
    // a scan lists it once, too, whatever it came to first
    const fs::path deep = Put(at / "Own Kite" / "DATA" / "parts" / "deep.madeup", made + "3"), loose = Put(at / "loose.madeup", made + "4"), next = Put(at / "Next" / "MAIN.madeup", made + "5");
    for (const bool backwards : { false, true })
    {
        FolderGames games;
        std::vector<fs::path> all = { main, part, deep, loose, next, other };
        if (backwards) std::reverse(all.begin(), all.end());
        for (const fs::path& f : all) games.Add(f);
        CHECK(!games.Holds(main) && games.Holds(part) && games.Holds(deep) && !games.Holds(loose) && !games.Holds(next) && !games.Holds(other));
    }
    // (one that has a folder of its own in there is a game)
    Put(at / "Own Kite" / "Inner" / "DATA" / "x.bin", "1");
    FolderGames nested;
    const fs::path inner = Put(at / "Own Kite" / "Inner" / "MAIN.madeup", made + "6");
    nested.Add(main), nested.Add(inner);
    CHECK(!nested.Holds(inner) && !nested.Holds(main));
    CHECK(Found({ at / "Own Kite" }).empty() && Says("There are 2 games in it"));
}

static void Xbox(const fs::path& at)
{
    const fs::path xbe = Put(at / "Own Car" / "default.xbe", "XBEH"), other = Put(at / "Own Car" / "media" / "movie.iso", "x"), beside = Put(at / "Beside.iso", "x");
    CHECK(Same(Found({ at / "Own Car" }), xbe) && Same(FolderGame_Root(xbe), at / "Own Car") && FolderGame_Root(beside).empty());
    FolderGames games;
    // (its program lies in the folder itself, which may be the one where the player's other games are: nothing there is taken for a part)
    games.Add(xbe), games.Add(Put(at / "default.xex", "XEX2"));
    CHECK(!games.Holds(other) && !games.Holds(xbe) && !games.Holds(beside));

    // the whole folder is copied, empty folders too, without what the system left there
    std::string error;
    bool canceled = false;
    std::error_code ec;
    const fs::path to = at / "to";
    fs::create_directories(at / "Own Car" / "none");
    Put(at / "Own Car" / "media" / "Thumbs.db", "x");
    const auto copy = [&](const fs::path& program) {
        InstallProgress progress;
        fs::remove_all(to, ec);
        return XboxDisc_Extract(program, to, progress, error, canceled) && progress.done == progress.total;
    };
    CHECK(copy(xbe) && Get(to / "default.xbe") == Get(xbe) && Get(to / "media" / "movie.iso") == Get(other) && fs::is_directory(to / "none") && !fs::exists(to / "media" / "Thumbs.db"));
    // (a disc with demos has programs further down)
    Put(at / "Own Car" / "demo" / "default.xbe", "XBEH");
    CHECK(copy(xbe) && fs::exists(to / "demo" / "default.xbe"));
    // but not a folder with other things in it: the one where the player's other games are, or his downloads
    CHECK(!copy(at / "default.xex") && error.find("among others (Beside.iso)") != std::string::npos && !fs::exists(to));
    CHECK(!copy(Put(at / "Downloads" / "default.xbe", "XBEH")) && error.find("folder of their own") != std::string::npos && !fs::exists(to));
    fs::create_symlink(beside, at / "Own Car" / "link.bin", ec);
    if (!ec) CHECK(!copy(xbe) && error.find("holds a link to another place (link.bin)") != std::string::npos && !fs::exists(to));
}

static void WiiU(const fs::path& at)
{
    Data rpx(0x100);   // (as in main.cpp: a program of Nintendo's own ELF kind)
    std::memcpy(&rpx[0], "\x7F" "ELF\x01\x02\x01\xCA\xFE", 9);
    rpx[0x10] = 0xFE, rpx[0x11] = 1, rpx[0x13] = 0x14, rpx[0x23] = 0x40, rpx[0x2F] = 0x28, rpx[0x31] = 1;
    rpx[0x44] = 0x80, rpx[0x47] = 4, rpx[0x53] = 0x80, rpx[0x80 + 0x37] = 2;
    Data second = rpx;
    second.resize(0x200);
    const fs::path game = at / "Own Heroes [OWNE01]", main = Put(game / "code" / "heroes.rpx", rpx), launcher = Put(game / "code" / "a_launcher.rpx", second);
    const auto named = [&](const std::string& program) { Put(game / "code" / "cos.xml", "<app><argstr type=\"string\" length=\"4096\">" + program + "</argstr></app>"); };
    Put(game / "content" / "stage" / "one.bin", Data(300, 7)), Put(game / "meta" / "meta.xml", "<menu/>");
    named("heroes.rpx -quick");
    std::string error;
    RomInfo a, b;
    RomSet set;
    // two programs, one game: the console starts the one that cos.xml names
    CHECK(Rom_Read(main, a, error, nullptr, &set) && set.main == "folder/code/heroes.rpx" && set.files.size() == 5);
    CHECK(Rom_Read(launcher, b, error, nullptr, &set) && a.id == b.id && set.main == "folder/code/heroes.rpx" && set.files.size() == 5);
    CHECK(Rom_Look(launcher, b, error) && b.title == "Own Heroes");
    named("A_Launcher.rpx");
    CHECK(Rom_Read(main, b, error, nullptr, &set) && set.main == "folder/code/a_launcher.rpx" && b.id != a.id);
    named("update.rpx");   // (not there: the largest)
    CHECK(Rom_Read(main, b, error, nullptr, &set) && set.main == "folder/code/a_launcher.rpx");
    named("heroes.rpx");
    // the folder, one around it, and each one in it
    for (const fs::path& picked : { game, at, game / "code", game / "content", game / "meta" })
    {
        const fs::path found = Found({ picked });
        CHECK(!found.empty() && Rom_Read(found, b, error) && b.title == "Own Heroes");
    }
    // a second copy inside, and a file that looks like another console's: none is a game of its own
    const fs::path copy = Put(game / "Own data" / "data" / "code" / "heroes.rpx", rpx), odd = Put(game / "content" / "movie.iso", "x"), beside = Put(at / "Own Garden.rpx", rpx);
    Put(game / "Own data" / "data" / "code" / "cos.xml", "<argstr>heroes.rpx</argstr>");
    CHECK(Same(FolderGame_Root(copy), game / "Own data" / "data") && Same(FolderGame_Root(main), game) && FolderGame_Root(beside).empty());
    for (const bool backwards : { false, true })
    {
        std::vector<fs::path> found = { launcher, copy, main, beside };
        if (backwards) std::reverse(found.begin(), found.end());
        FolderGames games;
        for (const fs::path& f : found) games.Add(f);
        CHECK(!games.Holds(main) && !games.Holds(beside) && games.Holds(launcher) && games.Holds(copy) && games.Holds(odd));
    }
    CHECK(Same(Found({ game }), main));
    // another version inside it isn't a copy, and what lies beside the game's own subfolders is another game
    Put(copy, second);
    const fs::path loose = Put(game / "Loose.iso", "x");
    FolderGames games;
    games.Add(main), games.Add(copy);
    CHECK(!games.Holds(copy) && !games.Holds(loose));
    // unpacked right into the folder with the player's other games: those must not become a part of this one
    CHECK(!Rom_Read(main, b, error, nullptr, &set) && error.find("among others (Loose.iso)") != std::string::npos && set.files.empty());
    // (the one who picks that folder reads about both, and doesn't get the other game without a word)
    Put(game / "Sky.gb", GameBoy("SKY"));
    CHECK(Found({ game }).empty() && Says("There are 2 games in it") && Says("Own Heroes"));
    fs::remove(game / "Sky.gb");
    CHECK(Same(Found({ game }), main));
    fs::remove(loose);
    CHECK(Rom_Read(main, b, error));
    for (const char* others : { "Own Farm/Farm.rvz", "Own Farm/default.xex", "Own Farm/PS3_GAME/PARAM.SFO", "Own Farm/sys/main.dol", "Own Farm/EBOOT.PBP" })
    {
        Put(game / others, "x");
        CHECK(!Rom_Read(main, b, error) && error.find("among others") != std::string::npos);
        fs::remove_all(game / "Own Farm");
    }
    CHECK(Rom_Read(main, b, error));
}

static void PlayStation3(const fs::path& at)
{
    Data elf(0x100);
    std::memcpy(&elf[0], "\x7F" "ELF\x02\x02\x01", 7);
    elf[0x12] = 0, elf[0x13] = 0x15;
    const fs::path disc = at / "Own Race [OWNS00001]", program = Put(disc / "PS3_GAME" / "USRDIR" / "EBOOT.BIN", elf), extra = Put(disc / "PS3_GAME" / "USRDIR" / "menu.self", elf);
    Put(disc / "PS3_DISC.SFB", Data(16)), Put(disc / "PS3_GAME" / "PARAM.SFO", Data(16)), Put(disc / "PS3_UPDATE" / "PS3UPDAT.PUP", Data(16));
    CHECK(Same(FolderGame_Root(program), disc) && FolderGame_Root(extra).empty());
    if (!LockedGame_Is(program)) return;   // (a program without the console)
    for (const fs::path& picked : { disc, disc / "PS3_GAME" })
    {
        const fs::path found = Found({ picked });
        CHECK(Same(found, program));   // (its second program is no second game)
    }
    fs::remove(extra);
    CHECK(Same(Found({ disc }), program) && Same(Found({ disc / "PS3_GAME" / "USRDIR" }), program) && Same(Found({ at }), program));
    Put(extra, elf);
    FolderGames games;
    games.Add(extra), games.Add(program);
    CHECK(games.Holds(extra) && !games.Holds(program));
    // a download that was unpacked right into the folder with the other games
    const fs::path loose = Put(at / "loose" / "USRDIR" / "EBOOT.BIN", elf), part = Put(at / "loose" / "USRDIR" / "a.iso", "x"), beside = Put(at / "loose" / "Other.iso", "x"), below = Put(at / "loose" / "Third" / "Third.iso", "x");
    games.Add(loose);
    CHECK(games.Holds(part) && !games.Holds(loose) && !games.Holds(beside) && !games.Holds(below));
    const fs::path download = Put(at / "OWNP00001" / "USRDIR" / "EBOOT.BIN", elf);
    CHECK(Same(FolderGame_Root(download), at / "OWNP00001"));
}

// ---- an unpacked disc: two files, one in a folder, and an empty folder
static void Word(Data& b, size_t at, uint32_t v) { for (int i = 0; i < 4; i++) b[at + i] = (uint8_t)(v >> (24 - 8 * i)); }
static void Unpacked(const fs::path& root, const char* id, bool wii)
{
    Data boot(0x440);
    std::memcpy(&boot[0], id, 6);
    boot[7] = 1;
    std::memcpy(&boot[0x20], "OWN BOAT", 8);
    Word(boot, wii ? 0x18 : 0x1C, wii ? 0x5D1C9EA3 : 0xC2339F3D);
    Word(boot, 0x420, 0x3000), Word(boot, 0x424, 0x4000);
    const std::string names = std::string("opening.bnr\0maps\0sea.bin\0none\0", 30);
    Data fst(5 * 12 + names.size());
    fst[0] = 1, Word(fst, 8, 5);
    Word(fst, 12, 0), Word(fst, 16, 0x8000), Word(fst, 20, 10);                 // opening.bnr
    Word(fst, 24, 0x01000000 | 12), Word(fst, 32, 4);                           // maps/, up to entry 4
    Word(fst, 36, 17), Word(fst, 40, 0x9000), Word(fst, 44, 5000);              // maps/sea.bin
    Word(fst, 48, 0x01000000 | 25), Word(fst, 56, 5);                           // none/
    std::memcpy(&fst[60], names.data(), names.size());
    Put(root / "sys" / "boot.bin", boot), Put(root / "sys" / "bi2.bin", Data(0x2000, 2)), Put(root / "sys" / "apploader.img", Data(0x100, 3));
    Put(root / "sys" / "main.dol", Data(0x200, 4)), Put(root / "sys" / "fst.bin", fst);
    Put(root / "files" / "opening.bnr", Data(10, 5)), Put(root / "files" / "maps" / "sea.bin", Data(5000, 6));
    fs::create_directories(root / "files" / "none");
    if (!wii) return;
    Data header(0x100, 9);
    std::memcpy(&header[0], id, 6);
    Put(root / "disc" / "header.bin", header), Put(root / "disc" / "region.bin", Data(0x20, 8)), Put(root / "ticket.bin", Data(0x2A4, 1)), Put(root / "tmd.bin", Data(0x208, 2));
}
static void Discs(const fs::path& at, const fs::path& hub)
{
    std::string error;
    const auto install = [&](const fs::path& game, const fs::path& to) {
        InstallProgress progress;
        return Install_Run(game, to, progress, error, true);
    };
    const fs::path cube = at / "Own Boat (GameCube)", dol = cube / "sys" / "main.dol";
    Unpacked(cube, "GZ9E01", false);
    for (const fs::path& picked : { cube, cube / "sys", cube / "files" }) CHECK(Same(Found({ picked }), dol));
    CHECK(Same(FolderGame_Root(dol), cube) && FolderGame_IsGameFile(dol) && Install_GameId(dol) == "GZ9E01" && Install_GameTitle(dol) == "OWN BOAT" && Install_OpenError(dol).empty());
    Data banner;
    CHECK(Install_ReadDiscFile(dol, "opening.bnr", banner) && banner == Data(10, 5) && !Install_ReadDiscFile(dol, "../sys/boot.bin", banner));
    const fs::path to = hub / "unpacked" / "cube";
    CHECK(install(dol, to) == InstallResult::Ok && error.empty());
    for (const char* same : { "sys/boot.bin", "sys/bi2.bin", "sys/apploader.img", "sys/main.dol", "sys/fst.bin", "files/opening.bnr", "files/maps/sea.bin" })
        CHECK(!Get(to / same).empty() && Get(to / same) == Get(cube / same));
    CHECK(fs::is_directory(to / "files" / "none") && !fs::exists(to / "ticket.bin") && !fs::exists(to / "disc" / "source_image.txt"));
    // the disc's start, put together again from its parts
    const Data start = Get(to / "disc" / "unencrypted.bin");
    CHECK(start.size() == 0x50000 && !std::memcmp(&start[0], "GZ9E01", 6) && start[0x440] == 2 && start[0x2440] == 3 && start[0x3000] == 4 && start[0x4000] == 1);
    CHECK(Get(to / "disc" / "header.bin") == Data(start.begin(), start.begin() + 0x100));

    // a whole Wii disc: the game is in DATA, and UPDATE is the console's own
    const fs::path wii = at / "Own Boat (Wii)", data = wii / "DATA" / "sys" / "main.dol";
    Unpacked(wii / "DATA", "RZ9E01", true), Unpacked(wii / "UPDATE", "RZ9E02", true);
    for (const char* demo : { "P-HA8E", "P-HA9E", "P1212371264", "CHANNEL" }) Unpacked(wii / demo, "HZ9E01", true);   // (as Dolphin names them)
    for (const char* name : { "P-HA8E", "P3", "INSTALL" }) CHECK(disc_folder::IsOtherPartition(wii / name) && !disc_folder::IsOtherPartition(at / "alone" / name));
    for (const char* name : { "P-47 Aces", "P", "Pikes", "DATA" }) CHECK(!disc_folder::IsOtherPartition(wii / name));
    // a game's own folder may have such a name
    const fs::path short_name = at / "alone" / "P3" / "sys" / "main.dol";
    Unpacked(at / "alone" / "P3", "GZ9E01", false);
    CHECK(FolderGame_IsGameFile(short_name) && Same(Found({ at / "alone" / "P3" }), short_name));
    CHECK(!FolderGame_IsGameFile(wii / "P-HA8E" / "sys" / "main.dol") && !FolderGame_IsGameFile(wii / "P1212371264" / "sys" / "main.dol"));
    CHECK(Same(Found({ wii }), data) && Same(Found({ wii / "DATA" }), data) && !FolderGame_IsGameFile(wii / "UPDATE" / "sys" / "main.dol") && Install_GameId(data) == "RZ9E01");
    const fs::path wiiTo = hub / "unpacked" / "wii";
    CHECK(install(data, wiiTo) == InstallResult::Ok && Get(wiiTo / "ticket.bin").size() == 0x2A4 && Get(wiiTo / "tmd.bin").size() == 0x208);
    const Data clear = Get(wiiTo / "disc" / "unencrypted.bin");
    CHECK(clear.size() == 0x50000 && clear[0x10] == 9 && clear[0x40003] == 1 && clear[0x4E000] == 8 && Get(wiiTo / "disc" / "region.bin") == Data(0x20, 8));
    CHECK(clear[0x40020] == 0x03 && clear[0x40021] == 0xE0 && !clear[0x40022] && !clear[0x40027]);   // (0F800000 / 4; a game's partition)

    // unpacked right into the folder with the other games, as Dolphin does it: those are still games
    const fs::path mixed = at / "Mixed", mixedDol = mixed / "sys" / "main.dol";
    Unpacked(mixed, "GZ9E01", false);
    std::vector<fs::path> beside = { Put(mixed / "Sky.gb", GameBoy("SKY")), Put(mixed / "Moon.iso", "x"), Put(mixed / "Third" / "Third.iso", "x") };
    const fs::path inside = Put(mixed / "files" / "movie.iso", "x");
    FolderGames games;
    games.Add(mixedDol);
    for (const fs::path& f : beside) CHECK(!games.Holds(f));
    CHECK(games.Holds(inside) && !games.Holds(mixedDol));
    CHECK(Found({ mixed }).empty() && Says("There are 2 games in it"));   // (it and Sky.gb: Moon.iso can't be read, and Third lies deeper)

    // the player stops the copy: nothing is left of it
    {
        InstallProgress progress;
        progress.cancel = true;
        const fs::path stopped = hub / "unpacked" / "stopped";
        CHECK(Install_Run(dol, stopped, progress, error, true) == InstallResult::Canceled && !fs::exists(stopped) && !fs::exists(hub / "unpacked" / "stopped.partial"));
    }
    // a link among its files could bring in anything
    std::error_code ec;
    fs::create_symlink(dol, cube / "files" / "link.bin", ec);
    if (!ec) CHECK(install(dol, hub / "unpacked" / "link") == InstallResult::OpenFailed && error.find("holds a link") != std::string::npos);
    fs::remove(cube / "files" / "link.bin", ec);

    // damaged folders: a sentence, and nothing is installed
    const auto refused = [&](const char* says) {
        const fs::path no = hub / "unpacked" / "no";
        const bool good = install(dol, no) == InstallResult::OpenFailed && error.find(says) != std::string::npos && !fs::exists(no) && Install_OpenError(dol) == error;
        if (!good) printf("  \"%s\" isn't in \"%s\"\n", says, error.c_str());
        return good;
    };
    Put(cube / "files" / "maps" / "sea.bin", Data(5001, 6));
    CHECK(refused("files/maps/sea.bin doesn't have the size"));
    fs::remove(cube / "files" / "maps" / "sea.bin");
    CHECK(refused("has no files/maps/sea.bin"));
    Put(cube / "files" / "maps" / "sea.bin", Data(5000, 6));
    const Data fst = Get(cube / "sys" / "fst.bin");
    const struct { size_t at; uint32_t is; } damage[] = { { 8, 0 }, { 8, 0xFFFFFFFF }, { 8, 600 }, { 12, 0x00FFFFFF }, { 32, 1 }, { 32, 6 }, { 32, 0xFFFFFFFF } };
    for (const auto& d : damage)
    {
        Data bad = fst;
        Word(bad, d.at, d.is);
        Put(cube / "sys" / "fst.bin", bad);
        CHECK(refused("sys/fst.bin"));
    }
    for (size_t cut : { (size_t)0, (size_t)5, (size_t)59, fst.size() - 1 }) CHECK((Put(cube / "sys" / "fst.bin", Data(fst.begin(), fst.begin() + (ptrdiff_t)cut)), refused("sys/fst.bin")));
    Put(cube / "sys" / "fst.bin", fst);
    fs::remove(cube / "sys" / "bi2.bin");
    CHECK(refused("sys/bi2.bin"));
    Put(cube / "sys" / "bi2.bin", Data(0x2000, 2));
    CHECK(install(dol, hub / "unpacked" / "no") == InstallResult::Ok);
    Put(cube / "sys" / "boot.bin", Data(0x43F));   // (cut short: no such folder any more)
    CHECK(!FolderGame_IsGameFile(dol) && Found({ cube }).empty());
}

void FolderGamesTest(const fs::path& hub, int& checks, int& failed)
{
    s_checks = &checks, s_failed = &failed;
    const fs::path at = hub / "files" / "folders";
    AnyFolder(at / "any");
    Xbox(at / "xbox");
    if (Shown("madeup")) ProgramsBeside(at / "beside");
    if (Shown("wiiu")) WiiU(at / "wiiu");
    if (Shown("ps3")) PlayStation3(at / "ps3");
    Discs(at / "discs", hub);
    std::error_code ec;
    fs::remove_all(at, ec), fs::remove_all(hub / "unpacked", ec);
}
