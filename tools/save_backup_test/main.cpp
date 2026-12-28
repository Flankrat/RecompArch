// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_save_backup_test: checks the save backups (runtime/save_backup.cpp) on made-up saves in a
// temporary folder of its own: when one is made, what is in it, the newest five, putting one back, and
// what is left after a copy that failed or was cut short. The saves must be the same afterwards, always.
// Usage: recomparch_save_backup_test   (exit code 0 when every check passes)
#include "save_backup.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#ifndef _WIN32
#include <csignal>
#include <sys/resource.h>
#endif

namespace fs = std::filesystem;

// ---- what save_backup.cpp needs of the program
static fs::path s_root;
static std::string s_log;
static bool s_tas = false;
const std::string& IOS_NandRoot()
{
    static const std::string root = (s_root / "nand").string();
    return root;
}
bool Tas_Active() { return s_tas; }
void Log_Write(int level, const std::string& text) { s_log += std::format("{} {}\n", level, text); }

static int s_failed = 0, s_checks = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        s_checks++;                                                                   \
        if (!(cond)) { s_failed++; printf("FAILED line %d: %s\n", __LINE__, #cond); } \
    } while (0)

static void Write(const fs::path& p, const std::string& text)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

// every file below dir: its path there and what is in it
using Files = std::map<std::string, std::string>;
static Files Read(const fs::path& dir)
{
    Files out;
    std::error_code ec;
    for (const auto& e : fs::recursive_directory_iterator(dir, ec))
        if (e.is_regular_file())
        {
            std::ifstream f(e.path(), std::ios::binary);
            out[fs::relative(e.path(), dir).generic_string()] = { std::istreambuf_iterator<char>(f), {} };
        }
    return out;
}

static std::vector<std::string> Names(const fs::path& dir)
{
    std::vector<std::string> out;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec)) out.push_back(e.path().filename().string());
    std::sort(out.begin(), out.end());
    return out;
}

// The one backup in base whose files are these (empty: none)
static std::string Holding(const fs::path& base, const Files& files)
{
    for (const std::string& n : Names(base))
        if (Read(base / n) == files) return n;
    return {};
}

// Gives the backups made so far old dates, oldest first, so that the next one is the newest without
// waiting a second for each
static void Age(const fs::path& base)
{
    static int day = 0;
    for (const std::string& n : Names(base))
        if (n.starts_with("20") && !n.starts_with("2001-") && !n.ends_with(".partial")) fs::rename(base / n, base / std::format("2001-01-{:02}_10-00-00", ++day));
}

static const char* kX360Save = "B13EBABEBABEBABE/4D5A0001/00000001/save.bin/save.bin";

static void Xbox360()
{
    const fs::path game = s_root / "a360", saves = game / "saves", base = game / "save_backups" / "saves";
    auto session = [&] { return SaveBackup_BeforeSession(SaveBackup_X360Parts(saves, game / "user"), base); };
    // 1. nothing saved yet: no backup, no folder
    CHECK(session());
    fs::create_directories(saves / "empty");
    CHECK(session());
    CHECK(!fs::exists(base));
    // 2. the first saves are kept before the next session; a session that changed nothing adds none
    Write(saves / kX360Save, "one");
    Write(saves / "achievements/4D5A0001.toml", "a");
    const Files one = Read(saves);
    CHECK(session());
    CHECK(Names(base).size() == 1);
    CHECK(Read(base / Names(base)[0]) == one);
    CHECK(session());
    CHECK(session());
    CHECK(Names(base).size() == 1);
    CHECK(Read(saves) == one);
    // 3. a change of the same size counts, and so do a new and a deleted file
    Age(base);
    Write(saves / kX360Save, "two");
    CHECK(session());
    CHECK(Names(base).size() == 2);
    Age(base);
    Write(saves / "new.bin", "n");
    CHECK(session());
    CHECK(Names(base).size() == 3);
    Age(base);
    fs::remove(saves / "new.bin");
    CHECK(session());
    CHECK(Names(base).size() == 4);
    // 4. saves as they were two sessions ago (put back by hand) differ from the newest: kept again
    Age(base);
    Write(saves / kX360Save, "one");
    CHECK(session());
    CHECK(Names(base).size() == 5);
    // 5. the newest five; a folder of the player's own is neither counted nor removed
    Write(base / "before the last boss" / "x", "mine");
    for (int i = 0; i < 4; i++)
    {
        Age(base);
        Write(saves / kX360Save, "s" + std::to_string(i));
        CHECK(session());
    }
    CHECK(Names(base).size() == 6);
    CHECK(Read(base / "before the last boss").size() == 1);
    for (int i = 0; i < 4; i++)
    {
        Files want = one;
        want[kX360Save] = "s" + std::to_string(i);
        CHECK(!Holding(base, want).empty());
    }
    // 6. putting one back: copied over the saves folder, the saves are that session's again
    Files want = one;
    want[kX360Save] = "s1";
    fs::copy(base / Holding(base, want), saves, fs::copy_options::recursive | fs::copy_options::overwrite_existing);
    CHECK(Read(saves) == want);
    // 7. downloaded packages and title updates are no saves
    Age(base);
    Write(saves / "B13EBABEBABEBABE/4D5A0001/00000002/pack/data", "big");
    Write(saves / "B13EBABEBABEBABE/4D5A0001/Headers/000B0000/tu.header", "h");
    Write(saves / kX360Save, "with a pack");
    CHECK(session());
    want[kX360Save] = "with a pack";
    CHECK(!Holding(base, want).empty());
    const size_t before = Names(base).size();
    Write(saves / "B13EBABEBABEBABE/4D5A0001/00000002/pack/data", "another");
    CHECK(session());
    CHECK(Names(base).size() == before);
}

static void OldFolders()
{
    // the Xbox 360's saves before they are moved into the saves folder (all but the cache)
    const fs::path game = s_root / "old360", saves = game / "saves", base = game / "save_backups" / "saves";
    fs::create_directories(saves);
    Write(game / "user" / kX360Save, "old");
    Write(game / "user/cache/shaders.bin", "cache");
    const Files old = Read(game / "user");
    CHECK(SaveBackup_BeforeSession(SaveBackup_X360Parts(saves, game / "user"), base));
    const Files want = { { kX360Save, "old" } };
    CHECK(Names(base).size() == 1 && Read(base / Names(base)[0]) == want);
    CHECK(Read(game / "user") == old);
    // moved: the same saves in their new place are no change
    fs::rename(game / "user/B13EBABEBABEBABE", saves / "B13EBABEBABEBABE");
    CHECK(SaveBackup_BeforeSession(SaveBackup_X360Parts(saves, game / "user"), base));
    CHECK(Names(base).size() == 1);
    // a new save there: the old folder is not looked at any more
    Age(base);
    Write(saves / kX360Save, "newer");
    Write(game / "user/leftover", "x");
    CHECK(SaveBackup_BeforeSession(SaveBackup_X360Parts(saves, game / "user"), base));
    CHECK(!Holding(base, { { kX360Save, "newer" } }).empty());
}

static void Xbox()
{
    const fs::path game = s_root / "axbox", saves = game / "saves", install = game / "game/X", base = game / "save_backups/saves";
    auto session = [&] { return SaveBackup_BeforeSession(SaveBackup_XboxParts(saves, install), base); };
    // the hard disk images and caches alone: nothing to back up
    for (int i = 0; i < 6; i++) Write(saves / std::format("Partition{}.img", i), "disk");
    Write(saves / "Cache/c", "c");
    Write(saves / "TitleCache/c", "c");
    CHECK(session());
    CHECK(!fs::exists(base));
    // saves an older version left in the installed game's folder: in use while the saves folder has none
    Write(install / "UDATA/4d5a0001/A1/save.dat", "in the game's folder");
    Write(install / "default.xbe", "program");
    CHECK(session());
    CHECK(!Holding(base, { { "UDATA/4d5a0001/A1/save.dat", "in the game's folder" } }).empty());
    Age(base);
    Write(saves / "UDATA/4d5a0001/A1/save.dat", "one");
    Write(saves / "TDATA/4d5a0001/t", "t");
    Write(saves / "Partition1.img", "disk changed");
    CHECK(session());
    const Files want = { { "UDATA/4d5a0001/A1/save.dat", "one" }, { "TDATA/4d5a0001/t", "t" } };
    CHECK(Names(base).size() == 2);
    CHECK(!Holding(base, want).empty());
    // only the images and the cache changed: no new backup
    Write(saves / "Partition2.img", "changed too");
    Write(saves / "Cache/c", "d");
    CHECK(session());
    CHECK(Names(base).size() == 2);
}

static void Failures()
{
    const fs::path game = s_root / "fail", saves = game / "saves", base = game / "save_backups" / "saves";
    auto session = [&] { return SaveBackup_BeforeSession({ { saves, {} } }, base); };
    // five good backups, oldest to newest
    for (int i = 0; i < 5; i++)
    {
        Write(saves / "a.bin", "good" + std::to_string(i));
        Write(saves / "b.bin", std::string(3000, 'b'));
        CHECK(session());
        Age(base);
    }
    const std::vector<std::string> good = Names(base);
    CHECK(good.size() == 5);
    Write(saves / "a.bin", "good5");
    const Files now = Read(saves);
#ifndef _WIN32
    // the disk refuses to take more, in the middle of a file (no file may grow past 1000 bytes): no new
    // backup, nothing half made left behind, no old one gone, the saves untouched
    std::signal(SIGXFSZ, SIG_IGN);
    rlimit was{};
    getrlimit(RLIMIT_FSIZE, &was);
    rlimit limit = was;
    limit.rlim_cur = 1000;
    setrlimit(RLIMIT_FSIZE, &limit);
    s_log.clear();
    const bool made = session();
    setrlimit(RLIMIT_FSIZE, &was);
    CHECK(!made);
    CHECK(s_log.starts_with("2 "));   // (a warning, and nothing else)
    CHECK(Names(base) == good);
    CHECK(Read(saves) == now);
#endif
    // a crash in the middle of a copy leaves a ".partial" folder. It is no backup: the saves are backed
    // up although it is the newest, it pushes none out, and it is cleared away once it is an hour old
    const fs::path cut = base / "2030-01-01_10-00-00.partial";
    Write(cut / "a.bin", "good5");
    Write(cut / "b.bin", "cut sh");
    CHECK(session());
    CHECK(fs::exists(cut));
    CHECK(Names(base).size() == 6);   // five and it
    CHECK(!Holding(base, now).empty());
    CHECK(!fs::exists(base / good[0]) && fs::exists(base / good[1]));
    fs::last_write_time(cut, fs::file_time_type::clock::now() - std::chrono::hours(2));
    Age(base);
    Write(saves / "a.bin", "good6");
    CHECK(session());
    CHECK(!fs::exists(cut));
    CHECK(Names(base).size() == 5);
    // the backups' folder can't be made (a file has its name): the game still starts, saves untouched
    const fs::path blocked = game / "blocked";
    Write(blocked, "a file");
    const Files before = Read(saves);
    CHECK(!SaveBackup_BeforeSession({ { saves, {} } }, blocked / "saves"));
    CHECK(Read(saves) == before);
    // a clock that was years ahead once: its backups don't stand as the newest for years, and a new one
    // never pushes itself out
    const fs::path ahead = game / "ahead";
    for (int i = 0; i < 5; i++) Write(ahead / std::format("2199-01-0{}_10-00-00", i + 1) / "a.bin", "future");
    for (int i = 0; i < 3; i++)
    {
        Write(saves / "a.bin", "real" + std::to_string(i));
        CHECK(SaveBackup_BeforeSession({ { saves, {} } }, ahead));
        CHECK(!Holding(ahead, Read(saves)).empty());
        CHECK(Names(ahead).size() == 5);
        CHECK(SaveBackup_BeforeSession({ { saves, {} } }, ahead));   // (unchanged: the real newest is compared)
        CHECK(Names(ahead).size() == 5);
    }
    int real = 0;
    for (const std::string& n : Names(ahead)) real += !n.starts_with("2199-");
    CHECK(real == 3);
}

static void Unreadable()
{
    // a folder of the saves that can't be listed: no backup at all, and a "no" with the reason in the log. The
    // parts found without it would look like a whole backup, and five such push every good one out.
    // (A file in the folder's place is a fault that every system reports for a listing)
    const fs::path game = s_root / "unreadable", saves = game / "saves", install = game / "game/X", user = game / "user";
    const fs::path base = game / "save_backups" / "saves";
    Write(saves, "not a folder");
    Write(install / "UDATA/4d5a0001/A1/save.dat", "years old, in the game's folder");
    s_log.clear();
    CHECK(!SaveBackup_BeforeSession(SaveBackup_XboxParts(saves, install), base));
    CHECK(s_log.starts_with("2 ") && s_log.find("saves: ") != std::string::npos);
    CHECK(!fs::exists(base));
    // the Xbox 360's older place
    Write(user, "not a folder");
    s_log.clear();
    CHECK(!SaveBackup_BeforeSession(SaveBackup_X360Parts(game / "none yet", user), base));
    CHECK(s_log.starts_with("2 ") && s_log.find("user: ") != std::string::npos);
    CHECK(!fs::exists(base));
    // folders that aren't there are no fault
    CHECK(SaveBackup_BeforeSession(SaveBackup_X360Parts(game / "none", game / "none either"), base));
    CHECK(SaveBackup_BeforeSession(SaveBackup_XboxParts(game / "none", game / "none either"), base));
#ifndef _WIN32
    // whether the saves are there can't be told (a link to itself): the older place isn't taken for them
    const fs::path loop = game / "loop", old = game / "old";
    fs::create_symlink(loop, loop);
    Write(old / kX360Save, "old");
    CHECK(!SaveBackup_BeforeSession(SaveBackup_X360Parts(loop, old), base));
    // the same for the original Xbox's UDATA, though the rest of the saves folder can be read
    const fs::path some = game / "some";
    Write(some / "TDATA/4d5a0001/t", "t");
    fs::create_symlink(some / "UDATA", some / "UDATA");
    CHECK(!SaveBackup_BeforeSession(SaveBackup_XboxParts(some, install), base));
    CHECK(!fs::exists(base));
#endif
}

static void GameCubeAndWii()
{
    // as always: once per folder and session, before its first change, under the folder's own name
    const fs::path card = s_root / "nand/memcard/USA/Card A", base = s_root / "save_backups/memcard_USA_Card A";
    SaveBackup_Before(s_root / "nand/title/none");
    Write(card / "x.gci", "before");
    SaveBackup_Before(card);
    CHECK(Names(base).size() == 1 && Read(base / Names(base)[0]) == (Files{ { "x.gci", "before" } }));
    Write(card / "x.gci", "after");
    SaveBackup_Before(card);
    CHECK(Names(base).size() == 1);
    CHECK(Names(s_root / "save_backups").size() == 1);
    // a scripted run makes none
    s_tas = true;
    const fs::path other = s_root / "nand/memcard/USA/Card B";
    Write(other / "x.gci", "b");
    SaveBackup_Before(other);
    CHECK(SaveBackup_BeforeSession({ { other, {} } }, s_root / "tas"));
    CHECK(!fs::exists(s_root / "tas") && Names(s_root / "save_backups").size() == 1);
    s_tas = false;
}

int main()
{
    s_root = fs::temp_directory_path() / std::format("recomparch_save_backup_test_{}",
                                                     std::chrono::steady_clock::now().time_since_epoch().count());
    fs::create_directories(s_root);
    Xbox360();
    OldFolders();
    Xbox();
    Failures();
    Unreadable();
    GameCubeAndWii();
    std::error_code ec;
    fs::remove_all(s_root, ec);
    printf("%d checks, %d failed\n", s_checks, s_failed);
    if (s_failed) printf("the log:\n%s", s_log.c_str());
    return s_failed != 0;
}
