// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_old_folder_test: bringing an older RecompArch folder in (runtime/ui/old_folder.cpp), on
// made-up folders in a temporary folder of its own. What it holds the import to:
//   saves      a save that is here is never changed; one that comes in is the old one whole; one that is
//              left out is named, also when the game's other save waits in saves_waiting; stopped and
//              brought in again in any order gives the same (mixes(), random folders)
//   links      a linked game folder comes in; one that leads nowhere or back to itself is named
//   the rest   what can't be read is named and counted, the space needed is only what will be copied,
//              nothing is copied while a game runs, settings are replaced once, build/ stays behind
// Usage: recomparch_old_folder_test [random rounds, default 60]   (exit code 0 when every check passes)
#include "ui/old_folder.h"
#include "log.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace fs = std::filesystem;

void Log_Write(int, const std::string&) {}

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

static std::string Read(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

// Every file below dir with its content (links not followed)
static std::map<std::string, std::string> Tree(const fs::path& dir)
{
    std::map<std::string, std::string> out;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        if (it->is_symlink()) out[it->path().lexically_relative(dir).generic_string()] = "link";
        else if (it->is_regular_file()) out[it->path().lexically_relative(dir).generic_string()] = Read(it->path());
    return out;
}

static bool Noted(const OldFolderResult& r, const std::string& what)
{
    return std::any_of(r.notes.begin(), r.notes.end(), [&](const std::string& n) { return n.find(what) != std::string::npos; });
}

static OldFolderResult Import(const fs::path& from, const fs::path& to, bool gameRunning = false)
{
    OldFolderProgress p;
    OldFolderResult r = OldFolder_Import(from, to, p, gameRunning);
    if (r.error.empty()) CHECK(p.done == p.total);
    return r;
}

static bool Link(const fs::path& target, const fs::path& at)
{
    std::error_code ec;
    fs::create_directories(at.parent_path(), ec);
    fs::create_directory_symlink(target, at, ec);
    if (ec) printf("(no links can be made here: %s)\n", ec.message().c_str());
    return !ec;
}

static const std::string kTitle = "games/Riders/nand/title/00010000/52535045";   // RSPE
static const std::string kCard = "games/Melee/nand/memcard/USA";
static fs::path s_base;
struct Folders
{
    fs::path from, to;
    explicit Folders(const char* name) : from(s_base / name / "old"), to(s_base / name / "new")
    {
        Write(from / "config.ini", "old");
        fs::create_directories(to);
    }
};

static void Saves()
{
    {   // the review's case: one save file here, two in the old folder
        Folders f("two");
        Write(f.from / kTitle / "data/slot1.bin", "OLD1");
        Write(f.from / kTitle / "data/slot2.bin", "OLD2");
        Write(f.to / kTitle / "data/slot1.bin", "NEW1");
        OldFolderResult r = Import(f.from, f.to);
        CHECK(Tree(f.to / kTitle / "data").size() == 1 && Read(f.to / kTitle / "data/slot1.bin") == "NEW1");
        CHECK(r.savesLeft == 1 && Noted(r, "RSPE") && Noted(r, kTitle + "/data"));
    }
    {   // none here, only the folders a game makes when it starts: comes whole, empty folders too
        Folders f("none");
        Write(f.from / kTitle / "data/a/slot1.bin", "OLD1");
        fs::create_directories(f.from / kTitle / "data/empty");
        fs::create_directories(f.to / kTitle / "data/a");
        OldFolderResult r = Import(f.from, f.to);
        CHECK(Read(f.to / kTitle / "data/a/slot1.bin") == "OLD1" && fs::is_directory(f.to / kTitle / "data/empty"));
        CHECK(r.savesLeft == 0 && r.notes.empty() && r.error.empty());
        // the same again: nothing to say, nothing to do
        r = Import(f.from, f.to);
        CHECK(r.copied == 0 && r.savesLeft == 0 && r.notes.empty() && r.error.empty());
        // played on: the newer save stays, and that is said
        Write(f.to / kTitle / "data/a/slot1.bin", "PLAYED");
        r = Import(f.from, f.to);
        CHECK(Read(f.to / kTitle / "data/a/slot1.bin") == "PLAYED" && r.savesLeft == 1);
    }
    {   // a memory card is one save, and an old card image beside its folder is part of it
        Folders f("card");
        Write(f.from / kCard / "Card A/01-GALE-a.gci", "GALE01 old a");
        Write(f.from / "games/Melee/nand/memcard/GALE01_A.raw", "raw");
        Write(f.from / "games/Melee/nand/memcard/EUR/Card A/01-GALP-a.gci", "GALP01 old a");
        Write(f.to / kCard / "Card B/01-GALE-b.gci", "GALE01 new b");
        OldFolderResult r = Import(f.from, f.to);
        CHECK(Tree(f.to / kCard).size() == 1);
        CHECK(!fs::exists(f.to / "games/Melee/nand/memcard/GALE01_A.raw"));
        CHECK(Read(f.to / "games/Melee/nand/memcard/EUR/Card A/01-GALP-a.gci") == "GALP01 old a");
        CHECK(r.savesLeft == 1 && Noted(r, "GALE"));
    }
    {   // the other way: only a card image here, a folder in the old one
        Folders f("raw");
        Write(f.from / kCard / "Card A/01-GALE-a.gci", "GALE01 old a");
        Write(f.to / "games/Melee/nand/memcard/GALE01_A.raw", "raw");
        OldFolderResult r = Import(f.from, f.to);
        CHECK(!fs::exists(f.to / kCard) && r.savesLeft == 1);
        Folders g("raw2");   // and only an image in the old one, nothing here
        Write(g.from / "games/Melee/nand/memcard/GALE01_A.raw", "raw");
        r = Import(g.from, g.to);
        CHECK(Read(g.to / "games/Melee/nand/memcard/GALE01_A.raw") == "raw" && r.copied == 2 && r.notes.empty());
    }
    {   // an Xbox game's saves folder; a backup set; single-file saves
        Folders f("other");
        Write(f.from / "games/Halo/saves/profile/a.bin", "OLD");
        Write(f.from / "games/Halo/saves/b.bin", "OLD");
        Write(f.to / "games/Halo/saves/b.bin", "NEW");
        Write(f.from / "games/Melee/save_backups/card/2026-12-01_10-00-00/a.gci", "OLD");
        Write(f.from / "games/Melee/save_backups/card/2026-12-01_10-00-00/b.gci", "OLD");
        Write(f.to / "games/Melee/save_backups/card/2026-12-01_10-00-00/a.gci", "NEW");
        Write(f.from / "gba/saves/tetra-1.sav", "OLD");
        Write(f.to / "gba/saves/tetra-1.sav", "NEW");
        Write(f.from / "gba/saves/tetra-2.sav", "OLD");
        Write(f.from / "skylanders/fig.sky", "OLD");
        Write(f.to / "skylanders/fig.sky", "NEW");
        Write(f.from / "games/Brawl/game/RSBE01/sd.raw", "OLD");
        Write(f.to / "games/Brawl/game/RSBE01/sd.raw", "NEW");
        OldFolderResult r = Import(f.from, f.to);
        CHECK(Tree(f.to / "games/Halo/saves").size() == 1 && Noted(r, "games/Halo/saves"));
        CHECK(Tree(f.to / "games/Melee/save_backups").size() == 1);
        CHECK(Read(f.to / "gba/saves/tetra-1.sav") == "NEW" && Read(f.to / "gba/saves/tetra-2.sav") == "OLD");
        CHECK(Read(f.to / "skylanders/fig.sky") == "NEW" && Read(f.to / "games/Brawl/game/RSBE01/sd.raw") == "NEW");
        CHECK(Noted(r, "tetra-1") && Noted(r, "fig.sky") && Noted(r, "sd.raw") && r.savesLeft == 4);
    }
    // saves that wait for their game replace the game's own when it starts (SaveImport_TakeWaiting)
    const std::string waiting = "saves_waiting/RSPE/nand/title/00010000/52535045/data/slot1.bin";
    {   // it would replace the save that is here
        Folders f("wait1");
        Write(f.from / waiting, "WAITING");
        Write(f.to / kTitle / "data/slot1.bin", "NEW");
        OldFolderResult r = Import(f.from, f.to);
        CHECK(!fs::exists(f.to / "saves_waiting/RSPE") && r.savesLeft == 1 && Noted(r, "RSPE"));
    }
    {   // one that waits here would replace the save coming in
        Folders f("wait2");
        Write(f.from / kTitle / "data/slot1.bin", "OLD");
        Write(f.to / waiting, "NEW WAITING");
        OldFolderResult r = Import(f.from, f.to);
        CHECK(!fs::exists(f.to / kTitle / "data") && Read(f.to / waiting) == "NEW WAITING" && r.savesLeft == 1);
    }
    {   // the same for a GameCube card, whose saves name their game
        Folders f("wait3");
        Write(f.from / kCard / "Card A/x.gci", "GALE01 old");
        Write(f.to / "saves_waiting/GALE/nand/memcard/USA/Card A/x.gci", "GALE01 waiting");
        OldFolderResult r = Import(f.from, f.to);
        CHECK(!fs::exists(f.to / kCard) && r.savesLeft == 1);
    }
    {   // both in the old folder: both come, as they were; after the game took it, it doesn't come again
        Folders f("wait4");
        Write(f.from / kTitle / "data/slot1.bin", "OLD");
        Write(f.from / waiting, "WAITING");
        OldFolderResult r = Import(f.from, f.to);
        CHECK(Read(f.to / kTitle / "data/slot1.bin") == "OLD" && Read(f.to / waiting) == "WAITING" && r.notes.empty());
        fs::remove_all(f.to / kTitle / "data");   // (stopped after the waiting one: the rest still comes)
        r = Import(f.from, f.to);
        CHECK(Read(f.to / kTitle / "data/slot1.bin") == "OLD" && r.notes.empty());
        fs::rename(f.to / "saves_waiting/RSPE", f.to / "saves_waiting/RSPE.imported");
        Write(f.to / kTitle / "data/slot1.bin", "PLAYED");
        r = Import(f.from, f.to);
        CHECK(!fs::exists(f.to / "saves_waiting/RSPE") && Read(f.to / kTitle / "data/slot1.bin") == "PLAYED");
        CHECK(r.savesLeft == 2);
    }
    {   // stopped in the middle of a save: nothing of it is left behind, and the next time it comes whole
        Folders f("stopped");
        for (int i = 0; i < 400; i++) Write(f.from / "games/Halo/saves" / std::to_string(i), "OLD");
        OldFolderProgress p;
        std::thread stopper([&] {
            while (!p.done) std::this_thread::yield();
            p.cancel = true;
        });
        OldFolderResult r = OldFolder_Import(f.from, f.to, p, false);
        stopper.join();
        CHECK(!r.error.empty() && Tree(f.to).empty());
        Import(f.from, f.to);
        CHECK(Tree(f.to / "games/Halo/saves").size() == 400);
    }
    {   // half a save an import that was ended left: never taken for one, cleared
        Folders f("ended");
        Write(f.from / kTitle / "data/slot1.bin", "OLD1");
        Write(f.to / kTitle / "data.recomparch-import/slot9.bin", "HALF");
        Import(f.from, f.to);
        CHECK(Tree(f.to / kTitle).size() == 1 && Read(f.to / kTitle / "data/slot1.bin") == "OLD1");
    }
}

static void LinksAndUnread()
{
    {
        Folders f("links");
        Write(s_base / "disk/GAME2/game/RAAE01/a.bin", "A");
        Write(s_base / "disk/GAME2/saves/s.bin", "S");
        if (!Link(s_base / "disk/GAME2", f.from / "games/GAME2")) return;
        Link(s_base / "nowhere", f.from / "games/GAME3");
        Link(f.from / "games", f.from / "games/GAME4/round");
        Link(s_base / "nowhere", f.from / kTitle / "data/part");
        Write(f.from / kTitle / "data/slot1.bin", "OLD1");
        OldFolderResult r = Import(f.from, f.to);
        CHECK(Read(f.to / "games/GAME2/game/RAAE01/a.bin") == "A" && Read(f.to / "games/GAME2/saves/s.bin") == "S");
        CHECK(!fs::is_symlink(f.to / "games/GAME2"));
        CHECK(Noted(r, "games/GAME3") && Noted(r, "games/GAME4/round"));
        // a save that can't be read whole doesn't come in part
        CHECK(!fs::exists(f.to / kTitle / "data") && Noted(r, "data/part"));
        CHECK(r.failed == 3 && !r.error.empty());
    }
    {   // the save here is on a disk that isn't connected now: its link stays
        Folders f("gone");
        Write(f.from / kTitle / "data/slot1.bin", "OLD1");
        Write(f.from / "gba/saves/x-1.sav", "OLD");
        Link(s_base / "nowhere", f.to / kTitle / "data");
        Link(s_base / "nowhere", f.to / "gba/saves/x-1.sav");
        OldFolderResult r = Import(f.from, f.to);
        CHECK(fs::is_symlink(f.to / kTitle / "data") && fs::is_symlink(f.to / "gba/saves/x-1.sav") && r.savesLeft == 2);
    }
#ifndef _WIN32
    if (geteuid() == 0) { printf("(run as root: folders that can't be read not checked)\n"); return; }
    Folders f("unread");
    Write(f.from / "games/A/game/a.bin", "A");
    Write(f.from / "games/B/game/b.bin", "B");
    Write(f.from / kTitle / "data/slot1.bin", "OLD1");
    Write(f.from / kTitle / "data/sub/slot2.bin", "OLD2");
    const fs::path closed[] = { f.from / "games/A/game", f.from / kTitle / "data/sub" };
    for (const fs::path& p : closed) fs::permissions(p, fs::perms::none);
    OldFolderResult r = Import(f.from, f.to);
    CHECK(Noted(r, "games/A/game") && Read(f.to / "games/B/game/b.bin") == "B");
    CHECK(!fs::exists(f.to / kTitle / "data") && Noted(r, "data/sub") && r.failed == 2 && !r.error.empty());
    for (const fs::path& p : closed) fs::permissions(p, fs::perms::owner_all);
    r = Import(f.from, f.to);
    CHECK(Read(f.to / kTitle / "data/sub/slot2.bin") == "OLD2" && Read(f.to / "games/A/game/a.bin") == "A" && r.notes.empty());
#endif
}

static void TheRest()
{
    {
        Folders f("running");
        Write(f.from / kTitle / "data/slot1.bin", "OLD1");
        OldFolderResult r = Import(f.from, f.to, true);
        CHECK(!r.error.empty() && r.copied == 0 && Tree(f.to).empty());
    }
    {   // the space: a file far bigger than any disk (a hole) that is here already doesn't count
        Folders f("space");
        Write(f.from / "games/A/game/big.iso", "x");
        Write(f.from / "games/A/game/new.bin", "new");
        std::error_code ec;
        const uint64_t huge = fs::space(s_base).available + (1ull << 30);
        fs::resize_file(f.from / "games/A/game/big.iso", huge, ec);
        if (ec) printf("(no file with a hole can be made here: %s)\n", ec.message().c_str());
        else
        {
            OldFolderResult r = Import(f.from, f.to);
            CHECK(r.copied == 0 && !r.error.empty());   // (all of it is to be copied: refused)
            Write(f.to / "games/A/game/big.iso", "here");
            r = Import(f.from, f.to);
            CHECK(Read(f.to / "games/A/game/new.bin") == "new" && r.error.empty());
        }
    }
    {   // settings: replaced once, then they stay, and that is said
        Folders f("settings");
        Write(f.to / "config.ini", "new");
        Write(f.from / "games/A/build/x.o", "O");
        Write(f.from / "games/A/config.ini", "A");
        Write(f.from / "tools/x", "T");
        OldFolderResult r = Import(f.from, f.to);
        CHECK(Read(f.to / "config.ini") == "old" && Read(f.to / "config.ini.before-import") == "new" && r.notes.empty());
        CHECK(!fs::exists(f.to / "games/A/build") && Read(f.to / "games/A/config.ini") == "A" && !fs::exists(f.to / "tools"));
        Write(f.to / "config.ini", "changed");
        r = Import(f.from, f.to);
        CHECK(Read(f.to / "config.ini") == "changed" && Read(f.to / "config.ini.before-import") == "new");
        CHECK(Noted(r, "config.ini"));
    }
    {   // ended between keeping the settings and replacing them: replaced the next time
        Folders f("settings2");
        Write(f.to / "config.ini", "new");
        Write(f.to / "config.ini.before-import", "new");
        Import(f.from, f.to);
        CHECK(Read(f.to / "config.ini") == "old" && Read(f.to / "config.ini.before-import") == "new");
    }
    {
        Folders f("same");
        CHECK(!Import(f.from, f.from).error.empty());
        fs::create_directories(s_base / "nothing");
        CHECK(!Import(s_base / "nothing", f.to).error.empty());
    }
}

// Random folders, brought in once or more, stopped at random places and played in between: each save
// here is always one whole save, never lost, and each old one not here is named.
static void Mixes(int rounds)
{
    const std::vector<std::string> roots = {
        "games/A/nand/title/00010000/52414145/data", "games/A/nand/title/00010000/52414150/data",
        "games/A/nand/memcard/USA", "games/A/saves", "games/B/saves", "nand/title/00010000/52424245/data",
        "saves_waiting/RAAE", "saves_waiting/RAAP", "saves_waiting/GAAE", "games/A/save_backups/c/1", "games/A/nand/shared2",
    };
    std::mt19937 rnd(4711);
    for (int round = 0; round < rounds; round++)
    {
        const fs::path dir = s_base / "mix", from = dir / "old", to = dir / "new";
        fs::remove_all(dir);
        Write(from / "config.ini", "old");
        fs::create_directories(to);
        auto fill = [&](const fs::path& base, const std::string& root, const std::string& who) {
            for (int i = 0, n = 1 + (int)(rnd() % 4); i < n; i++)
            {
                const std::string name = std::string(rnd() % 2 ? "s/" : "") + "f" + std::to_string(rnd() % 5);
                Write(base / root / name, "GAAE " + who + std::string(rnd() % 40000, 'x'));
            }
        };
        for (const std::string& root : roots)
        {
            if (rnd() % 3) fill(from, root, "old" + std::to_string(round));
            if (rnd() % 3 == 0) fill(to, root, "new" + std::to_string(round));
        }
        const auto old = Tree(from);
        std::map<std::string, std::map<std::string, std::string>> have;   // what each save here has to be
        for (const std::string& root : roots) have[root] = Tree(to / root);
        for (int turn = 0, turns = 1 + (int)(rnd() % 4); turn < turns; turn++)
        {
            const bool stop = turn + 1 < turns;
            OldFolderProgress p;
            const uint64_t at = rnd() % 300000;
            std::atomic<bool> over{ false };
            std::thread stopper([&] {
                while (stop && !over)
                    {
                    if (p.done >= at) { p.cancel = true; break; }
                    std::this_thread::yield();
                }
            });
            const OldFolderResult r = OldFolder_Import(from, to, p, false);
            over = true;
            stopper.join();
            for (const std::string& root : roots)
            {
                const auto here = Tree(to / root), theirs = Tree(from / root);
                if (!have[root].empty()) CHECK(here == have[root]);
                else CHECK(here.empty() || here == theirs);
                if (!stop && here != theirs && !theirs.empty() && root.find("save_backups") == std::string::npos)
                    CHECK(Noted(r, root));
                have[root] = here;
                // the player goes on playing now and then
                if (!here.empty() && root.find("saves_waiting") && rnd() % 4 == 0)
                {
                    fill(to, root, "played");
                    have[root] = Tree(to / root);
                }
            }
            for (const auto& [name, text] : Tree(to))
                CHECK(name.find(".recomparch-import") == std::string::npos && !name.ends_with(".part"));
        }
        CHECK(Tree(from) == old);   // the old folder is never changed
        if (s_failed) { printf("(round %d)\n", round); return; }
    }
}

int main(int argc, char** argv)
{
    s_base = fs::temp_directory_path() / ("recomparch_old_folder_test_" +
                                          std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(s_base);
    Saves();
    LinksAndUnread();
    TheRest();
    Mixes(argc > 1 ? atoi(argv[1]) : 60);
    std::error_code ec;
    fs::remove_all(s_base, ec);
    printf("%d of %d checks failed\n", s_failed, s_checks);
    return s_failed ? 1 : 0;
}
