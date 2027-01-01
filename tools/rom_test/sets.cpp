// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_rom_test's part for discs and game folders (runtime/install/rom_sets.h), with images made here: the Saturn's (where the
// program has that console) and the made-up console's (tools/library_console_test, in builds for tests).
#include "../disc_test/make_discs.h"
#include "game.h"
#include "install/folder_games.h"
#include "install/install.h"
#include "install/library_consoles.h"
#include "install/local_games.h"
#include "install/releases.h"
#include "install/rom_disc.h"
#include "install/rom_games.h"
#include "install/rom_parts.h"
#include "install/rom_sets.h"
#include "install/verify.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using make_discs::Data;

static int* s_checks;
static int* s_failed;
#define CHECK(x) (++*s_checks, (x) ? 0 : (++*s_failed, printf("sets, line %d: %s\n", __LINE__, #x)))

static fs::path Put(const fs::path& file, const Data& data)
{
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream(file, std::ios::binary).write((const char*)data.data(), (std::streamsize)data.size());
    return file;
}
static fs::path Put(const fs::path& file, const std::string& text) { return Put(file, Data(text.begin(), text.end())); }
static Data Get(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    return Data(std::istreambuf_iterator<char>(in), {});
}

// ---- a small disc's data track: `first` in sector 0, a file system from 16 on with the files, and empty sectors behind it
struct Listed { std::string name; Data data; };
static void Record(Data& to, const std::string& name, uint32_t sector, uint32_t size, bool folder)
{
    Data r(33);
    const auto both = [&](size_t at, uint32_t v) { for (int i = 0; i < 4; i++) r[at + i] = (uint8_t)(v >> 8 * i), r[at + 7 - i] = (uint8_t)(v >> 8 * i); };
    both(2, sector), both(10, size);
    r[25] = folder ? 2 : 0;
    r[32] = (uint8_t)name.size();
    r.insert(r.end(), name.begin(), name.end());
    if (r.size() & 1) r.push_back(0);
    r[0] = (uint8_t)r.size();
    make_discs::Add(to, r);
}
// folder "": the files lie in the root. base: the disc's sector it begins at, which is what its lists count from
static Data Iso(const Data& first, const std::string& system, const std::string& folder, const std::vector<Listed>& files, uint32_t sectors = 200, uint32_t base = 0)
{
    Data iso(sectors * 2048);
    std::copy(first.begin(), first.end(), iso.begin());
    uint32_t at = folder.empty() ? 21 : 22;
    Data list, root;
    for (Data* l : { &list, &root }) Record(*l, std::string(1, '\0'), base + 20, 2048, true), Record(*l, "\1", base + 20, 2048, true);
    for (const Listed& f : files)
    {
        Record(list, f.name, base + at, (uint32_t)f.data.size(), false);
        std::copy(f.data.begin(), f.data.end(), iso.begin() + at * 2048);
        at += (uint32_t)(f.data.size() + 2047) / 2048;
    }
    if (folder.empty()) root = list;
    else
    {
        Record(root, folder, base + 21, 2048, true);
        std::copy(list.begin(), list.end(), iso.begin() + 21 * 2048);
    }
    std::copy(root.begin(), root.end(), iso.begin() + 20 * 2048);
    uint8_t* v = &iso[16 * 2048];
    std::memcpy(v, "\1CD001\1", 7);
    std::memset(v + 8, ' ', 64);
    std::memcpy(v + 8, system.data(), system.size());
    for (int i = 0; i < 4; i++) v[80 + i] = v[87 - i] = (uint8_t)(sectors >> 8 * i);
    Data r;
    Record(r, std::string(1, '\0'), base + 20, 2048, true);
    std::copy(r.begin(), r.end(), v + 156);
    return iso;
}
// The same as whole sectors
static Data Whole(const Data& iso, int mode = 1)
{
    Data out;
    for (size_t n = 0; n < iso.size() / 2048; n++)
    {
        Data s = make_discs::Raw(n, mode);
        std::copy(iso.begin() + (ptrdiff_t)n * 2048, iso.begin() + (ptrdiff_t)(n + 1) * 2048, s.begin() + (mode == 2 ? 24 : 16));
        make_discs::Add(out, s);
    }
    return out;
}
static Data Packed(const Data& whole)
{
    Data frames;
    for (size_t n = 0; n < whole.size() / 2352; n++)
        make_discs::Add(frames, make_discs::Frame(Data(whole.begin() + (ptrdiff_t)n * 2352, whole.begin() + (ptrdiff_t)(n + 1) * 2352), false));
    return make_discs::Chd(frames, 2448, 2448 * 8, { { make_discs::Tag("CHT2"), "TRACK:1 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:" + std::to_string(whole.size() / 2352) +
                                                       " PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0" } }, true);
}
static std::string Sheet(const std::string& track1, const std::string& track2 = "")
{
    std::string s = "FILE \"" + track1 + "\" BINARY\r\n  TRACK 01 MODE1/2352\r\n    INDEX 01 00:00:00\r\n";
    if (!track2.empty()) s += "FILE \"" + track2 + "\" BINARY\r\n  TRACK 02 AUDIO\r\n    INDEX 01 00:00:00\r\n";
    return s;
}

struct Installed { InstallResult result; fs::path to; std::string error; };
static Installed Install(const fs::path& hub, const fs::path& file)
{
    Installed out;
    InstallProgress progress;
    const std::string id = Install_GameId(file);
    const fs::path to = hub / "games" / LocalGames_FolderFor({ id.empty() ? "x" : id, "", Install_GameTitle(file) }) / "game" / (id.empty() ? "x" : id);
    out.result = Install_Run(file, to, progress, out.error, true, &out.to);
    if (out.result == InstallResult::Ok) CHECK(progress.done == progress.total && progress.total > 0);
    else CHECK(!fs::exists(out.to) && !fs::exists(out.to.string() + ".partial"));
    return out;
}

static void Saturn(const fs::path& hub)
{
    const fs::path files = hub / "discs";
    // the console's header with our own values: title at 0x60, "CD-1/1" at 0x38, where the program goes at 0xF0
    const auto header = [](const char* title, const char* number, uint32_t address) {
        Data h(2048);
        std::memset(h.data(), ' ', 0xE0);
        std::memcpy(&h[0], "SEGA SEGASATURN ", 16);
        std::memcpy(&h[0x10], "OWN TEST", 8);
        std::memcpy(&h[0x38], number, std::strlen(number));
        std::memcpy(&h[0x60], title, std::strlen(title));
        for (int i = 0; i < 4; i++) h[0xF0 + i] = (uint8_t)(address >> 8 * (3 - i));
        return h;
    };
    const Data code = make_discs::User(5);
    const Data one = Iso(header("RING RACE", "CD-1/1", 0x06004000), "SEGA SEGASATURN", "", { { "0RACE.BIN;1", code }, { "DATA.BIN;1", make_discs::User(9) } });
    RomInfo rom;
    std::string error;

    // the same disc packed in four ways is the same game; a track file isn't one of its own
    const fs::path cue = Put(files / "a" / "Ring Race (Europe).cue", Sheet("Ring Race (Track 1).bin", "Ring Race (Track 2).bin"));
    Put(files / "a" / "Ring Race (Track 1).bin", Whole(one));
    Data music;
    for (uint64_t n = 0; n < 20; n++) make_discs::Add(music, make_discs::Music(n));
    Put(files / "a" / "Ring Race (Track 2).bin", music);
    CHECK(Rom_IsFile(cue) && Rom_Read(cue, rom, error) && rom.title == "Ring Race" && rom.region == "Europe" && !std::strcmp(rom.console->console, "saturn"));
    const std::string id = rom.id;
    CHECK(id.size() == 11 && id.compare(0, 3, "SAT") == 0 && Install_GameId(cue) == id && Install_OpenError(cue).empty() && Install_GameTitle(cue) == "Ring Race");
    CHECK(!Rom_IsFile(files / "a" / "Ring Race (Track 1).bin") && !Rom_IsFile(files / "a" / "Ring Race (Track 2).bin"));
    const fs::path iso = Put(files / "b" / "Ring Race.iso", one), bin = Put(files / "b" / "ring_race.bin", Whole(one)), chd = Put(files / "b" / "RR.chd", Packed(Whole(one)));
    for (const fs::path& f : { iso, bin, chd, Put(files / "b" / "Two.img", Whole(one, 2)) }) CHECK(Rom_IsFile(f) && Install_GameId(f) == id);
    Data changed = one;
    changed[100 * 2048] ^= 1;   // (one byte somewhere in the empty part, which no spread sector has to hit: only what is looked at counts)
    changed[21 * 2048 + 7] ^= 1;
    CHECK(Install_GameId(Put(files / "b" / "Other.iso", changed)) != id && !Install_GameId(files / "b" / "Other.iso").empty());

    // installed: the files under their own names, the program for the build step, and what the family opens
    const Installed in = Install(hub, cue);
    CHECK(in.result == InstallResult::Ok && Release_InstalledId(in.to) == id && Install_SourceImage(in.to) == cue);
    CHECK(Rom_MainFile(in.to) == (in.to / "image" / "Ring Race (Europe).cue") && Get(Rom_MainFile(in.to)) == Get(cue));
    CHECK(Get(in.to / "image" / "Ring Race (Track 1).bin") == Whole(one) && Get(in.to / "image" / "Ring Race (Track 2).bin") == music);
    CHECK(Rom_ProgramFile(in.to) == in.to / kRomProgramFile && !fs::exists(in.to / kRetroGameFile) && !fs::exists(in.to / "disc" / "discs.txt"));
    const Data program = Get(in.to / kRomProgramFile);
    CHECK(program.size() == 84 + code.size() && !std::memcmp(program.data(), "\x7F" "ELF\1\2\1", 7) && program[19] == 42 && Data(program.begin() + 84, program.end()) == code);
    std::string title;
    CHECK(rom.console->recognise(program.data(), program.size(), title));   // (what the console takes for one of its programs)
    CHECK(program[24] == 6 && program[25] == 0 && program[26] == 0x40 && program[27] == 0);
    std::string problem;
    CHECK(Install_QuickCheck(in.to, problem) == DataStatus::Ok);
    // "Check all game files" reads all of it, the last byte too
    {
        VerifyProgress check;
        CHECK(Install_FullCheck(in.to, check, problem) == DataStatus::Ok && check.done == check.total && check.total > Whole(one).size() + music.size());
        const fs::path track = in.to / "image" / "Ring Race (Track 1).bin";
        const auto flip = [&] {
            std::fstream f(track, std::ios::binary | std::ios::in | std::ios::out);
            f.seekg(-1, std::ios::end);
            const char last = (char)f.get();
            f.seekp(-1, std::ios::end);
            f.put((char)(last ^ 1));
        };
        flip();
        CHECK(Install_QuickCheck(in.to, problem) == DataStatus::Ok && Install_FullCheck(in.to, check, problem) == DataStatus::Corrupt &&
              problem.find("Ring Race (Track 1).bin has changed") != std::string::npos);
        flip();
        CHECK(Install_FullCheck(in.to, check, problem) == DataStatus::Ok);
    }
    RomInfo again;
    CHECK(Rom_ReadInstall(in.to, again) && again.id == id && again.title == "Ring Race" && again.region == "Europe");
    LocalGames_Rescan();
    if (kGameCount > 1) CHECK(Release_Find(id) && RomConsole_Of(Release_Find(id)->gameInfo) == rom.console);
    InstallProgress anew;
    CHECK(Install_Run(chd, in.to, anew, error, true) == InstallResult::Ok && Rom_MainFile(in.to).filename() == "RR.chd" && !fs::exists(in.to / "image" / "Ring Race (Track 1).bin"));   // (again, from the .chd)
    // damaged afterwards
    fs::resize_file(Rom_MainFile(in.to), 100);
    CHECK(Install_QuickCheck(in.to, problem) == DataStatus::Corrupt && problem.find("RR.chd") != std::string::npos);
    fs::remove(Rom_MainFile(in.to));
    CHECK(Install_QuickCheck(in.to, problem) == DataStatus::Missing);
    // stopped on the way
    {
        InstallProgress progress;
        progress.cancel = true;
        const fs::path to = hub / "games" / "Stopped" / "game" / id;
        CHECK(Install_Run(cue, to, progress, error, true) == InstallResult::Canceled && !fs::exists(to) && !fs::exists(to.string() + ".partial"));
    }

    // another disc under the same list: read again, not taken from memory
    {
        const Data other = Iso(header("RING RACE", "CD-1/1", 0x06004000), "SEGA SEGASATURN", "", { { "0RACE.BIN;1", make_discs::User(77) } }, 210);
        const fs::path list = Put(files / "s" / "Swap.cue", Sheet("Swap.bin")), track = Put(files / "s" / "Swap.bin", Whole(one));
        CHECK(Install_GameId(list) == id);
        Put(track, Whole(other));
        CHECK(!Install_GameId(list).empty() && Install_GameId(list) != id);
        const Installed swapped = Install(hub, list);
        CHECK(swapped.result == InstallResult::Ok && Release_InstalledId(swapped.to) != id && Get(swapped.to / kRomProgramFile) != program);
        // the marker's main file is only followed inside the install
        const Data marker = Get(swapped.to / kReleaseMarker);
        std::string text(marker.begin(), marker.end());
        const size_t at = text.find("main image/");
        CHECK(at != std::string::npos && !RomSet_MainOf(swapped.to).empty());
        for (const char* away : { "main ../../../outside.bin", "main image/../../x.bin", "main /outside.bin" })
        {
            std::string changed_marker = text;
            changed_marker.replace(at, changed_marker.find('\n', at) - at, away);
            Put(swapped.to / kReleaseMarker, changed_marker);
            CHECK(RomSet_MainOf(swapped.to).empty() && Install_QuickCheck(swapped.to, problem) != DataStatus::Ok);
        }
        fs::remove_all(swapped.to.parent_path().parent_path());
    }

    // a game of thousands of files (Wii U): its check reads the folders' lists. Every file still counts, whatever its name
    {
        const fs::path to = hub / "games" / "Many" / "game" / "MANY0001";
        std::string marker = "MANY0001\nmain folder/code/a.rpx\n";
        const auto name = [](int n) { return "folder/" + std::string(n % 3 ? "content/s\xC3\xBC" "d " : "code/") + std::to_string(n % 40) + "/f" + std::to_string(n) + ".bin"; };
        const auto at = [&](const std::string& file) { return to / fs::path(std::u8string(file.begin(), file.end())); };
        Put(at("folder/code/a.rpx"), "program");
        marker += "file 7 00000000 folder/code/a.rpx\n";
        const int count = 3000;
        for (int n = 0; n < count; n++)
        {
            Put(at(name(n)), std::string((size_t)(n % 50), 'x'));
            marker += std::format("file {} 00000000 {}\n", n % 50, name(n));
        }
        Put(to / kReleaseMarker, marker);
        bool missing = true;
        const auto start = std::chrono::steady_clock::now();
        CHECK(RomSet_CheckInstall(to, missing, problem) && !missing);
        const auto took = std::chrono::steady_clock::now() - start;
        uintmax_t all = 0;
        const auto each = std::chrono::steady_clock::now();
        for (int n = 0; n < count; n++) all += fs::file_size(at(name(n)));
        printf("  %d files: checked in %.1f ms (asked one by one: %.1f ms, %d bytes)\n", count, std::chrono::duration<double, std::milli>(took).count(),
               std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - each).count(), (int)all);
        for (const int n : { 0, 1, 1499, count - 1 })
        {
            const std::string was((size_t)(n % 50), 'x');
            Put(at(name(n)), was + "y");
            CHECK(!RomSet_CheckInstall(to, missing, problem) && !missing && problem.find(name(n) + " has changed") == 0);
            fs::remove(at(name(n)));
            CHECK(!RomSet_CheckInstall(to, missing, problem) && !missing && problem.find(name(n) + " is missing") == 0);
            Put(at(name(n)), was);
            CHECK(RomSet_CheckInstall(to, missing, problem));
        }
        fs::remove(at("folder/code/a.rpx"));
        CHECK(!RomSet_CheckInstall(to, missing, problem) && missing);
        fs::remove_all(hub / "games" / "Many");
    }

    // two discs of one game, beside each other or in folders of their own: one game, whichever is picked
    for (const bool apart : { false, true })
    {
        const fs::path at = files / (apart ? "d" : "c");
        const Data d1 = Iso(header("LONG WAY", "CD-1/2", 0x06004000), "SEGA SEGASATURN", "", { { "1.BIN;1", make_discs::User(1) } });
        const Data d2 = Iso(header("LONG WAY", "CD-2/2", 0x06004000), "SEGA SEGASATURN", "", { { "1.BIN;1", make_discs::User(2) } });
        const fs::path f1 = at / (apart ? "Long Way (Disc 1)/disc.iso" : "Long Way (Disc 1).iso"), f2 = at / (apart ? "Long Way (Disc 2)/disc.iso" : "Long Way (Disc 2).iso");
        Put(f2, d2);
        CHECK(Install_GameId(f2).empty() && Install_OpenError(f2).find("this is disc 2 of 2: put disc 1 beside it") != std::string::npos);
        Put(f1, d1);
        Put(at / "Long Way (Disc 3).iso", one);   // (other games under such a name stay out: a single disc, and another set's disc 2)
        Put(at / "Long Way (Disc 22).iso", Iso(header("SHORT WAY", "CD-2/2", 0x06004000), "SEGA SEGASATURN", "", { { "1.BIN;1", make_discs::User(3) } }));
        CHECK(!Install_GameId(f1).empty() && Install_GameId(f1) == Install_GameId(f2));
        const Installed both = Install(hub, f2);
        CHECK(both.result == InstallResult::Ok && Get(both.to / "image" / "1" / f1.filename()) == d1 && Get(both.to / "image" / "2" / f2.filename()) == d2);
        CHECK(Rom_MainFile(both.to) == both.to / "image" / "1" / f1.filename());
        const Data list = Get(both.to / "disc" / "discs.txt");
        CHECK(std::string(list.begin(), list.end()) == "image/1/" + f1.filename().string() + "\nimage/2/" + f2.filename().string() + "\n");
        CHECK(Install_QuickCheck(both.to, problem) == DataStatus::Ok);
        fs::remove_all(both.to.parent_path().parent_path());
        // disc 2 isn't there: installed, and the player is told
        fs::remove(f2);
        InstallProgress alone;
        CHECK(Install_Run(f1, both.to, alone, error, true) == InstallResult::Ok && alone.note.find("(missing: 2)") != std::string::npos);
        fs::remove_all(both.to.parent_path().parent_path());
    }

    // what can't be played, each with its reason, and nothing installed
    const auto says = [&](const fs::path& file, const char* what) {
        const Installed no = Install(hub, file);
        const bool ok = no.result == InstallResult::OpenFailed && no.error.find(what) != std::string::npos && Install_OpenError(file) == no.error &&
                        Rom_Instead(file) == no.error && Install_GameId(file).empty();
        if (!ok) printf("  %s: %s\n", file.filename().string().c_str(), no.error.c_str());
        return ok;
    };
    CHECK(says(Put(files / "e" / "Gone.cue", Sheet("Gone.bin")), "needs the file Gone.bin"));
    // (a list never leads out of its own folder: only the name behind the last / or \\ counts, and it has to lie beside the list)
    Put(files / "Outside.bin", Whole(one));
    for (const char* name : { "../Outside.bin", "..\\Outside.bin", "/Outside.bin", "C:\\Outside.bin" })
        CHECK(says(Put(files / "e" / "Way.cue", Sheet(name)), "needs the file Outside.bin"));
    CHECK(says(Put(files / "e" / "Way.cue", Sheet((fs::absolute(files) / "Outside.bin").string())), "needs the file Outside.bin"));
    std::error_code link;
    fs::create_symlink(fs::absolute(files) / "Outside.bin", files / "e" / "Linked.bin", link);
    if (!link) CHECK(says(Put(files / "e" / "Linked.cue", Sheet("Linked.bin")), "a link to another folder"));   // (Windows lets few users make one)
    CHECK(says(Put(files / "e" / "Text.cue", std::string("no tracks at all")), "no tracks"));
    Data cut = Whole(one);
    cut.resize(120 * 2352);
    Put(files / "e" / "Cut.bin", cut);
    CHECK(says(Put(files / "e" / "Cut.cue", Sheet("Cut.bin")), "cut off"));
    // (a file system that counts the music behind the first track as well: whole with that track there)
    Put(files / "e" / "Rest.bin", Data(Whole(one).size() - cut.size()));
    CHECK(Rom_Instead(Put(files / "e" / "Two.cue", Sheet("Cut.bin", "Rest.bin"))).empty());
    cut.resize(21 * 2352);
    Put(files / "e" / "Short.bin", cut);
    CHECK(says(Put(files / "e" / "Short.cue", Sheet("Short.bin")), "can't be read"));
    Put(files / "e" / "Away.bin", Whole(Iso(header("AWAY", "CD-1/1", 0x01000000), "SEGA SEGASATURN", "", { { "A.BIN;1", code } })));
    CHECK(says(Put(files / "e" / "Away.cue", Sheet("Away.bin")), "doesn't fit"));
    Put(files / "e" / "Empty.bin", Whole(Iso(header("EMPTY", "CD-1/1", 0x06004000), "SEGA SEGASATURN", "", {})));
    CHECK(says(Put(files / "e" / "Empty.cue", Sheet("Empty.bin")), "no program"));
    Put(files / "e" / "Song.bin", music);
    CHECK(says(Put(files / "e" / "Song.cue", std::string("FILE \"Song.bin\" BINARY\n TRACK 01 AUDIO\n INDEX 01 00:00:00\n")), "music CD"));
    Data mega(2048);
    std::memcpy(mega.data(), "SEGADISCSYSTEM", 14);
    Put(files / "e" / "Mega.bin", Whole(Iso(mega, "MEGA_CD", "", { { "A.BIN;1", code } })));
    CHECK(says(Put(files / "e" / "Mega.cue", Sheet("Mega.bin")), "Mega-CD"));
    std::memcpy(mega.data(), "SEGA SEGAKATANA SEGA ENTERPRISES", 32);
    Put(files / "e" / "Dream.bin", Whole(Iso(mega, "", "", { { "A.BIN;1", code } })));
    CHECK(!LibraryConsole_Find("dc") ? says(Put(files / "e" / "Dream.cue", Sheet("Dream.bin")), "a Dreamcast disc") : true);
    CHECK(Rom_Instead(Put(files / "e" / "track03.bin", mega)).find("Mega-CD") == std::string::npos);
    Put(files / "e" / "Films.bin", Whole(Iso(Data(2048), "LINUX", "", { { "A.BIN;1", code } })));
    CHECK(says(Put(files / "e" / "Films.cue", Sheet("Films.bin")), "not a game of a console"));
    Data broken = Packed(Whole(one));
    for (size_t i = broken.size() / 3; i < broken.size() / 3 + 400; i++) broken[i] ^= 0x5A;
    CHECK(says(Put(files / "e" / "Broken.chd", broken), "damaged") || says(files / "e" / "Broken.chd", "can't be read"));
    // and an image that is nobody's here stays with the other readers
    CHECK(!Rom_IsFile(Put(files / "e" / "Plain.iso", Data(40 * 2048, 1))) && !Rom_IsFile(files / "e" / "Films.bin"));
    fs::remove_all(files);
}

// The PlayStation's discs: SYSTEM.CNF names the program (runtime/ps1/ps1_boot.h; its own test is recomparch_ps1_disc_test)
static void PlayStation(const fs::path& hub)
{
    const fs::path files = hub / "discs";
    const auto text = [](const std::string& s) { return Data(s.begin(), s.end()); };
    Data program(0x1000);   // "PS-X EXE": a header of 2 KB, then 2 KB of the program
    std::memcpy(program.data(), "PS-X EXE", 8);
    program[0x1D] = 8, program[0x800] = 1;
    const auto disc = [&](const std::string& name, const std::string& cnf, const Data& exe, uint8_t seed) {
        Data d = Iso(Data(2048), "PLAYSTATION", "", { { "SYSTEM.CNF;1", text(cnf) }, { "SLUS_987.65;1", exe }, { "DATA.BIN;1", make_discs::User(seed) } });
        std::copy(name.begin(), name.end(), d.begin() + 16 * 2048 + 40);
        return d;
    };
    const std::string boot = "BOOT = cdrom:\\SLUS_987.65;1\r\nSTACK = 801FFFF0\r\n";
    const Data one = disc("STAR FIELD", boot, program, 9);
    Data music;
    for (uint64_t n = 0; n < 20; n++) make_discs::Add(music, make_discs::Music(n));
    std::string error, problem;
    RomInfo rom;

    // one game, however it is packed; a track file isn't one of its own
    const fs::path cue = Put(files / "a" / "Star Field (USA).cue", Sheet("Star Field (Track 1).bin", "Star Field (Track 2).bin"));
    Put(files / "a" / "Star Field (Track 1).bin", Whole(one, 2));
    Put(files / "a" / "Star Field (Track 2).bin", music);
    CHECK(Rom_IsFile(cue) && Rom_Read(cue, rom, error) && rom.title == "Star Field" && rom.region == "USA" && !std::strcmp(rom.console->console, "ps1"));
    const std::string id = rom.id;
    CHECK(id.compare(0, 3, "PSX") == 0 && !Rom_IsFile(files / "a" / "Star Field (Track 1).bin"));
    for (const fs::path& f : { Put(files / "b" / "S.iso", one), Put(files / "b" / "S2.bin", Whole(one, 2)), Put(files / "b" / "S3.chd", Packed(Whole(one, 2))) })
        CHECK(Rom_IsFile(f) && Install_GameId(f) == id && Install_OpenError(f).empty());
    CHECK(Install_GameId(Put(files / "b" / "Other.iso", disc("STAR FIELD", boot, program, 8))) != id);

    // installed: its files, and the program for the build step as the PlayStation's build step takes any
    const Installed in = Install(hub, cue);
    CHECK(in.result == InstallResult::Ok && Rom_MainFile(in.to) == in.to / "image" / "Star Field (USA).cue" && Get(Rom_ProgramFile(in.to)) == program);
    CHECK(Get(in.to / "image" / "Star Field (Track 1).bin") == Whole(one, 2) && Get(in.to / "image" / "Star Field (Track 2).bin") == music && Install_QuickCheck(in.to, problem) == DataStatus::Ok);
    fs::remove_all(in.to.parent_path().parent_path());

    // two discs of a game whose own names say so
    const fs::path f1 = Put(files / "c" / "Long Way (Disc 1).iso", disc("LONG_WAY_DISC1", boot, program, 1)), f2 = Put(files / "c" / "Long Way (Disc 2).iso", disc("LONG_WAY_DISC2", boot, program, 2));
    CHECK(!Install_GameId(f1).empty() && Install_GameId(f1) == Install_GameId(f2));
    const Installed both = Install(hub, f2);
    CHECK(both.result == InstallResult::Ok && Rom_MainFile(both.to) == both.to / "image" / "1" / f1.filename() && fs::exists(both.to / "image" / "2" / f2.filename()) && fs::exists(both.to / "disc" / "discs.txt"));
    fs::remove_all(both.to.parent_path().parent_path());

    // discs that say nothing themselves: the number in brackets in the file's name, or in its folder's, tells which one it is
    struct Names { const char *one, *two, *stranger; };
    int turn = 0;
    for (const Names& n : { Names{ "Far Road (USA) (Disc 1).iso", "Far Road (USA) (Disc 2).iso", "Far Road (USA) (Disc 3) (Demo).iso" },
                            Names{ "Far Road 2 [CD1].iso", "Far Road 2 [CD2].iso", "Far Road 3 [CD2].iso" },
                            Names{ "Far Road (Disk 1 of 2)/game.iso", "Far Road (Disk 2 of 2)/game.iso", "Near Road (Disk 2 of 2)/game.iso" } })
    {
        const fs::path at = files / ("n" + std::to_string(turn++));
        const Data d1 = disc("SAME", boot, program, 11), d2 = disc("SAME", boot, program, 12);
        const fs::path n2 = Put(at / n.two, d2);
        // disc 2 without disc 1: a game of its own, and the player is told
        const std::string own = Install_GameId(n2);
        InstallProgress single;
        fs::path to = hub / "games" / "Single" / "game" / own;
        CHECK(!own.empty() && Install_Run(n2, to, single, error, true) == InstallResult::Ok && single.note.find("This is disc 2 of ") == 0 && !fs::exists(to / "disc" / "discs.txt"));
        fs::remove_all(hub / "games" / "Single");
        // with it: one game, disc 1's, whichever is picked; another game's disc stays out
        const fs::path n1 = Put(at / n.one, d1);
        Put(at / n.stranger, disc("SAME", boot, program, 13));
        const std::string whole = Install_GameId(n1);
        CHECK(!whole.empty() && whole != own && Install_GameId(n2) == whole && Install_GameId(at / n.stranger) != whole);
        const Installed two = Install(hub, n2);
        const Data list = Get(two.to / "disc" / "discs.txt");
        CHECK(two.result == InstallResult::Ok && Get(Rom_MainFile(two.to)) == d1 && std::count(list.begin(), list.end(), '\n') == 2 && Get(two.to / "image" / "2" / n2.filename()) == d2);
        fs::remove_all(two.to.parent_path().parent_path());
        // disc 1 alone
        fs::remove(n2);
        InstallProgress first;
        to = hub / "games" / "First" / "game" / whole;
        CHECK(Install_Run(n1, to, first, error, true) == InstallResult::Ok && first.note.find("has several discs, and only 1 of them is here (missing: 2)") != std::string::npos);
        fs::remove_all(hub / "games" / "First");
    }
    // three discs, by their file's names and by their own: whole whichever is picked, also when the middle one comes last
    for (const bool own : { false, true })
    {
        const fs::path at = files / (own ? "3b" : "3a");
        std::vector<Data> data;
        std::vector<fs::path> three;
        for (int n = 1; n <= 3; n++)
        {
            const std::string number = std::to_string(n);
            data.push_back(disc(own ? "LAST_LIGHT_DISC" + number : "SAME", boot, program, (uint8_t)(30 + n)));
            three.push_back(at / (own ? "last light " + number + ".iso" : "Last Light (Disc " + number + ").iso"));   // (own: the name says no disc)
        }
        for (const int n : { 0, 2, 1 })
        {
            Put(three[n], data[n]);
            if (n != 2) continue;
            // the second isn't there yet: installed, and the player is told which one is missing
            InstallProgress gap;
            const fs::path to = hub / "games" / "Gap" / "game" / Install_GameId(three[0]);
            CHECK(Install_Run(three[0], to, gap, error, true) == InstallResult::Ok && gap.note.find("only 2 of them are here (missing: 2)") != std::string::npos);
            fs::remove_all(hub / "games" / "Gap");
        }
        const std::string id3 = Install_GameId(three[0]);
        CHECK(!id3.empty() && Install_GameId(three[1]) == id3 && Install_GameId(three[2]) == id3);
        for (const fs::path& picked : three)
        {
            const Installed all = Install(hub, picked);
            const Data list = Get(all.to / "disc" / "discs.txt");
            CHECK(all.result == InstallResult::Ok && Release_InstalledId(all.to) == id3 && Get(Rom_MainFile(all.to)) == data[0] && std::count(list.begin(), list.end(), '\n') == 3);
            for (int n = 0; n < 3; n++) CHECK(Get(all.to / "image" / std::to_string(n + 1) / three[n].filename()) == data[n]);
            fs::remove_all(all.to.parent_path().parent_path());
        }
    }
    // (without brackets it may be part of the title: two games)
    const fs::path t1 = Put(files / "t" / "Sampler Disc 1.iso", disc("SAME", boot, program, 21)), t2 = Put(files / "t" / "Sampler Disc 2.iso", disc("SAME", boot, program, 22));
    CHECK(!Install_GameId(t1).empty() && !Install_GameId(t2).empty() && Install_GameId(t1) != Install_GameId(t2));
    // (nor does a number in brackets count that more words follow)
    const fs::path w1 = Put(files / "t" / "Sampler (CD 1 Remix).iso", disc("SAME", boot, program, 23)), w2 = Put(files / "t" / "Sampler (CD 2 Remix).iso", disc("SAME", boot, program, 24));
    CHECK(!Install_GameId(w1).empty() && !Install_GameId(w2).empty() && Install_GameId(w1) != Install_GameId(w2));

    // a disc without the licence text plays, but the player is told what doesn't; one that has it (ours says only what is looked for) needs no word
    {
        Data licensed = one;
        const std::string words = "Licensed  by          (a made-up text) Amer  ica ";
        std::copy(words.begin(), words.end(), licensed.begin() + 4 * 2048);
        for (const bool has : { false, true })
        {
            InstallProgress progress;
            const fs::path file = Put(files / "l" / (has ? "With.iso" : "Without.iso"), has ? licensed : one), to = hub / "games" / "Text" / "game" / Install_GameId(file);
            CHECK(Install_Run(file, to, progress, error, true) == InstallResult::Ok && (has ? progress.note.empty() : progress.note.find("no PlayStation licence text") != std::string::npos));
            fs::remove_all(hub / "games" / "Text");
        }
    }

    // not one, or not whole: the reason, and nothing installed
    const auto says = [&](const fs::path& file, const char* what) {
        const Installed no = Install(hub, file);
        const bool ok = no.result == InstallResult::OpenFailed && no.error.find(what) != std::string::npos && Install_OpenError(file) == no.error && Install_GameId(file).empty();
        if (!ok) printf("  %s: %s\n", file.filename().string().c_str(), no.error.c_str());
        return ok;
    };
    CHECK(says(Put(files / "d" / "Newer.iso", disc("NEWER", "BOOT2 = cdrom0:\\SLUS_987.65;1\r\n", program, 1)), "PlayStation 2 disc"));
    CHECK(says(Put(files / "d" / "Gone.iso", disc("GONE", "BOOT = cdrom:\\GONE.EXE;1\r\n", program, 1)), "isn't on it"));
    CHECK(says(Put(files / "d" / "Wrong.iso", disc("WRONG", boot, make_discs::User(3), 1)), "can't be read"));
    Data cut = Whole(one, 2);
    cut.resize(120 * 2352);
    Put(files / "d" / "Cut.bin", cut);
    CHECK(says(Put(files / "d" / "Cut.cue", Sheet("Cut.bin")), "cut off"));
    CHECK(says(Put(files / "d" / "None.cue", Sheet("None.bin")), "needs the file None.bin"));
    fs::remove_all(files);
}

static void Dreamcast(const fs::path& hub)
{
    const fs::path files = hub / "dreamcast";
    const auto header = [](const char* title, const char* number, const char* program) {
        Data h(2048);
        std::memset(h.data(), ' ', 0x100);
        std::memcpy(&h[0], "SEGA SEGAKATANA ", 16);
        std::memcpy(&h[0x20], "0000 GD-ROM", 11);
        std::memcpy(&h[0x2B], number, 3);
        std::memcpy(&h[0x40], "TEST-0001", 9);
        std::memcpy(&h[0x60], program, std::strlen(program));
        std::memcpy(&h[0x80], title, std::strlen(title));
        return h;
    };
    Data code;                                      // (more than one of the pieces it is stored in on a CD)
    for (uint64_t n = 0; n < 40; n++) make_discs::Add(code, make_discs::User(3 + n));
    RomInfo rom;
    std::string error, title;
    // a GD-ROM: the game is in the second area, and what the first one holds is no reason for anything
    const auto gdi = [&](const std::string& name, const Data& game) {
        Put(files / (name + "1.bin"), Whole(Iso(header("NOT THIS", "1/1", "NOT.BIN"), "", "", {})));
        Put(files / (name + "3.bin"), Whole(game));
        return Put(files / (name + ".gdi"), "2\n1 0 4 2352 \"" + name + "1.bin\" 0\n2 45000 4 2352 \"" + name + "3.bin\" 0\n");
    };
    const Data one = Iso(header("NIGHT DRIVE", "1/1", "1ST_READ.BIN"), "", "", { { "1ST_READ.BIN;1", code }, { "DATA.BIN;1", make_discs::User(9) } }, 200, 45000);
    const fs::path disc = gdi("own", one);
    CHECK(Rom_IsFile(disc) && Rom_Read(disc, rom, error) && rom.title == "own" && !std::strcmp(rom.console->console, "dc") && rom.id.compare(0, 2, "DC") == 0);
    const Installed in = Install(hub, disc);
    CHECK(in.result == InstallResult::Ok && Rom_MainFile(in.to) == in.to / "image" / "own.gdi" && Get(in.to / "image" / "own3.bin") == Whole(one));
    const Data program = Get(in.to / kRomProgramFile);
    CHECK(rom.console->recognise(program.data(), program.size(), title) && program.size() == 84 + code.size() && Data(program.begin() + 84, program.end()) == code);
    // an image of its game's area alone is the same program; on an ordinary CD the program is stored in another order
    const auto stored = [&](const fs::path& file) {
        const Installed at = Install(hub, file);
        const Data p = at.result == InstallResult::Ok ? Get(at.to / kRomProgramFile) : Data(84);
        return Data(p.begin() + 84, p.end());
    };
    CHECK(stored(Put(files / "Area.iso", one)) == code);
    const Data cd = Iso(header("NIGHT DRIVE", "1/1", "1ST_READ.BIN"), "", "", { { "1ST_READ.BIN;1", code } }, 200, 11702);
    const Data other = stored(Put(files / "Second.iso", cd));
    Data a = other, b = code;
    std::sort(a.begin(), a.end()), std::sort(b.begin(), b.end());
    CHECK(other.size() == code.size() && other != code && a == b);
    CHECK(stored(Put(files / "Second.cdi", make_discs::Cdi({ { 1, 0, 2, 150, 0, Data(452 * 2352) }, { 2, 1, 0, 150, 11702, [&] { Data d(150 * 2048); make_discs::Add(d, cd); return d; }() } }, 0x80000006))) == other);
    // two discs of one game
    const auto two = [&](const char* number, uint64_t what) {
        return Iso(header("FAR ROAD", number, "1ST_READ.BIN"), "", "", { { "1ST_READ.BIN;1", make_discs::User(what) } }, 200, 45000);
    };
    const fs::path d1 = gdi("Far Road (Disc 1)", two("1/2", 1)), d2 = gdi("Far Road (Disc 2)", two("2/2", 2));
    CHECK(!Install_GameId(d1).empty() && Install_GameId(d1) == Install_GameId(d2));
    // what can't be played
    const auto says = [&](const fs::path& file, const char* what) {
        const Installed no = Install(hub, file);
        const bool ok = no.result == InstallResult::OpenFailed && no.error.find(what) != std::string::npos && no.error.back() != '.';
        if (!ok) printf("  %s: %s\n", file.filename().string().c_str(), no.error.c_str());
        return ok;
    };
    Data saturn(2048);
    std::memcpy(saturn.data(), "SEGA SEGASATURN ", 16);
    const fs::path not_ours = gdi("saturn", Iso(saturn, "", "", {}, 200, 45000));
    CHECK(says(not_ours, "") && Install_OpenError(not_ours).find("Dreamcast disc") == std::string::npos);
    // (its first area is a Dreamcast's, and one track by itself is, too: neither is "a Dreamcast disc, which can't be played yet" here)
    CHECK(Rom_Instead(files / "saturn1.bin").find("can't be played yet") == std::string::npos && !Rom_IsFile(files / "saturn1.bin"));
    CHECK(says(gdi("cut", Data(one.begin(), one.begin() + 30 * 2048)), "(1ST_READ.BIN) can't be read"));
    CHECK(says(gdi("start", Data(one.begin(), one.begin() + 10 * 2048)), "list of files can't be read"));
    CHECK(says(gdi("gone", Iso(header("X", "1/1", "OTHER.BIN"), "", "", { { "1ST_READ.BIN;1", code } }, 200, 45000)), "(OTHER.BIN) isn't there"));
    CHECK(says(gdi("empty", Iso(header("X", "1/1", "1ST_READ.BIN"), "", "", { { "1ST_READ.BIN;1", Data{} } }, 200, 45000)), "doesn't fit"));
    CHECK(says(gdi("windows", Iso(header("X", "1/1", "0WINCEOS.BIN"), "", "", { { "0WINCEOS.BIN;1", code } }, 200, 45000)), "Windows CE"));
    CHECK(says(Put(files / "none.cdi", Data(5000)), "a kind of CDI file"));
    fs::remove_all(files);
}

// The PlayStation 2's: SYSTEM.CNF names the program. A PlayStation's disc has the same system name and the same file.
static void Ps2(const fs::path& hub)
{
    const fs::path files = hub / "ps2";
    const auto text = [](const std::string& s) { return Data(s.begin(), s.end()); };
    const Listed cnf = { "SYSTEM.CNF;1", text("BOOT2 = cdrom0:\\MAIN.ELF;1\r\nVER = 1.00\r\n") };
    Data elf(5000);
    const uint8_t head[20] = { 0x7F, 'E', 'L', 'F', 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 8, 0 };
    std::memcpy(elf.data(), head, sizeof(head));
    elf[36] = 1, elf[37] = 0x40, elf[38] = 0x92, elf[39] = 0x20;
    const Data one = Iso(Data(2048), "PLAYSTATION", "", { cnf, { "MAIN.ELF;1", elf }, { "DATA.BIN;1", make_discs::User(9) } });
    RomInfo rom;
    std::string error, problem;
    // as .iso, .cue with .bin, and .chd the same game
    const fs::path iso = Put(files / "Own Game (Europe).iso", one), cue = Put(files / "Own.cue", Sheet("Own.bin")), chd = Put(files / "Own.chd", Packed(Whole(one)));
    Put(files / "Own.bin", Whole(one));
    CHECK(Rom_IsFile(iso) && Rom_Read(iso, rom, error) && rom.title == "Own Game" && rom.region == "Europe" && !std::strcmp(rom.console->console, "ps2"));
    const std::string id = rom.id;
    CHECK(id.compare(0, 3, "PS2") == 0 && Install_GameId(cue) == id && Install_GameId(chd) == id && !Rom_IsFile(files / "Own.bin"));
    const Installed in = Install(hub, cue);
    CHECK(in.result == InstallResult::Ok && Rom_MainFile(in.to) == in.to / "image" / "Own.cue" && Get(in.to / kRomProgramFile) == elf && Install_QuickCheck(in.to, problem) == DataStatus::Ok);
    std::string title;
    CHECK(rom.console->recognise(elf.data(), elf.size(), title));   // (what the build step gets is one of its programs)
    // what can't be played
    const auto says = [&](const char* name, const Data& data, const char* what) {
        const fs::path file = Put(files / name, data);
        const Installed no = Install(hub, file);
        const bool ok = no.result == InstallResult::OpenFailed && no.error.find(what) != std::string::npos && Install_GameId(file).empty();
        if (!ok) printf("  %s: %s\n", name, no.error.c_str());
        return ok;
    };
    CHECK(says("Gone.iso", Iso(Data(2048), "PLAYSTATION", "", { cnf }), "can't be read"));
    CHECK(says("Locked.iso", Iso(Data(2048), "PLAYSTATION", "", { cnf, { "MAIN.ELF;1", make_discs::User(3) } }), "encrypted or damaged"));
    Data cut = one;
    cut.resize(22 * 2048);
    CHECK(says("Short.iso", cut, "cut off"));
    cut = one;
    cut.resize(120 * 2048);
    CHECK(says("Cut.iso", cut, "cut off"));
    // a PlayStation's disc isn't one of these
    const fs::path ps1 = Put(files / "PS1.cue", Sheet("PS1.bin"));
    Put(files / "PS1.bin", Whole(Iso(Data(2048), "PLAYSTATION", "", { { "SYSTEM.CNF;1", text("BOOT = cdrom:\\MAIN.EXE;1\r\n") }, { "MAIN.EXE;1", elf } }), 2));
    CHECK(!Rom_Read(ps1, rom, error) || std::strcmp(rom.console->console, "ps2"));
    fs::remove_all(files);
}

// PlayStation 2 programs (.elf) with their data beside them
static void Ps2Folders(const fs::path& hub)
{
    const fs::path files = hub / "ps2 folders";
    const auto program = [](const std::string& names, uint8_t seed = 0) {
        Data elf(5000, seed);
        const uint8_t head[20] = { 0x7F, 'E', 'L', 'F', 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 8, 0 };
        std::memcpy(elf.data(), head, sizeof(head));
        elf[36] = 1, elf[37] = 0x40, elf[38] = 0x92, elf[39] = 0x20;
        std::memcpy(&elf[200], names.data(), names.size());
        return elf;
    };
    RomInfo rom;
    std::string error, problem;
    // what an install of the file alone is, which is what every version until now made of it: rom.bin and the ID of the file
    const Data elf = program("host:data/level1.bin");
    const fs::path main = Put(files / "Kite stuff" / "own_kite.elf", elf);
    const Installed alone = Install(hub, main);
    CHECK(Rom_Read(main, rom, error) && rom.title == "own kite" && alone.result == InstallResult::Ok && Get(alone.to / kRetroGameFile) == elf && alone.to.filename() == rom.id);
    RomCrc32 crc;
    crc.Add(elf.data(), elf.size());
    const std::string id = rom.id;
    CHECK(id == "PS2" + crc.Text());
    const fs::path save = Put(alone.to.parent_path().parent_path() / "saves" / "memory_card_1.ps2", std::string("a save"));
    // with its data beside it, it is the same game: the same ID (so the list of games has it once) and name. Installed again it gets its files,
    // in the same place, and the save stays
    Put(main.parent_path() / "data" / "level1.bin", std::string("level")), Put(main.parent_path() / "readme.txt", std::string("made up"));
    const auto note = [&](const fs::path& file) {
        RomSet set;
        return Rom_Read(file, rom, error, nullptr, &set) ? (set.files.empty() ? "alone: " : "whole: ") + set.note : "not read: " + error;
    };
    CHECK(note(main) == "whole: " && rom.id == id && rom.title == "own kite" && Install_GameId(main) == id);
    const Installed whole = Install(hub, main);
    CHECK(whole.result == InstallResult::Ok && whole.to == alone.to && Rom_MainFile(whole.to) == whole.to / "folder" / "own_kite.elf" && Get(Rom_ProgramFile(whole.to)) == elf);
    CHECK(Get(whole.to / "folder" / "data" / "level1.bin").size() == 5 && !fs::exists(whole.to / kRetroGameFile) && Get(save).size() == 6 && Install_QuickCheck(whole.to, problem) == DataStatus::Ok);
    CHECK(Release_InstalledId(whole.to) == id);
    // stopped in the middle: the install that was there stays as it was, and nothing half is left
    {
        InstallProgress progress;
        progress.cancel = true;
        CHECK(Install_Run(main, whole.to, progress, error, true) == InstallResult::Canceled && !fs::exists(whole.to.string() + ".partial") && Install_QuickCheck(whole.to, problem) == DataStatus::Ok);
    }
    // the folder is the game, for the one who picks it and for a scan
    fs::path found;
    CHECK(FolderGame_Find({ files / "Kite stuff" }, found, error) && found.filename() == "own_kite.elf" && FolderGame_Root(main).filename() == "Kite stuff");
    // a folder that holds something else, or can't be taken, is no reason to refuse the program: it is installed alone as before, and the player hears why
    for (const char* other : { "Other.iso", "Other.gba", "second.elf", "data/roms/Other.sfc" })
    {
        Put(main.parent_path() / other, std::string("x"));
        const std::string said = note(main);
        CHECK(said.rfind("alone: Only the program was installed", 0) == 0 && said.find("(" + fs::path(other).filename().string() + ")") != std::string::npos && said.find("(data)") != std::string::npos && rom.id == id);
        fs::remove(main.parent_path() / other);
    }
    std::error_code link;
    fs::create_symlink(fs::absolute(save), main.parent_path() / "data" / "away.bin", link);
    if (!link)
    {
        CHECK(note(main).rfind("alone: Only own_kite.elf was installed", 0) == 0 && error.empty() && note(main).find("(away.bin)") != std::string::npos && rom.id == id);
        const Installed again = Install(hub, main);
        CHECK(again.result == InstallResult::Ok && again.to == whole.to && Get(again.to / kRetroGameFile) == elf && Get(save).size() == 6);
        fs::remove(main.parent_path() / "data" / "away.bin");
    }
    CHECK(note(main) == "whole: ");
    // nothing says that the folder is this program's: only the program, without a word. A folder that is called like it does, and so does SYSTEM.CNF
    const Data plain = program("no names");
    const fs::path stuff = Put(files / "Stuff" / "tower.elf", plain);
    Put(files / "Stuff" / "photo.jpg", Data(10));
    CHECK(note(stuff) == "alone: ");
    Put(files / "Tower v1.2" / "photo.jpg", Data(10)), Put(files / "Towers" / "photo.jpg", Data(10));
    CHECK(note(Put(files / "Tower v1.2" / "TOWER.ELF", plain)) == "whole: " && note(Put(files / "Towers" / "tower.elf", plain)) == "alone: ");
    const fs::path second = Put(files / "Stuff" / "loader.elf", program("", 3));
    Put(files / "Stuff" / "SYSTEM.CNF", std::string("BOOT2 = cdrom0:\\TOWER.ELF;1\r\n"));
    CHECK(note(stuff) == "whole: " && note(second) == "alone: ");
    FolderGames games;
    games.Add(second), games.Add(stuff);
    CHECK(games.Holds(second) && !games.Holds(stuff) && FolderGame_Find({ files / "Stuff" }, found, error) && found.filename() == "tower.elf");
    // the player's downloads aren't a game, whatever the program says
    Put(files / "Downloads" / "data" / "level1.bin", std::string("level"));
    const fs::path loose = Put(files / "Downloads" / "own_kite.elf", elf);
    CHECK(note(loose) == "alone: " && rom.id == id && Install(hub, loose).result == InstallResult::Ok);
    fs::remove_all(files);
}

// The PC Engine's CDs: told by the second sector of the first data track, which most discs have behind a spoken warning
static void PcEngine(const fs::path& hub)
{
    const fs::path files = hub / "pce";
    Data game(60 * 2048), music;
    for (size_t i = 0; i < game.size(); i++) game[i] = (uint8_t)(i * 7 + i / 2048);
    std::memcpy(&game[2048 + 0x20], "PC Engine CD-ROM SYSTEM", 23);
    for (uint64_t n = 0; n < 20; n++) make_discs::Add(music, make_discs::Music(n));
    RomInfo rom;
    std::string error, problem, title;
    Put(files / "warning.bin", music), Put(files / "game.bin", Whole(game)), Put(files / "alone.iso", game);
    const fs::path cue = Put(files / "Own Tower (USA).cue", std::string("FILE \"warning.bin\" BINARY\r\n  TRACK 01 AUDIO\r\n    INDEX 01 00:00:00\r\nFILE \"game.bin\" BINARY\r\n"
                                                                        "  TRACK 02 MODE1/2352\r\n    INDEX 01 00:00:00\r\n"));
    CHECK(Rom_IsFile(cue) && Rom_Read(cue, rom, error) && rom.title == "Own Tower" && rom.region == "USA" && !std::strcmp(rom.console->console, "pce") && rom.id.compare(0, 3, "PCE") == 0);
    CHECK(Rom_IsFile(files / "alone.iso") && Rom_Read(files / "alone.iso", rom, error) && !std::strcmp(rom.console->console, "pce"));
    const Installed in = Install(hub, cue);
    CHECK(in.result == InstallResult::Ok && Rom_MainFile(in.to) == in.to / "image" / "Own Tower (USA).cue" && Get(in.to / "image" / "game.bin") == Whole(game) && Install_QuickCheck(in.to, problem) == DataStatus::Ok);
    const Data program = Get(Rom_ProgramFile(in.to));   // (a mark and the sector: tools/pce/recompile.py makes a library without code of it)
    CHECK(std::string(program.begin(), program.begin() + 26) == "RecompArch: a PC Engine CD" && program.size() == 27 + 2048);
    fs::remove_all(in.to.parent_path().parent_path());
    game[2048 + 0x20] = 'p';
    const fs::path wrong = Put(files / "wrong.iso", game);
    CHECK(!Rom_Read(wrong, rom, error) || std::strcmp(rom.console->console, "pce"));
    fs::remove_all(files);
}

// A PSP program of nothing: a relocatable module's header, and a disc or a package around it
static Data PspProgram()
{
    Data p(64);
    std::memcpy(p.data(), "\x7F" "ELF\1\1\1", 7);
    p[16] = 0xA0, p[17] = 0xFF, p[18] = 8;
    return p;
}
static Data PspTitle(const std::string& title)
{
    Data s(36 + 8);
    std::memcpy(s.data(), "\0PSF\1\1", 6);
    s[8] = 36, s[12] = 44, s[16] = 1;
    s[22 + 0] = 4, s[23] = 2, s[24] = (uint8_t)(title.size() + 1), s[28] = (uint8_t)(title.size() + 1);
    std::memcpy(&s[36], "TITLE", 5);
    s.insert(s.end(), title.begin(), title.end());
    s.push_back(0);
    return s;
}
// PSP_GAME/SYSDIR/<program>, PSP_GAME/PARAM.SFO
static Data PspDiscOf(const std::string& system, const std::string& name, const Data& program, const std::string& title)
{
    Data iso = Iso(Data(2048), system, "PSP_GAME", { { "PARAM.SFO;1", PspTitle(title) } }, 60);
    Data inner, outer;
    for (Data* l : { &inner, &outer }) Record(*l, std::string(1, '\0'), 21, 2048, true), Record(*l, "\1", 20, 2048, true);
    Record(outer, "PARAM.SFO;1", 22, (uint32_t)PspTitle(title).size(), false);
    Record(outer, "SYSDIR", 30, 2048, true);
    Record(inner, name, 31, (uint32_t)program.size(), false);
    std::fill(iso.begin() + 21 * 2048, iso.begin() + 22 * 2048, 0);
    std::copy(outer.begin(), outer.end(), iso.begin() + 21 * 2048);
    std::copy(inner.begin(), inner.end(), iso.begin() + 30 * 2048);
    std::copy(program.begin(), program.end(), iso.begin() + 31 * 2048);
    return iso;
}
static void Psp(const fs::path& hub)
{
    const fs::path files = hub / "psp";
    RomInfo rom;
    std::string error, problem;
    const Data program = PspProgram(), one = PspDiscOf("PSP GAME", "EBOOT.BIN;1", program, "OWN\nDISC");
    const fs::path iso = Put(files / "(Europe).iso", one);
    CHECK(Rom_IsFile(iso) && Rom_Read(iso, rom, error) && rom.title == "OWN DISC" && rom.region == "Europe" && !std::strcmp(rom.console->console, "psp") && rom.id.compare(0, 3, "PSP") == 0);
    const Installed in = Install(hub, iso);
    CHECK(in.result == InstallResult::Ok && Rom_MainFile(in.to) == in.to / "image" / "(Europe).iso" && Get(Rom_MainFile(in.to)) == one && Get(Rom_ProgramFile(in.to)) == program);
    CHECK(Install_QuickCheck(in.to, problem) == DataStatus::Ok);
    // (a CHD of the same disc is the same game)
    CHECK(Install_GameId(Put(files / "Packed.chd", make_discs::Chd(one, 2048, 2048 * 4, {}, false))) == rom.id);
    const auto says = [&](const fs::path& file, const char* what) {
        const Installed no = Install(hub, file);
        const bool ok = Rom_IsFile(file) && no.result == InstallResult::OpenFailed && no.error.find(what) != std::string::npos;
        if (!ok) printf("  %s: %s\n", file.filename().string().c_str(), no.error.c_str());
        return ok;
    };
    // (chdman's "createcd" of an .iso: the 2048 bytes are at the start of each frame, where the console reads them. Whole CD sectors aren't)
    Data frames;
    for (size_t n = 0; n < one.size() / 2048; n++) frames.insert(frames.end(), one.begin() + (ptrdiff_t)n * 2048, one.begin() + (ptrdiff_t)(n + 1) * 2048), frames.resize((n + 1) * 2448);
    const std::string track = " SUBTYPE:NONE FRAMES:" + std::to_string(one.size() / 2048) + " PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0";
    CHECK(Install_GameId(Put(files / "Cd.chd", make_discs::Chd(frames, 2448, 2448 * 8, { { make_discs::Tag("CHT2"), "TRACK:1 TYPE:MODE1" + track } }, true))) == rom.id);
    CHECK(says(Put(files / "Raw.chd", Packed(Whole(one))), "in the form of a CD"));
    Put(files / "Own.bin", Whole(one));
    CHECK(says(Put(files / "Own.cue", Sheet("Own.bin")), "in the form of a CD"));
    Data locked = program;
    std::memcpy(locked.data(), "~PSP", 4);
    CHECK(says(Put(files / "Locked.iso", PspDiscOf("PSP GAME", "EBOOT.BIN;1", locked, "X")), "is encrypted"));
    // (a console starts EBOOT.BIN and nothing else)
    CHECK(says(Put(files / "Boot.iso", PspDiscOf("PSP GAME", "BOOT.BIN;1", program, "X")), "no program to start"));
    CHECK(says(Put(files / "Bad.iso", PspDiscOf("PSP GAME", "EBOOT.BIN;1", Data(64, 7), "X")), "is no PSP program"));
    CHECK(says(Put(files / "Film.iso", PspDiscOf("UMD VIDEO", "OTHER.BIN;1", program, "X")), "film disc"));
    CHECK(says(Put(files / "Cut.iso", Data(one.begin(), one.begin() + 25 * 2048)), "cut off"));
    // (a .bin can be anything, so it is only a disc by what is on it: a whole one, one cut off between sectors, and one cut off in the middle of one)
    CHECK(Install_GameId(Put(files / "Own2.bin", one)) == rom.id);
    CHECK(says(Put(files / "Cut1.bin", Data(one.begin(), one.begin() + 17 * 2048)), "damaged or cut off"));
    CHECK(says(Put(files / "Cut2.bin", Data(one.begin(), one.begin() + 25 * 2048 + 100)), "this image of a PSP disc is damaged or cut off"));
    CHECK(!Rom_IsFile(Put(files / "Any.bin", Data(25 * 2048 + 100, 'x'))));
    CHECK(!Rom_IsFile(Put(files / "Other.iso", PspDiscOf("PLAYSTATION", "EBOOT.BIN;1", program, "X"))) || !Rom_Read(files / "Other.iso", rom, error) || std::strcmp(rom.console->console, "psp"));

    // a program by itself, and one with its data beside it
    Data package(40);
    const Data about = PspTitle("Own Game");
    std::memcpy(package.data(), "\0PBP\0\0\1", 7);
    const uint32_t after = 40 + (uint32_t)about.size(), end = after + (uint32_t)program.size();
    for (int i = 0; i < 8; i++)
        for (int b = 0; b < 4; b++) package[8 + 4 * i + b] = (uint8_t)((i == 0 ? 40 : i < 7 ? after : end) >> 8 * b);
    package.insert(package.end(), about.begin(), about.end());
    package.insert(package.end(), program.begin(), program.end());
    const fs::path main = Put(files / "GAME" / "owngame" / "EBOOT.PBP", package);
    const Installed alone = Install(hub, main);
    CHECK(alone.result == InstallResult::Ok && Rom_MainFile(alone.to) == alone.to / kRetroGameFile);
    Put(main.parent_path() / "data" / "word.txt", std::string("own"));
    const Installed whole = Install(hub, main);
    CHECK(whole.result == InstallResult::Ok && whole.to != alone.to && Rom_MainFile(whole.to) == whole.to / "folder" / "EBOOT.PBP" && fs::exists(whole.to / "folder" / "data" / "word.txt"));
    // (programs of its own beside it, .prx files, belong to it: a folder that is picked is one game)
    Data plugin = program;
    plugin[40] = 1;
    const fs::path beside = Put(main.parent_path() / "plugin.prx", plugin);
    fs::path found;
    CHECK(FolderGame_IsGameFile(beside) && FolderGame_Find({ main.parent_path() }, found, error) && found.filename() == "EBOOT.PBP");
    CHECK(fs::exists(Install(hub, main).to / "folder" / "plugin.prx"));
    fs::remove(beside);
    // (a program's own data may be in a .zip)
    Put(main.parent_path() / "levels.zip", Data(10));
    const Installed zipped = Install(hub, main);
    CHECK(zipped.result == InstallResult::Ok && fs::exists(zipped.to / "folder" / "levels.zip"));
    // (a folder with other games in it isn't this game's)
    Put(main.parent_path() / "Other.iso", Data(10));
    const Installed mixed = Install(hub, main);
    CHECK(mixed.result == InstallResult::Ok && Rom_MainFile(mixed.to).filename() == kRetroGameFile);
    fs::remove(main.parent_path() / "Other.iso");
    // (then the player is told that its data may be missing, and what it was)
    const auto note = [&] {
        RomSet set;
        return Rom_Read(main, rom, error, nullptr, &set) ? set.note : "not read: " + error;
    };
    CHECK(note().empty());
    for (const char* name : { "OwnGame.7z", "OwnGame.RAR", "OwnGame.exe" })
    {
        Put(main.parent_path() / name, Data(10));
        CHECK(note().find("data may be missing") != std::string::npos && note().find(name) != std::string::npos);
        InstallProgress progress;
        const fs::path to = hub / "games" / "Noted" / "game" / rom.id;
        CHECK(Install_Run(main, to, progress, error, true) == InstallResult::Ok && progress.note == note());
        fs::remove(main.parent_path() / name);
    }
    Put(main.parent_path() / "second" / "EBOOT.PBP", package);
    CHECK(Rom_MainFile(Install(hub, main).to).filename() == kRetroGameFile && note().find("(second)") != std::string::npos);
    fs::remove_all(main.parent_path());
    Put(main, package);
    CHECK(note().empty());
    fs::remove_all(files);
}

static void MadeUp(const fs::path& hub)
{
    const fs::path files = hub / "madeup";
    RomInfo rom;
    std::string error, problem;
    Data game = { 'M', 'A', 'D', 'E', '-', 'U', 'P', 0, 1, 2, 3, 4 };
    Data first(2048);
    std::memcpy(first.data(), "MADE-UP DISC", 12);
    std::memcpy(&first[32], "FAR AWAY", 8);
    // the program is a file in a folder of the disc
    const fs::path iso = Put(files / "(Japan).iso", Iso(first, "MADE", "DATA", { { "OTHER.BIN;1", make_discs::User(3) }, { "GAME.BIN;1", game } }));
    CHECK(Rom_IsFile(iso) && Rom_Read(iso, rom, error) && rom.title == "FAR AWAY" && rom.region == "Japan" && !std::strcmp(rom.console->console, "madeup"));
    const Installed in = Install(hub, iso);
    CHECK(in.result == InstallResult::Ok && Get(in.to / kRomProgramFile) == game);
    first[14] = 1;
    const fs::path locked = Put(files / "Locked.iso", Iso(first, "MADE", "DATA", { { "GAME.BIN;1", game } }));
    CHECK(Rom_IsFile(locked) && Install_OpenError(locked) == "this made-up disc is locked" && Install(hub, locked).result == InstallResult::OpenFailed);
    first[14] = 0;
    CHECK(Install_OpenError(Put(files / "None.iso", Iso(first, "MADE", "DATA", {}))).find("no program") != std::string::npos);

    // a game that is a folder: everything in it, under its own names; the name comes from the folder
    const fs::path main = Put(files / "Far Island (World)" / "MAIN.madeup", game);
    CHECK(Rom_Read(main, rom, error) && rom.title == "MAIN");   // (nothing beside it: the file is the game)
    const std::string alone = rom.id;
    Put(main.parent_path() / "DATA" / "one.dat", make_discs::User(1));
    Put(main.parent_path() / "DATA" / "more" / "two.dat", Data{});
    CHECK(Rom_Read(main, rom, error) && rom.title == "Far Island" && rom.region == "World" && rom.id != alone && Install_GameTitle(main) == "Far Island");
    const Installed folder = Install(hub, main);
    CHECK(folder.result == InstallResult::Ok && Rom_MainFile(folder.to) == folder.to / "folder" / "MAIN.madeup" && Rom_ProgramFile(folder.to) == Rom_MainFile(folder.to));
    CHECK(Get(folder.to / "folder" / "DATA" / "one.dat") == make_discs::User(1) && fs::exists(folder.to / "folder" / "DATA" / "more" / "two.dat"));
    CHECK(Install_QuickCheck(folder.to, problem) == DataStatus::Ok);
    fs::remove(folder.to / "folder" / "DATA" / "one.dat");
    CHECK(Install_QuickCheck(folder.to, problem) == DataStatus::Corrupt && problem.find("one.dat is missing") != std::string::npos);
    // (what the system leaves in folders changes nothing; a link is refused, because its file would be missing in the install)
    const std::string before = rom.id;
    Put(main.parent_path() / "DATA" / "Thumbs.db", make_discs::User(4));
    Put(main.parent_path() / ".DS_Store", make_discs::User(4));
    CHECK(Rom_Read(main, rom, error) && rom.id == before);
    std::error_code link;
    fs::create_symlink(fs::absolute(iso), main.parent_path() / "DATA" / "linked.dat", link);
    if (!link)   // (Windows lets few users make one)
    {
        CHECK(!Rom_Read(main, rom, error) && error.find("a link to another place (linked.dat)") != std::string::npos);
        fs::remove(main.parent_path() / "DATA" / "linked.dat");
        fs::rename(main, files / "real.madeup");
        fs::create_symlink(fs::absolute(files / "real.madeup"), main, link);
        CHECK(!Rom_Read(main, rom, error) && error.find("a link to another place (MAIN.madeup)") != std::string::npos);
        fs::remove(main);
        fs::rename(files / "real.madeup", main);
    }
    Put(main.parent_path() / "DATA" / "one.dat", Data(5));
    CHECK(Rom_Read(main, rom, error) && rom.id != before);
    // not from a folder that holds other things too
    const fs::path loose = Put(files / "Downloads" / "MAIN.madeup", game);
    fs::create_directories(files / "Downloads" / "DATA");
    CHECK(!Rom_Read(loose, rom, error) && error.find("folder of their own") != std::string::npos);
    fs::remove_all(files);
}

void DiscsAndFolders(const fs::path& hub, int& checks, int& failed)
{
    s_checks = &checks, s_failed = &failed;
    if (LibraryConsole_Find("saturn")) Saturn(hub);
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
        if (!std::strcmp(c->console, "ps1")) PlayStation(hub);
    if (LibraryConsole_Find("dc")) Dreamcast(hub);
    if (LibraryConsole_Find("ps2")) Ps2(hub), Ps2Folders(hub);
    if (LibraryConsole_Find("pce")) PcEngine(hub);
    if (LibraryConsole_Find("madeup")) MadeUp(hub);
    if (LibraryConsole_Find("psp")) Psp(hub);
}
