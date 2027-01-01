// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_gci_test: checks the .gci memory card folder (runtime/hw/gci_folder.cpp) on
// made-up saves in a temporary folder of its own: building a card from .gci files, reading
// the card back, picking the newer directory copy, writing changed saves, removing deleted
// ones, leaving other games' files alone, and Dolphin's file names.
// Saves that didn't fit on the card are followed through every order of events: room made, a save
// of the same name made, changed and deleted, the game started again; first as written-out cases,
// then as 60 random runs that compare the folder with what must be in it after every step.
// A full disk while saves are written (a failing close, and on Linux a real ENOSPC from
// /dev/full, and a real cut-off at the close from a file size limit): the old file stays whole and
// the next Sync writes the save; saves from an old card file that couldn't be written stay on the
// not-written list until they are; save import and export put the old file back when a write fails.
// Wii saves are imported and exported whole or not at all: the folder is looked at as it is at every
// step of an import (a program that ends there leaves just that), and with one file that can't be read.
// Usage: recomparch_gci_test   (exit code 0 when every check passes)
#include "hw/gci_folder.h"
#include "hw/old_card.h"
#include "platform/save_file.h"
#include "save_export.h"
#include "save_import.h"
#include "../test_harness/run_folder.h"

#ifdef __linux__
#include <csignal>
#include <linux/capability.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static int s_failed = 0, s_checks = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        s_checks++;                                                                   \
        if (!(cond)) { s_failed++; printf("FAILED line %d: %s\n", __LINE__, #cond); } \
    } while (0)

constexpr size_t kCard = 0x200000;   // 16 Mbit

// a save with a given game ID, file name and number of blocks, each block filled with `fill`
static gci::File MakeSave(const char* id6, const char* name, int blocks, uint8_t fill)
{
    gci::File f;
    f.entry.fill(0);
    memcpy(f.entry.data(), id6, 6);
    memcpy(f.entry.data() + 8, name, strlen(name));   // names here are under 32 characters
    f.entry[0x38] = (uint8_t)(blocks >> 8);
    f.entry[0x39] = (uint8_t)blocks;
    f.data.assign((size_t)blocks * gci::kBlockSize, fill);
    for (int i = 0; i < blocks; i++) f.data[(size_t)i * gci::kBlockSize] = (uint8_t)i;   // blocks differ
    return f;
}

// a formatted card holding these saves
static std::vector<uint8_t> Card(const std::vector<gci::File>& files)
{
    std::vector<uint8_t> card(kCard, 0xFF);
    gci::FormatTables(card.data(), kCard);
    std::vector<std::string> notes;
    gci::WriteCard(card.data(), kCard, files, notes);
    return card;
}

static void WriteFile(const fs::path& p, const std::vector<uint8_t>& b)
{
    std::ofstream f(p, std::ios::binary);
    f.write((const char*)b.data(), (std::streamsize)b.size());
}

static std::vector<uint8_t> ReadFile(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    std::vector<uint8_t> b(f ? (size_t)f.tellg() : 0);
    f.seekg(0);
    f.read((char*)b.data(), (std::streamsize)b.size());
    return b;
}

// a written .gci file holds this save (the first-block field says where it sat on our card)
static bool Holds(const std::vector<uint8_t>& file, const gci::File& save)
{
    std::vector<uint8_t> want = save.Bytes();
    if (file.size() != want.size()) return false;
    want[0x36] = file[0x36];
    want[0x37] = file[0x37];
    return file == want;
}

// The game with its card and its folder: what the program does in a session, without the EXI part
struct Session
{
    fs::path dir;
    gci::Folder folder;
    std::vector<gci::File> onCard;   // what the game sees
    std::vector<std::string> notes;

    explicit Session(const fs::path& d) : dir(d) { Start(); }
    // the game starts (again): the card is built from the folder
    void Start()
    {
        folder = {};
        folder.dir = dir;
        folder.gameCode = "G8ME";
        onCard.clear();
        for (const gci::File& f : Build(folder.Load(notes), &folder.leftOut)) onCard.push_back(f);
    }
    // a card made of these saves, read back: the ones that had room
    std::vector<gci::File> Build(const std::vector<gci::File>& files, std::set<std::string>* leftOut)
    {
        card.assign(kCard, 0xFF);
        gci::FormatTables(card.data(), kCard);
        gci::WriteCard(card.data(), kCard, files, notes, leftOut);
        std::vector<gci::File> on;
        CHECK(gci::ReadCard(card.data(), kCard, on, notes));
        return on;
    }
    int Room() const
    {
        int room = 251;
        for (const gci::File& f : onCard) room -= f.BlockCount();
        return room;
    }
    // the game makes a save, or changes it, and the folder is brought up to date
    void Put(const gci::File& f)
    {
        Drop(f.Key());
        onCard.push_back(f);
        Sync();
    }
    void Delete(const gci::File& f) { Drop(f.Key()); Sync(); }
    void Drop(const std::string& key)
    {
        std::erase_if(onCard, [&](const gci::File& g) { return g.Key() == key; });
    }
    void Sync()
    {
        std::set<std::string> none;
        Build(onCard, &none);
        CHECK(none.empty());   // (the test itself only puts on the card what fits)
        folder.Sync(card.data(), kCard, notes);
    }
    bool OnCard(const gci::File& f) const
    {
        for (const gci::File& g : onCard)
            if (g.Key() == f.Key() && g.data == f.data) return true;
        return false;
    }
    // how many files hold this save, as .gci files (what Load reads) or under any other name
    int Files(const gci::File& f, bool gciOnly) const
    {
        int n = 0;
        for (const auto& it : fs::directory_iterator(dir))
            if (!gciOnly || it.path().extension() == ".gci") n += Holds(ReadFile(it.path()), f);
        return n;
    }

private:
    std::vector<uint8_t> card;
};

// an empty folder of this name in the test's own
static fs::path Fresh(const fs::path& parent, const char* name)
{
    fs::create_directories(parent / name);
    return parent / name;
}

static int TmpFiles(const fs::path& dir)
{
    int n = 0;
    std::error_code ec;
    for (const auto& it : fs::directory_iterator(dir, ec)) n += it.path().extension() == ".tmp";
    return n;
}

// A full disk while a save is written (platform/save_file.h): the old file must stay whole, no
// cut .tmp file may be left, the failure must reach notWritten (the player is told, exi.cpp),
// and the next Sync must write the save once the disk has room again.
static void FailedWrites(const fs::path& tmp)
{
    const gci::File old = MakeSave("G8ME01", "full", 3, 0x61), changed = MakeSave("G8ME01", "full", 3, 0x62),
                    fresh = MakeSave("G8ME01", "new", 2, 0x63);
    const fs::path dir = Fresh(tmp, "full");
    Session s(dir);
    s.Put(old);
    CHECK(s.Files(old, true) == 1 && s.folder.notWritten.empty());

    // the close fails (the last buffered bytes don't fit on the disk): before the fix the cut file
    // was renamed over the save
    g_saveFileFailClose = [](const fs::path&) { return true; };
    s.Put(changed);
    CHECK(s.Files(old, true) == 1 && s.Files(changed, false) == 0);
    CHECK(s.folder.notWritten.size() == 1 && TmpFiles(dir) == 0);
    // a new save that can't be written: no file at all, and none half written
    s.Put(fresh);
    CHECK(s.Files(fresh, false) == 0 && s.folder.notWritten.size() == 2 && TmpFiles(dir) == 0);
    s.notes.clear();
    s.Sync();   // still full: tried again, still nothing lost
    CHECK(s.Files(old, true) == 1 && s.folder.notWritten.size() == 2);
    bool said = false;
    for (const std::string& n : s.notes) said |= n.find("could not write") != std::string::npos;
    CHECK(said);

    // room again: the next Sync writes both (the game didn't have to write again)
    g_saveFileFailClose = nullptr;
    s.Sync();
    CHECK(s.Files(changed, true) == 1 && s.Files(old, false) == 0 && s.Files(fresh, true) == 1);
    CHECK(s.folder.notWritten.empty() && TmpFiles(dir) == 0);
    s.Start();   // and the next start reads them
    CHECK(s.OnCard(changed) && s.OnCard(fresh));

    // the helper itself: false, the reason, the old file as it was
    const fs::path one = dir / "one.bin";
    const std::vector<uint8_t> a(100, 0x11), b(100, 0x22);
    CHECK(SaveFile_Replace(one, a));
    g_saveFileFailClose = [](const fs::path&) { return true; };
    std::string why;
    CHECK(!SaveFile_Replace(one, b, &why) && !why.empty());
    g_saveFileFailClose = nullptr;
    CHECK(ReadFile(one) == a && TmpFiles(dir) == 0);

#ifdef __linux__
    // A real cut from the kernel: it takes no byte past the 50th of a file. A small file stays in the stream's
    // buffer until the flush or the close, so this is the exact failure the old code missed
    rlimit before{};
    CHECK(getrlimit(RLIMIT_FSIZE, &before) == 0);
    void (*oldSignal)(int) = signal(SIGXFSZ, SIG_IGN);
    rlimit small = before;
    small.rlim_cur = 50;
    const fs::path file = s.folder.paths[changed.Key()];
    const gci::File third = MakeSave("G8ME01", "full", 3, 0x64);
    const bool limited = setrlimit(RLIMIT_FSIZE, &small) == 0, wrote = SaveFile_Replace(one, b, &why);
    s.Put(third);   // and a whole save through the folder
    setrlimit(RLIMIT_FSIZE, &before);   // (put back before anything is printed)
    signal(SIGXFSZ, oldSignal);
    CHECK(limited && !wrote && ReadFile(one) == a && Holds(ReadFile(file), changed));
    CHECK(s.folder.notWritten.size() == 1 && TmpFiles(dir) == 0);
    s.Sync();
    CHECK(Holds(ReadFile(file), third) && s.folder.notWritten.empty());
#endif
}

// Another program has a save open for longer than the helper tries: the new one stays beside it and is the save at the next start,
// unless the game has deleted it or the player has put another file there since.
static void KeptForNextTime(const fs::path& tmp)
{
    const gci::File old = MakeSave("G8ME01", "held", 3, 0x51), changed = MakeSave("G8ME01", "held", 3, 0x52), fresh = MakeSave("G8ME01", "made", 2, 0x53),
                    other = MakeSave("G8ME01", "held", 3, 0x54);
    const auto kept = [](const fs::path& dir) {
        int n = 0;
        for (const auto& it : fs::directory_iterator(dir)) n += it.path().filename().string().find(".unsaved-") != std::string::npos;
        return n;
    };
    const auto held = [](const fs::path& from, const fs::path& to) { return from.extension() == ".tmp" && to.extension() == ".gci"; };
    const fs::path dir = Fresh(tmp, "held");
    Session s(dir);
    s.Put(old);
    g_saveFileFailRename = held;
    s.Put(changed);
    CHECK(s.Files(old, true) == 1 && s.folder.notWritten.size() == 1 && kept(dir) == 1 && TmpFiles(dir) == 0);
    s.Start();   // (the rename at the start isn't from a .tmp file: it works)
    CHECK(s.OnCard(changed) && s.Files(changed, true) == 1 && s.Files(old, false) == 0 && kept(dir) == 0);
    CHECK(s.folder.recovered.size() == 1 && s.folder.notUsed.empty());
    // still held at the start: the newer state is on the card, and the next write that works puts it in the file
    s.Put(other);
    g_saveFileFailRename = [](const fs::path&, const fs::path& to) { return to.extension() == ".gci"; };
    s.Start();
    CHECK(s.OnCard(other) && s.Files(changed, true) == 1 && s.folder.recovered.size() == 1);
    g_saveFileFailRename = nullptr;
    s.Sync();
    CHECK(s.Files(other, true) == 1 && s.Files(changed, false) == 0 && kept(dir) == 0);
    // deleted by the game: neither a changed save nor a new one comes back
    g_saveFileFailRename = held;
    s.Put(changed);
    s.Put(fresh);
    CHECK(kept(dir) == 2);
    s.Delete(changed);
    s.Delete(fresh);
    g_saveFileFailRename = nullptr;
    CHECK(kept(dir) == 0);
    s.Start();
    CHECK(s.onCard.empty());
    // the player put another file there: that one counts, the kept one stays under another name
    s.Put(old);
    g_saveFileFailRename = held;
    s.Put(changed);
    g_saveFileFailRename = nullptr;
    const fs::path file = s.folder.paths[old.Key()];
    WriteFile(file, other.Bytes());
    fs::last_write_time(file, fs::last_write_time(file) + std::chrono::seconds(5));
    s.Start();
    CHECK(s.OnCard(other) && s.Files(changed, true) == 0 && s.Files(changed, false) == 1 && kept(dir) == 0);
    CHECK(s.folder.recovered.empty() && s.folder.notUsed.size() == 1);
    s.Start();
    CHECK(s.folder.recovered.empty() && s.folder.notUsed.empty());   // (said once)
    // what an earlier version left when it was ended in the middle of a write goes after ten minutes; a file being written now doesn't
    for (const char* name : { "old.gci.tmp", "new.gci.tmp", "mine.tmp" }) WriteFile(dir / name, { 1, 2, 3 });
    for (const char* name : { "old.gci.tmp", "mine.tmp" }) fs::last_write_time(dir / name, fs::file_time_type::clock::now() - std::chrono::hours(1));
    s.Start();
    CHECK(!fs::exists(dir / "old.gci.tmp") && fs::exists(dir / "new.gci.tmp") && fs::exists(dir / "mine.tmp"));
}

// The cut-off save itself, with nothing faked: on Linux a file size limit (RLIMIT_FSIZE, no root
// needed) makes the kernel refuse bytes past 4096 in an ordinary file (EFBIG; SIGXFSZ ignored so
// the program goes on). A 5000 B save sits whole in the stream's buffer, so the only write that
// fails is the one at the close: the exact failure the old code missed. Only the flush, the close
// check or the size check behind them can catch it: with all of them removed, this fails.
static void RealCutOff(const fs::path& tmp)
{
#ifdef __linux__
    const fs::path dir = Fresh(tmp, "cutoff"), one = dir / "one.bin";
    const std::vector<uint8_t> a(100, 0x31), b(5000, 0x32), c(3000, 0x33);
    CHECK(SaveFile_Replace(one, a));
    rlimit before{};
    CHECK(getrlimit(RLIMIT_FSIZE, &before) == 0);
    if (before.rlim_cur != RLIM_INFINITY && before.rlim_cur < 4096)
    {
        printf("note: file size limit already under 4096 B; the real cut-off case was skipped\n");
        return;
    }
    void (*oldSignal)(int) = signal(SIGXFSZ, SIG_IGN);
    rlimit small = before;
    small.rlim_cur = 4096;
    CHECK(setrlimit(RLIMIT_FSIZE, &small) == 0);
    std::string why;
    const bool wrote = SaveFile_Replace(one, b, &why);
    const bool smallOk = SaveFile_Replace(dir / "small.bin", c);   // under the limit: still written
    setrlimit(RLIMIT_FSIZE, &before);   // (put back before anything else writes)
    signal(SIGXFSZ, oldSignal);
    CHECK(!wrote && !why.empty());
    CHECK(ReadFile(one) == a && TmpFiles(dir) == 0);
    CHECK(smallOk && ReadFile(dir / "small.bin") == c);
    // and with the limit gone the same save is written
    CHECK(SaveFile_Replace(one, b) && ReadFile(one) == b && TmpFiles(dir) == 0);
#else
    (void)tmp;
#endif
}

// A folder under the .tmp name is somebody else's: it stays, and the save is written all the same.
static void TmpNameTaken(const fs::path& tmp)
{
    const fs::path dir = Fresh(tmp, "taken"), one = dir / "one.bin";
    const std::vector<uint8_t> a(100, 0x41), b(100, 0x42);
    CHECK(SaveFile_Replace(one, a));
    fs::path t = one;
    t += ".tmp";
    fs::create_directory(t);   // an empty one: fs::remove would delete it
    std::string why;
    CHECK(SaveFile_Replace(one, b, &why) && why.empty());
    CHECK(fs::is_directory(t) && ReadFile(one) == b);
    fs::remove(t);
}

// A save from an old card file that had no room on the card and that Keep couldn't write: it must
// stay on the not-written list (the card doesn't hold it) until a Sync writes it, so the player isn't
// told "Saves written" too early and the card file isn't renamed while it is the save's only copy.
static void KeepRetried(const fs::path& tmp)
{
    const gci::File onCard = MakeSave("G8ME01", "here", 2, 0x71), left = MakeSave("G8ME01", "big", 3, 0x72),
                    other = MakeSave("G8ME01", "big2", 3, 0x73), game = MakeSave("G8ME01", "big2", 2, 0x74);
    const fs::path dir = Fresh(tmp, "keep");
    Session s(dir);
    s.Put(onCard);
    s.folder.leftOut.insert(left.Key());
    s.folder.leftOut.insert(other.Key());
    g_saveFileFailClose = [](const fs::path&) { return true; };
    s.folder.Keep(left, s.notes);
    s.folder.Keep(other, s.notes);
    CHECK(s.folder.notWritten.size() == 2 && s.folder.notKept.size() == 2 && TmpFiles(dir) == 0);
    s.Sync();   // still failing: still on the list (it used to drop off here)
    CHECK(s.folder.notWritten.size() == 2 && s.folder.notKept.size() == 2);
    CHECK(s.Files(left, false) == 0);
    // the game makes a save with the second one's name (it never saw that one), and the disk has room:
    // its own save gets the name's file, the older one a .left-out file that Load doesn't read
    g_saveFileFailClose = nullptr;
    s.folder.setAside.clear();
    s.Put(game);
    CHECK(s.folder.notWritten.empty() && s.folder.notKept.empty() && TmpFiles(dir) == 0);
    CHECK(s.Files(left, true) == 1 && s.Files(game, true) == 1);
    CHECK(s.Files(other, true) == 0 && s.Files(other, false) == 1 && s.folder.setAside.size() == 1);
    s.Start();   // the next start: the kept save is read, the game's save of that name wins
    CHECK(s.folder.leftOut.empty() && s.OnCard(left) && s.OnCard(game) && !s.OnCard(other));
}

// Import and export keep a copy of the file they replace. It is under its own name the whole time, also at the
// moment the new one is being written (s_watched: a program that is ended just then leaves it there), and when
// the write fails nothing else is left beside it (save_import.cpp, save_export.cpp).
static fs::path s_watched;
static std::vector<uint8_t> s_seen;   // what was under that name while the new file was written
static bool FailTheNewOne(const fs::path& t)
{
    if (t.filename().string().find(".before-") != std::string::npos) return false;   // (the copy: that one works)
    s_seen = ReadFile(s_watched);
    return true;
}
static void ImportExportRestore(const fs::path& tmp)
{
    const fs::path nand = Fresh(tmp, "nand"), src = Fresh(tmp, "src");
    const fs::path cardDir = nand / "memcard" / "USA" / "Card A";
    fs::create_directories(cardDir);
    const gci::File here = MakeSave("G8ME01", "imp", 2, 0x21), in = MakeSave("G8ME01", "imp", 2, 0x22);
    const fs::path herePath = cardDir / here.DolphinName();
    WriteFile(herePath, here.Bytes());
    WriteFile(src / in.DolphinName(), in.Bytes());
    const auto count = [](const fs::path& d) {
        int n = 0;
        for (const auto& it : fs::directory_iterator(d)) n += !it.path().empty();
        return n;
    };
    g_saveFileFailClose = [](const fs::path&) { return true; };
    SaveImportResult r = SaveImport_GameCube(src / in.DolphinName(), "G8ME01", nand);
    g_saveFileFailClose = nullptr;
    CHECK(r.imported == 0 && Holds(ReadFile(herePath), here) && count(cardDir) == 1);
    s_watched = herePath, s_seen.clear();
    g_saveFileFailClose = FailTheNewOne;   // (the copy is made, the new save fails)
    r = SaveImport_GameCube(src / in.DolphinName(), "G8ME01", nand);
    g_saveFileFailClose = nullptr;
    CHECK(r.imported == 0 && Holds(s_seen, here) && Holds(ReadFile(herePath), here) && count(cardDir) == 1);
    r = SaveImport_GameCube(src / in.DolphinName(), "G8ME01", nand);   // room again: imported
    CHECK(r.imported == 1 && Holds(ReadFile(herePath), in) && count(cardDir) == 2);
    CHECK(Holds(ReadFile(herePath.string() + ".before-import"), here));

    const fs::path dest = Fresh(tmp, "dest");
    const SaveImportGame g{ "G8ME01", false, "Test", nand };
    SaveExportResult e = SaveExport_Game(g, dest);
    CHECK(e.exported == 1);
    const fs::path out = dest / "GC" / "USA" / "Card A" / in.DolphinName();
    const std::vector<uint8_t> theirs(77, 0x05);
    WriteFile(out, theirs);   // a different file at the destination
    g_saveFileFailClose = [](const fs::path&) { return true; };
    e = SaveExport_Game(g, dest);
    g_saveFileFailClose = nullptr;
    CHECK(e.exported == 0 && ReadFile(out) == theirs && count(out.parent_path()) == 1);
    s_watched = out, s_seen.clear();
    g_saveFileFailClose = FailTheNewOne;
    e = SaveExport_Game(g, dest);
    g_saveFileFailClose = nullptr;
    CHECK(e.exported == 0 && s_seen == theirs && ReadFile(out) == theirs && count(out.parent_path()) == 1);
    e = SaveExport_Game(g, dest);   // room again: exported, theirs kept beside it
    CHECK(e.exported == 1 && Holds(ReadFile(out), in) && ReadFile(out.string() + ".before-export") == theirs);

    // the old save can't be kept: nothing is replaced. An earlier one that was kept is never written over
    const gci::File third = MakeSave("G8ME01", "imp", 2, 0x23);
    WriteFile(src / in.DolphinName(), third.Bytes());
    g_saveFileFailClose = [](const fs::path& t) { return t.filename().string().find(".before-") != std::string::npos; };
    r = SaveImport_GameCube(src / in.DolphinName(), "G8ME01", nand);
    CHECK(r.imported == 0 && r.failed == 1 && Holds(ReadFile(herePath), in) && count(cardDir) == 2);
    WriteFile(out, theirs);
    e = SaveExport_Game(g, dest);
    CHECK(e.exported == 0 && !e.error.empty() && ReadFile(out) == theirs && count(out.parent_path()) == 2);
    g_saveFileFailClose = nullptr;
    r = SaveImport_GameCube(src / in.DolphinName(), "G8ME01", nand);
    CHECK(r.imported == 1 && Holds(ReadFile(herePath), third) && count(cardDir) == 3);
    CHECK(Holds(ReadFile(herePath.string() + ".before-import"), here) && Holds(ReadFile(herePath.string() + ".before-import-2"), in));

    // a folder that has the save's name is told, and stays
    fs::remove(out);
    fs::create_directories(out / "inside");
    e = SaveExport_Game(g, dest);
    CHECK(e.exported == 0 && !e.error.empty() && !e.lines.empty() && fs::is_directory(out / "inside"));
}

// ---- Wii saves: folders of files that belong together
extern fs::path g_testUserDir;   // stubs.cpp
using Tree = std::map<std::string, std::vector<uint8_t>>;
static Tree ReadTree(const fs::path& dir)
{
    Tree t;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file()) t[it->path().lexically_relative(dir).generic_string()] = ReadFile(it->path());
    return t;
}
static void WriteTree(const fs::path& dir, const Tree& t)
{
    fs::remove_all(dir);
    for (const auto& [name, bytes] : t)
    {
        fs::create_directories((dir / name).parent_path());
        WriteFile(dir / name, bytes);
    }
}
static Tree WiiSave(uint8_t fill)
{
    return { { "banner.bin", std::vector<uint8_t>(900, fill) }, { "sub/more.bin", std::vector<uint8_t>(70, (uint8_t)(fill + 1)) },
             { "zz_save.dat", std::vector<uint8_t>(5000, (uint8_t)(fill + 2)) } };
}
// A file that nobody can read for as long as this lives: open for one program alone on Windows, without any permission elsewhere
// (Linux: root may read everything, so it gives that right up for as long)
struct Unreadable
{
    fs::path file;
#ifdef _WIN32
    HANDLE h;
    explicit Unreadable(const fs::path& p) : file(p), h(CreateFileW(p.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr)) {}
    ~Unreadable() { CloseHandle(h); }
#else
    fs::perms was;
    explicit Unreadable(const fs::path& p) : file(p), was(fs::status(p).permissions())
    {
        fs::permissions(p, fs::perms::none);
#ifdef __linux__
        syscall(SYS_capget, &head, had);
        __user_cap_data_struct now[2] = { had[0], had[1] };
        now[0].effective &= ~(1u << CAP_DAC_OVERRIDE | 1u << CAP_DAC_READ_SEARCH);
        syscall(SYS_capset, &head, now);
#endif
        CHECK(!std::ifstream(p));
    }
    ~Unreadable()
    {
#ifdef __linux__
        syscall(SYS_capset, &head, had);
#endif
        fs::permissions(file, was);
    }
#ifdef __linux__
    __user_cap_header_struct head{ _LINUX_CAPABILITY_VERSION_3, 0 };
    __user_cap_data_struct had[2]{};
#endif
#endif
};
#ifdef _WIN32
// A file that another program has open the ordinary way: everybody may read it, nobody can delete it or rename a folder it is in
struct HeldOpen
{
    HANDLE h;
    explicit HeldOpen(const fs::path& p) : h(CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr)) {}
    ~HeldOpen() { CloseHandle(h); }
};
#else
struct HeldOpen { explicit HeldOpen(const fs::path&) {} };   // (there an open file is in nobody's way)
#endif
// A program's end at any moment: the folder s_box is copied at every file and every rename of an import, just before it happens
static fs::path s_box, s_boxes;
static int s_ends = 0;
static bool Ends(const fs::path&)
{
    const fs::path to = s_boxes / std::to_string(s_ends++);
    fs::copy(s_box, to, fs::copy_options::recursive);
    for (const auto& e : fs::recursive_directory_iterator(s_box))   // (with their times)
        if (e.is_regular_file()) fs::last_write_time(to / e.path().lexically_relative(s_box), e.last_write_time());
    return false;
}
static bool EndsAtRename(const fs::path& from, const fs::path&) { return Ends(from); }
template <class F> static int AtEveryStep(const fs::path& box, const fs::path& boxes, const F& what)
{
    s_box = box, s_boxes = boxes, s_ends = 0;
    fs::create_directories(boxes);
    g_saveFileFailClose = Ends, g_saveFileFailRename = EndsAtRename;
    what();
    g_saveFileFailClose = nullptr, g_saveFileFailRename = nullptr;
    return s_ends;
}

static void WiiSaves(const fs::path& tmp)
{
    const std::string id = "RZZE01";
    const fs::path place = fs::path("title") / "00010000" / "525a5a45" / "data";
    const fs::path root = Fresh(tmp, "wii"), box = root / "box", src = root / "src" / "525a5a45" / "data";
    const Tree old = WiiSave(0x10), fresh = WiiSave(0x40);
    WriteTree(src, fresh);
    const auto beside = [&](const fs::path& data) {
        std::set<std::string> names;
        for (const auto& e : fs::directory_iterator(data.parent_path())) names.insert(e.path().filename().string());
        return names;
    };

    // whole: the new one in place, the old one beside it, nothing else
    WriteTree(box / place, old);
    SaveImportResult r;
    int steps = AtEveryStep(box, root / "ends", [&] { r = SaveImport_Wii(src, id, box); });
    CHECK(r.imported == 3 && r.failed == 0 && r.error.empty() && ReadTree(box / place) == fresh);
    CHECK(ReadTree(fs::path((box / place).string() + ".before-import")) == old);
    CHECK(beside(box / place) == (std::set<std::string>{ "data", "data.before-import" }));

    // the program ends at any step: the save under the name is the old one or the new one, whole, once the game starts
    CHECK(steps >= 8);   // (three files, each closed and renamed, and three folders' renames)
    int isOld = 0, isNew = 0;
    for (int i = 0; i < steps; i++)
    {
        const fs::path one = root / "ends" / std::to_string(i);
        SaveImport_Recover(id, one);
        const Tree now = ReadTree(one / place);
        CHECK(now == old || now == fresh);
        isOld += now == old, isNew += now == fresh;
        CHECK(!fs::exists((one / place).string() + ".import-ready"));
        CHECK(SaveImport_Wii(src, id, one).imported == 3 && ReadTree(one / place) == fresh);   // (and another try works)
    }
    CHECK(isOld > 0 && isNew > 0);
    fs::remove_all(root / "ends");

    // one file can't be read, or one can't be written: nothing is imported, and nothing lies about
    WriteTree(box / place, old);
    fs::remove_all((box / place).string() + ".before-import");
    {
        Unreadable u(src / "zz_save.dat");
        r = SaveImport_Wii(src, id, box);
        CHECK(r.imported == 0 && r.failed == 1 && !r.error.empty());
    }
    CHECK(ReadTree(box / place) == old && beside(box / place) == std::set<std::string>{ "data" });
    g_saveFileFailClose = [](const fs::path& t) { return t.filename().string().find("more") != std::string::npos; };
    r = SaveImport_Wii(src, id, box);
    g_saveFileFailClose = nullptr;
    CHECK(r.imported == 0 && !r.error.empty() && ReadTree(box / place) == old && beside(box / place) == std::set<std::string>{ "data" });
    // the old save can't step aside; the new one can't take its name (then the old one comes back)
    for (const char* step : { ".before-import", "data" })
    {
        static std::string s_stuck;
        s_stuck = step;
        g_saveFileFailRename = [](const fs::path& from, const fs::path& to) {
            return to.filename() == s_stuck && from.filename().string().find(".before-") == std::string::npos ? true
                                                                            : to.filename().string().ends_with(s_stuck) && s_stuck != "data";
        };
        r = SaveImport_Wii(src, id, box);
        g_saveFileFailRename = nullptr;
        CHECK(r.imported == 0 && !r.error.empty() && ReadTree(box / place) == old && beside(box / place) == std::set<std::string>{ "data" });
    }

    // another program opens a file of the new save just before that gets its name. The folder can't be renamed then, and a file that
    // is held can't be deleted: what has the ready name must stay whole, or the next start makes part of a save the save.
    // (held: really open, on Windows; else only the rename is refused)
    const Tree third = WiiSave(0x70);
    const fs::path src3 = root / "src3" / "525a5a45" / "data", ready = (box / place).string() + ".import-ready";
    WriteTree(src3, third);
#ifdef _WIN32
    const std::initializer_list<bool> ways = { false, true };
#else
    const std::initializer_list<bool> ways = { false };
#endif
    for (const bool held : ways)
        for (const bool had : { false, true })
        {
            static bool s_held;
            static std::unique_ptr<HeldOpen> s_open;
            s_held = held;
            fs::remove_all(box);
            if (had) WriteTree(box / place, old);
            g_saveFileFailRename = [](const fs::path& from, const fs::path&) {
                if (from.filename() != "data.import-ready") return false;
                if (s_held && !s_open) s_open = std::make_unique<HeldOpen>(from / "sub" / "more.bin");
                return !s_held;
            };
            r = SaveImport_Wii(src, id, box);
            CHECK(r.imported == 0 && r.failed == 1 && !r.error.empty() && ReadTree(ready) == fresh);
            CHECK((r.error.find("nothing imported") != std::string::npos) == had && ReadTree(box / place) == (had ? old : Tree()));
            // a start, and the player's next try (another save), while it is still held
            SaveImport_Recover(id, box);
            CHECK(ReadTree(ready) == fresh && ReadTree(box / place) == (had ? old : Tree()));
            r = SaveImport_Wii(src3, id, box);
            CHECK(r.imported == 0 && r.failed == 1 && !r.error.empty());
            CHECK(ReadTree(ready) == fresh && ReadTree(box / place) == (had ? old : Tree()));
            // free again: the next start has the whole new save, or the old one where there was one; and nothing lies about
            s_open.reset();
            g_saveFileFailRename = nullptr;
            SaveImport_Recover(id, box);
            CHECK(ReadTree(box / place) == (had ? old : fresh) && beside(box / place) == std::set<std::string>{ "data" });
            CHECK(SaveImport_Wii(src3, id, box).imported == 3 && ReadTree(box / place) == third);
        }
    // an import while an earlier one's ready folder waits for its name: the later one replaces it, and only when it is whole itself
    fs::remove_all(box);
    WriteTree(ready, fresh);
    g_saveFileFailRename = [](const fs::path& from, const fs::path& to) {   // (the recovery fails, and the new one can't be finished)
        return (from.filename() == "data.import-ready" && to.filename() == "data") || from.filename() == "data.importing";
    };
    r = SaveImport_Wii(src3, id, box);
    CHECK(r.imported == 0 && r.failed == 1 && ReadTree(ready) == fresh && !fs::exists(box / place));
    static int s_times;
    s_times = 0;
    g_saveFileFailRename = [](const fs::path& from, const fs::path& to) {   // (only the recovery fails)
        if (to.filename() == "data.import-ready") s_times = 1;
        return from.filename() == "data.import-ready" && to.filename() == "data" && !s_times;
    };
    r = SaveImport_Wii(src3, id, box);
    g_saveFileFailRename = nullptr;
    CHECK(r.imported == 3 && ReadTree(box / place) == third && beside(box / place) == std::set<std::string>{ "data" });
    // a file of an import that was cut off long ago, which isn't in this save, doesn't get into it
    WriteTree((box / place).string() + ".importing", { { "stray.bin", { 1, 2, 3 } } });
    CHECK(SaveImport_Wii(src, id, box).imported == 3 && ReadTree(box / place) == fresh);
    WriteTree(box / place, old);

    // export: one of our files can't be read, so none of the save is written over Dolphin's
    const SaveImportGame g{ id, true, "Test", box };
    const fs::path dest = root / "dolphin", there = dest / "Wii" / place;
    WriteTree(there, fresh);
    {
        Unreadable u(box / place / "banner.bin");
        const SaveExportResult e = SaveExport_Game(g, dest);
        CHECK(e.exported == 0 && e.failed == 1 && !e.error.empty() && e.lines.size() == 1);
        CHECK(ReadTree(there) == fresh);
    }
    // the new save can't be written whole, the one there can't step aside, or the new one can't get the name: one sentence, and there is
    // what there was, with nothing beside it
    Tree theirs = fresh;
    theirs["only_theirs.bin"] = { 7 };
    WriteTree(there, theirs);
    const auto refused = [&] {
        const SaveExportResult e = SaveExport_Game(g, dest);
        CHECK(e.exported == 0 && e.failed == 1 && !e.error.empty() && e.lines.size() == 1);
        CHECK(e.lines.size() == 1 && e.lines[0].find("nothing was changed") != std::string::npos);
        CHECK(ReadTree(there) == theirs && beside(there) == std::set<std::string>{ "data" });
    };
    g_saveFileFailClose = [](const fs::path& t) { return t.filename().string().find("zz_save") != std::string::npos; };
    refused();
    g_saveFileFailClose = nullptr;
    g_saveFileFailRename = [](const fs::path& from, const fs::path&) { return from.filename() == "data"; };
    refused();
    g_saveFileFailRename = [](const fs::path& from, const fs::path&) { return from.filename() == "data.exporting"; };
    refused();
    g_saveFileFailRename = nullptr;
#ifdef _WIN32
    {   // (Dolphin has one file open)
        HeldOpen h(there / "sub" / "more.bin");
        refused();
    }
#endif
    // the one there can't come back either: both are whole, and the player reads where
    g_saveFileFailRename = [](const fs::path&, const fs::path& to) { return to.filename() == "data"; };
    SaveExportResult e = SaveExport_Game(g, dest);
    g_saveFileFailRename = nullptr;
    CHECK(e.exported == 0 && e.failed == 1 && e.lines.size() == 1 && !fs::exists(there));
    CHECK(ReadTree(there.string() + ".before-export") == theirs && ReadTree(there.string() + ".exporting") == old);
    fs::rename(there.string() + ".before-export", there);
    // whole: ours in place, theirs whole beside it. Then the same once more: nothing is done
    e = SaveExport_Game(g, dest);
    CHECK(e.exported == 3 && e.failed == 0 && e.error.empty() && ReadTree(there) == old);
    CHECK(ReadTree(there.string() + ".before-export") == theirs);
    CHECK(beside(there) == (std::set<std::string>{ "data", "data.before-export" }));
    e = SaveExport_Game(g, dest);
    CHECK(e.exported == 3 && e.lines.size() == 1 && beside(there).size() == 2);
    // a folder that has the name of one of the save's files: it steps aside with the rest
    fs::remove(there / "zz_save.dat");
    fs::create_directories(there / "zz_save.dat" / "inside");
    e = SaveExport_Game(g, dest);
    CHECK(e.exported == 3 && ReadTree(there) == old && fs::is_directory(there.string() + ".before-export-2/zz_save.dat/inside"));
    // the program ends at any step: whichever save has the name is whole, and the one that was there is whole somewhere
    WriteTree(there, theirs);
    fs::remove_all(there.string() + ".before-export");
    fs::remove_all(there.string() + ".before-export-2");
    steps = AtEveryStep(dest, root / "ends", [&] { CHECK(SaveExport_Game(g, dest).exported == 3); });
    CHECK(steps >= 8);
    for (int i = 0; i < steps; i++)
    {
        const fs::path one = root / "ends" / std::to_string(i) / "Wii" / place;
        const Tree now = ReadTree(one), kept = ReadTree(one.string() + ".before-export");
        CHECK(now == theirs || (kept == theirs && (now == old || (now.empty() && ReadTree(one.string() + ".exporting") == old))));
    }
    fs::remove_all(root / "ends");
#ifndef _WIN32
    // Dolphin's folder is a link to one elsewhere: it stays one
    WriteTree(root / "elsewhere" / "data", theirs);
    fs::remove_all(there);
    fs::create_directory_symlink(root / "elsewhere" / "data", there);
    CHECK(SaveExport_Game(g, dest).exported == 3 && fs::is_symlink(there) && ReadTree(root / "elsewhere" / "data") == old);
#endif
    fs::remove_all(root);
}

// GameCube saves and memory cards that another program has open: the player reads that, and not that they are damaged or that
// there are none; and what is there stays as it is
extern fs::path g_testDolphinDir;   // stubs.cpp
static void LockedCards(const fs::path& tmp)
{
    const fs::path root = Fresh(tmp, "locked"), nand = root / "nand", card = nand / "memcard" / "USA" / "Card A", dolphin = root / "dolphin";
    const gci::File one = MakeSave("G8ME01", "one", 2, 0x11), two = MakeSave("G8ME01", "two", 2, 0x12);
    const SaveImportGame g{ "G8ME01", false, "Test", nand };
    fs::create_directories(card);
    fs::create_directories(dolphin / "GC");
    WriteFile(card / one.DolphinName(), one.Bytes());
    g_testDolphinDir = dolphin;
    const auto says = [](const std::string& error, const std::vector<std::string>& lines, const char* what) {
        std::string all = error;
        for (const std::string& l : lines) all += "\n" + l;
        return all.find(what) != std::string::npos;
    };
    const auto told = [&](const std::string& error, const std::vector<std::string>& lines) {
        for (const char* wrong : { "shorter than", "not a formatted", "no GameCube saves", "no saves here", "No saves to" }) CHECK(!says(error, lines, wrong));
        return says(error, lines, "couldn't be read (does another program have it open?)");
    };
    const fs::path cardFile = dolphin / "GC" / "MemoryCardA.USA.raw";
    {   // export: our only save is locked
        Unreadable u(card / one.DolphinName());
        for (const SaveExportResult& e : { SaveExport_Game(g, root / "out"), SaveExport_All({ g }, false, root / "out"), SaveExport_ToDolphin(g) })
            CHECK(e.exported == 0 && e.failed == 1 && !e.error.empty() && e.lines.size() == 1 && told(e.error, e.lines));
        CHECK(!fs::exists(cardFile));
        // with one more that isn't: that one goes, and the other is named
        WriteFile(card / two.DolphinName(), two.Bytes());
        const SaveExportResult e = SaveExport_Game(g, root / "out");
        CHECK(e.exported == 1 && e.failed == 1 && e.error.empty() && told(e.error, e.lines) && says("", e.lines, one.DolphinName().c_str()));
    }
    // export: Dolphin's memory card is locked, or isn't one
    CHECK(SaveExport_ToDolphin(g).exported == 2);
    const std::vector<uint8_t> whole = ReadFile(cardFile);
    {
        Unreadable u(cardFile);
        const SaveExportResult e = SaveExport_ToDolphin(g);
        CHECK(e.exported == 0 && e.failed == 1 && !e.error.empty() && told(e.error, e.lines));
    }
    CHECK(ReadFile(cardFile) == whole);
    WriteFile(cardFile, std::vector<uint8_t>(whole.size(), 0));
    SaveExportResult e = SaveExport_ToDolphin(g);
    CHECK(e.exported == 0 && e.failed == 1 && !e.error.empty() && says("", e.lines, "not a formatted memory card"));
    WriteFile(cardFile, whole);
    // import: a save, a folder with only that in it, a memory card, and Dolphin's whole folder
    const SaveImportGame to{ "G8ME01", false, "Test", root / "nand2" };
    const fs::path src = root / "src";
    fs::create_directories(src);
    WriteFile(src / "a.gci", one.Bytes());
    {
        Unreadable u(src / "a.gci"), v(cardFile);
        for (const SaveImportResult& r : { SaveImport_All(src / "a.gci", { to }, false), SaveImport_All(src, { to }, false), SaveImport_All(cardFile, { to }, false),
                                           SaveImport_All(dolphin, { to }, false), SaveImport_GameCube(src, to.id, to.nand) })
            CHECK(r.imported == 0 && r.failed == 1 && told(r.error, r.lines));
        // (one that can be read comes in all the same)
        WriteFile(src / "b.gci", two.Bytes());
        const SaveImportResult r = SaveImport_All(src, { to }, false);
        CHECK(r.imported == 1 && r.failed == 1 && told(r.error, r.lines));
    }
    CHECK(SaveImport_All(dolphin, { to }, false).imported == 2);   // (free again)
    g_testDolphinDir = "recomparch-gci-test-no-such-folder";
    fs::remove_all(root);
}

// A disc that installs a channel too (Mario Kart Wii) has its save in another folder of titles: its tmd.bin says so, and the import,
// the export, the saves that waited, the counting and the finishing of a cut-off import all follow it
static void ChannelDiscs(const fs::path& tmp)
{
    const fs::path root = Fresh(tmp, "channel"), disc = root / "disc", none = root / "none", other = root / "other";
    const auto tmd = [](const fs::path& install, unsigned char kind, const char* id) {
        std::vector<uint8_t> t(0x200);
        t[0x18D] = 1, t[0x18F] = kind;
        std::memcpy(&t[0x190], id, 4);
        WriteTree(install, { { "tmd.bin", t } });
    };
    tmd(disc, 4, "RZZE");
    CHECK(Wii_TitlesFolder(disc, "RZZE01") == "00010004");
    CHECK(Wii_TitlesFolder(disc, "RYYE01") == "00010000");   // (another game's)
    CHECK(Wii_TitlesFolder(none, "RZZE01") == "00010000");   // (left out when the disc was unpacked)
    tmd(other, 0, "RZZE");
    CHECK(Wii_TitlesFolder(other, "RZZE01") == "00010000");

    const fs::path right = fs::path("title") / "00010004" / "525a5a45" / "data", wrong = fs::path("title") / "00010000" / "525a5a45" / "data";
    const Tree save = WiiSave(0x40);
    SaveImportGame g{ "RZZE01", true, "Test", root / "nand", Wii_TitlesFolder(disc, "RZZE01") };
    // from Dolphin's user folder, which keeps it in the same place
    WriteTree(root / "dolphin" / "Wii" / right, save);
    CHECK(SaveImport_All(root / "dolphin", { g }, true).imported == 3);
    CHECK(ReadTree(g.nand / right) == save && !fs::exists(g.nand / wrong));
    CHECK(SaveImport_SaveFolder(g) == g.nand / right && SaveImport_SaveCount(g) == 3);
    // an import that was cut off is finished there
    fs::rename(g.nand / right, (g.nand / right).parent_path() / "data.import-ready");
    CHECK(SaveImport_SaveCount(g) == 3 && ReadTree(g.nand / right) == save);
    // two in one folder: the disc's own place counts, and one with files before an empty one
    const Tree stale = WiiSave(0x10);
    WriteTree(root / "two" / "title" / "00010000" / "525a5a45" / "data", stale);
    WriteTree(root / "two" / right, save);
    CHECK(SaveImport_Wii(root / "two", g.id, root / "two-nand", g.titles).imported == 3 && ReadTree(root / "two-nand" / right) == save);
    CHECK(SaveImport_Wii(root / "two", g.id, root / "two-nand2").imported == 3 && ReadTree(root / "two-nand2" / wrong) == stale);
    fs::remove_all(root / "two" / wrong);
    fs::create_directories(root / "two" / wrong);
    CHECK(SaveImport_Wii(root / "two", g.id, root / "two-nand3").imported == 3);
    // one that an older version put where the game doesn't look gets to its place, but never over one that is there
    SaveImportGame o = g;
    o.nand = root / "old";
    WriteTree(o.nand / wrong, stale);
    fs::create_directories(o.nand / right);
    CHECK(SaveImport_SaveCount(o) == 3 && ReadTree(o.nand / right) == stale && !fs::exists(o.nand / wrong));
    WriteTree(o.nand / wrong, save);
    CHECK(SaveImport_SaveCount(o) == 3 && ReadTree(o.nand / right) == stale && ReadTree(o.nand / wrong) == save);
    // imported before the game was there: it waits, and goes to the right folder at the first start
    g_testUserDir = root / "user";
    CHECK(SaveImport_All(root / "dolphin", {}, true, SaveImport_WaitingDir()).imported == 3);
    CHECK(SaveImport_TakeWaiting(g.id, root / "first", g.titles) == 3);
    CHECK(ReadTree(root / "first" / right) == save && !fs::exists(root / "first" / wrong));
    g_testUserDir = "recomparch-gci-test-no-such-folder";
    // and back to Dolphin
    CHECK(SaveExport_Game(g, root / "out").exported == 3);
    CHECK(ReadTree(root / "out" / "Wii" / right) == save && !fs::exists(root / "out" / "Wii" / wrong));
}

// Saves imported before their game was installed (SaveImport_TakeWaiting): used once, whenever the program ends and
// whatever can't be renamed. Afterwards the game's own progress is never replaced by them.
static void WaitingSaves(const fs::path& tmp)
{
    const fs::path root = Fresh(tmp, "waiting"), srcWii = root / "src" / "525a5a45" / "data", place = fs::path("title") / "00010000" / "525a5a45" / "data";
    const fs::path card = fs::path("memcard") / "USA" / "Card A";
    const gci::File had = MakeSave("G8ME01", "wait", 2, 0x31), in = MakeSave("G8ME01", "wait", 2, 0x32), played = MakeSave("G8ME01", "wait", 2, 0x33);
    const Tree wiiHad = WiiSave(0x10), wiiIn = WiiSave(0x40), wiiPlayed = WiiSave(0x70);
    WriteTree(srcWii, wiiIn);
    WriteFile(root / "in.gci", in.Bytes());
    // (saves from an earlier install of the game: older than the import, so they are replaced)
    const auto start = [&](const fs::path& box, bool wii) {
        fs::remove_all(box);
        fs::create_directories(box / "nand" / card);
        g_testUserDir = box / "user";
        if (wii) WriteTree(box / "nand" / place, wiiHad);
        else WriteFile(box / "nand" / card / in.DolphinName(), had.Bytes());
        for (const auto& e : fs::recursive_directory_iterator(box / "nand"))
            if (e.is_regular_file()) fs::last_write_time(e.path(), fs::file_time_type::clock::now() - std::chrono::hours(48));
        CHECK(SaveImport_All(wii ? srcWii : root / "in.gci", {}, wii, SaveImport_WaitingDir()).imported > 0);
    };
    const auto take = [&](const fs::path& box, bool wii) {
        g_testUserDir = box / "user";
        return SaveImport_TakeWaiting(wii ? "RZZE01" : "G8ME01", box / "nand");
    };
    const auto is = [&](const fs::path& box, bool wii, const gci::File& f, const Tree& t) {
        return wii ? ReadTree(box / "nand" / place) == t : Holds(ReadFile(box / "nand" / card / f.DolphinName()), f);
    };
    const auto play = [&](const fs::path& box, bool wii) {   // the game saves
        if (wii) WriteTree(box / "nand" / place, wiiPlayed);
        else WriteFile(box / "nand" / card / in.DolphinName(), played.Bytes());
    };
    for (const bool wii : { false, true })
    {
        const fs::path box = root / "box", waits = box / "user" / "saves_waiting" / (wii ? "RZZE" : "G8ME");
        start(box, wii);
        const int steps = AtEveryStep(box, root / "ends", [&] { CHECK(take(box, wii) > 0); });
        CHECK(is(box, wii, in, wiiIn) && !fs::exists(waits) && fs::exists(waits.string() + ".imported"));
        CHECK(take(box, wii) == 0);
        // the program ended at any step: the next start has the imported save, and what is played after it stays
        CHECK(steps >= 4);
        for (int i = 0; i < steps; i++)
        {
            const fs::path one = root / "ends" / std::to_string(i);
            take(one, wii);
            CHECK(is(one, wii, in, wiiIn));
            play(one, wii);
            take(one, wii);
            CHECK(is(one, wii, played, wiiPlayed));
        }
        fs::remove_all(root / "ends");
        // the folder can't get its new name, and can't be marked either: used once all the same
        for (const bool marked : { true, false })
        {
            start(box, wii);
            g_saveFileFailRename = [](const fs::path&, const fs::path& to) { return to.filename().string().find(".imported") != std::string::npos; };
            if (!marked) g_saveFileFailClose = [](const fs::path& t) { return t.filename().string().find("imported.txt") != std::string::npos; };
            CHECK(take(box, wii) > 0 && is(box, wii, in, wiiIn) && fs::exists(waits) && fs::exists(waits / "imported.txt") == marked);
            play(box, wii);
            CHECK(take(box, wii) == 0 && is(box, wii, played, wiiPlayed));
            if (marked)   // (also with a clock that was set back: the note says it)
            {
                for (const auto& e : fs::recursive_directory_iterator(box / "nand"))
                    if (e.is_regular_file()) fs::last_write_time(e.path(), fs::file_time_type::clock::now() - std::chrono::hours(48));
                CHECK(take(box, wii) == 0 && is(box, wii, played, wiiPlayed));
            }
            g_saveFileFailRename = nullptr, g_saveFileFailClose = nullptr;
            CHECK(take(box, wii) == 0 && is(box, wii, played, wiiPlayed) && !fs::exists(waits));
        }
        // used, but the folder kept its name; the game is uninstalled, and the player imports for it again: these are new saves, which
        // the old note must not call used. (The folder can be renamed by then, or still can't)
        for (const bool still : { false, true })
        {
            start(box, wii);
            const auto stuck = [](const fs::path&, const fs::path& to) { return to.filename().string().find(".imported") != std::string::npos; };
            g_saveFileFailRename = stuck;
            CHECK(take(box, wii) > 0 && fs::exists(waits / "imported.txt"));
            play(box, wii);
            for (const auto& e : fs::recursive_directory_iterator(box / "nand"))
                if (e.is_regular_file()) fs::last_write_time(e.path(), fs::file_time_type::clock::now() - std::chrono::hours(48));
            if (!still) g_saveFileFailRename = nullptr;
            SaveImport_All(wii ? srcWii : root / "in.gci", {}, wii, SaveImport_WaitingDir());
            CHECK(fs::exists(waits) && !fs::exists(waits / "imported.txt"));
            CHECK(fs::exists(waits.string() + ".imported") == !still);
            g_saveFileFailRename = nullptr;
            CHECK(take(box, wii) > 0 && is(box, wii, in, wiiIn) && !fs::exists(waits));
        }
        // the import fails (a full disk): it is tried again, but not over what the game has saved since
        start(box, wii);
        g_saveFileFailClose = [](const fs::path&) { return true; };
        CHECK(take(box, wii) == 0 && is(box, wii, had, wiiHad) && fs::exists(waits));
        g_saveFileFailClose = nullptr;
        CHECK(take(box, wii) > 0 && is(box, wii, in, wiiIn) && !fs::exists(waits));
    }
    g_testUserDir = "recomparch-gci-test-no-such-folder";
    fs::remove_all(root);
}

static void LeftOutSaves(const fs::path& tmp)
{
    const gci::File other = MakeSave("G8ME01", "aaa", 150, 0x51), old = MakeSave("G8ME01", "zzz", 200, 0x52),
                    made = MakeSave("G8ME01", "zzz", 3, 0x53), changed = MakeSave("G8ME01", "zzz", 3, 0x54);
    // (0.gci is read first, so it gets the room.) The file names the program gives, and the player's own
    for (const char* name : { "", "z.gci", "Z.GCI" })
    {
        const fs::path dir = Fresh(tmp, *name ? (*name == 'z' ? "left1" : "left2") : "left0");
        const fs::path file = dir / (*name ? std::string(name) : old.DolphinName());
        WriteFile(dir / "0.gci", other.Bytes());
        WriteFile(file, old.Bytes());
        Session s(dir);
        CHECK(s.OnCard(other) && !s.OnCard(old) && s.folder.leftOut.size() == 1);
        // the game writes to its card, and makes room: the file stays where it is
        s.Sync();
        s.Delete(other);
        CHECK(ReadFile(file) == old.Bytes());
        // it makes a save of the same name: both are kept, and the next start sees the new one
        s.Put(made);
        CHECK(s.Files(old, false) == 1 && s.Files(old, true) == 0);
        CHECK(s.Files(made, true) == 1);
        CHECK(s.folder.setAside.size() == 1 && ReadFile(s.folder.setAside[0]) == old.Bytes());
        CHECK(s.folder.leftOut.empty());
        // changed: written over the new one's own file, and nothing more is put aside
        s.Put(changed);
        CHECK(s.Files(changed, true) == 1 && s.Files(made, false) == 0 && s.Files(old, false) == 1);
        s.Start();
        CHECK(s.OnCard(changed) && s.onCard.size() == 1 && s.folder.leftOut.empty());
        // deleted, before or after a new start: it is gone for good, and the old one is still kept
        s.Delete(changed);
        CHECK(s.Files(changed, false) == 0 && s.Files(old, false) == 1);
        s.Start();
        CHECK(s.onCard.empty());
        // the player puts the old one back, under its name
        std::error_code ec;
        fs::rename(dir / (file.filename().string() + ".left-out"), dir / "back.gci", ec);
        CHECK(!ec);
        s.Start();
        CHECK(s.OnCard(old));
    }
    {   // made and deleted in the same session
        const fs::path dir = Fresh(tmp, "left3");
        WriteFile(dir / "0.gci", other.Bytes());
        WriteFile(dir / "z.gci", old.Bytes());
        Session s(dir);
        s.Delete(other);
        s.Put(made);
        s.Delete(made);
        CHECK(s.Files(made, false) == 0 && s.Files(old, false) == 1);
        s.Start();
        CHECK(s.onCard.empty() && s.Files(old, false) == 1);
    }
    {   // the same name left out and made again, twice: two files put aside, none over the other
        const fs::path dir = Fresh(tmp, "left4");
        gci::File other_old = old;
        other_old.data[100] = 0x77;
        const gci::File& old2 = other_old;
        for (const gci::File* o : { &old, &old2 })
        {
            WriteFile(dir / "0.gci", other.Bytes());
            WriteFile(dir / "z.gci", o->Bytes());
            Session s(dir);
            s.Delete(other);
            s.Put(made);
            s.Delete(made);
        }
        Session s(dir);
        CHECK(s.onCard.empty() && s.Files(old, false) == 1 && s.Files(old2, false) == 1);
    }
    {   // the game makes exactly the save that was left out: nothing to put aside; deleted, it goes
        const fs::path dir = Fresh(tmp, "left5");
        WriteFile(dir / "0.gci", other.Bytes());
        WriteFile(dir / "z.gci", old.Bytes());
        Session s(dir);
        s.Delete(other);
        s.Put(old);
        CHECK(s.Files(old, false) == 1 && s.folder.setAside.empty());
        s.Delete(old);
        CHECK(s.Files(old, false) == 0);
    }
    {   // the old file can't be renamed (its new name would be too long): it stays, the new save gets a name of its own
        const fs::path dir = Fresh(tmp, "left6");
        const fs::path file = dir / (std::string(248, 'z') + ".gci");
        WriteFile(dir / "0.gci", other.Bytes());
        WriteFile(file, old.Bytes());
        if (fs::exists(file))   // (Windows: only with long paths switched on)
        {
            Session s(dir);
            s.Delete(other);
            s.Put(made);
            CHECK(ReadFile(file) == old.Bytes() && s.Files(made, true) == 1);
        }
    }
    {   // a card file from before the folder with more on it than fits: Keep writes the rest out
        const fs::path dir = Fresh(tmp, "left7");
        Session s(dir);
        s.folder.leftOut.insert(old.Key());
        s.folder.Keep(old, s.notes);
        CHECK(s.Files(old, true) == 1);
        s.Sync();
        CHECK(s.Files(old, true) == 1);   // (not on the card, and not the game's to delete)
        s.Put(made);
        CHECK(s.Files(old, false) == 1 && s.Files(made, true) == 1);
        s.Start();
        CHECK(s.OnCard(made));
    }
}

// Files in the folder that aren't the save's own are never written over, and a second file of a
// save neither hides a newer one nor brings a deleted one back.
static void OtherFiles(const fs::path& tmp)
{
    const gci::File one = MakeSave("G8ME01", "save", 2, 0x61), two = MakeSave("G8ME01", "save", 2, 0x62);
    {   // a file that can't be read as a save, under the name a new save would get
        const fs::path dir = Fresh(tmp, "other0");
        std::vector<uint8_t> cut = one.Bytes();
        cut.resize(cut.size() - 100);
        WriteFile(dir / one.DolphinName(), cut);
        Session s(dir);
        s.Put(two);
        CHECK(s.Files(two, true) == 1 && ReadFile(dir / (one.DolphinName() + ".left-out")) == cut);
    }
    {   // two files of one save: the second is put aside when the game deletes the save
        const fs::path dir = Fresh(tmp, "other1");
        WriteFile(dir / "a.gci", one.Bytes());
        WriteFile(dir / "b.gci", two.Bytes());
        Session s(dir);
        CHECK(s.OnCard(one));
        s.Delete(one);
        CHECK(s.Files(two, false) == 1);
        s.Start();
        CHECK(s.onCard.empty());
    }
    {   // two files of a save that didn't fit, and the game makes one of that name: both are put aside.
        // The names sort before the new file's, so one left behind would be what the next start loads
        const fs::path dir = Fresh(tmp, "other4");
        const gci::File big = MakeSave("G8ME01", "big", 250, 0x65);
        WriteFile(dir / "00a.gci", big.Bytes());
        WriteFile(dir / "00b.gci", one.Bytes());
        WriteFile(dir / "00c.gci", two.Bytes());
        const gci::File made = MakeSave("G8ME01", "save", 1, 0x66);
        Session s(dir);
        CHECK(s.OnCard(big) && s.onCard.size() == 1);
        s.Put(made);
        CHECK(s.Files(one, false) == 1 && s.Files(one, true) == 0);
        CHECK(s.Files(two, false) == 1 && s.Files(two, true) == 0);
        s.Start();
        CHECK(s.OnCard(big) && s.OnCard(made) && s.onCard.size() == 2);
    }
    {   // file names outside the system's code page (Windows: turning them into text the plain way throws)
        const fs::path dir = Fresh(tmp, "other3");
        const fs::path name = dir / fs::path(u8"\u30bb\u30fc\u30d6.gci");
        WriteFile(name, one.Bytes());
        WriteFile(dir / fs::path(u8"\u30bb\u30fc\u30d62.gci"), two.Bytes());
        Session s(dir);
        s.Put(two);
        CHECK(Holds(ReadFile(name), two));
        s.Delete(two);
        CHECK(!fs::exists(name) && s.Files(two, false) == 1);
    }
    {   // two names that differ only in upper and lower case (one file on Windows): the game copies
        // its save to the other name and deletes the first
        const fs::path dir = Fresh(tmp, "other2");
        const gci::File lower = MakeSave("G8ME01", "file", 2, 0x63), upper = MakeSave("G8ME01", "FILE", 2, 0x64);
        Session s(dir);
        s.Put(lower);
        s.Put(upper);
        CHECK(s.Files(lower, true) == 1 && s.Files(upper, true) == 1);
        s.Delete(lower);
        CHECK(s.Files(lower, false) == 0 && s.Files(upper, true) == 1);
        s.Start();
        CHECK(s.OnCard(upper) && s.onCard.size() == 1);
    }
}

// The folder is backed up right before it changes: beforeChange is called while every file is still as
// it was, whatever the change is, and not at all when there is none.
static void BeforeAChange(const fs::path& tmp)
{
    const fs::path dir = Fresh(tmp, "backup");
    using Files = std::map<fs::path, std::vector<uint8_t>>;
    auto all = [&] {
        Files files;
        for (const auto& it : fs::directory_iterator(dir)) files[it.path().filename()] = ReadFile(it.path());
        return files;
    };
    const gci::File big = MakeSave("G8ME01", "big", 200, 0x71), out = MakeSave("G8ME01", "out", 100, 0x72),
                    made = MakeSave("G8ME01", "new", 2, 0x73), changed = MakeSave("G8ME01", "new", 2, 0x74),
                    again = MakeSave("G8ME01", "out", 1, 0x75), kept = MakeSave("G8ME01", "kept", 100, 0x76);
    WriteFile(dir / "a.gci", big.Bytes());
    WriteFile(dir / "b.gci", out.Bytes());
    Session s(dir);
    CHECK(s.OnCard(big) && s.folder.leftOut.size() == 1);
    int calls = 0;
    Files backup;   // what the first call finds, as in a session of the program
    s.folder.beforeChange = [&] { if (!calls++) backup = all(); };
    auto backedUp = [&](auto&& change) {
        const Files before = all();
        calls = 0;
        backup.clear();
        change();
        return calls > 0 && backup == before && all() != before;
    };
    CHECK(backedUp([&] { s.Put(made); }));
    CHECK(backedUp([&] { s.Put(changed); }));
    CHECK(backedUp([&] { s.Put(again); }));   // (the file of the one that didn't fit gets another name)
    CHECK(backedUp([&] { s.Delete(changed); }));
    CHECK(backedUp([&] { s.folder.Keep(kept, s.notes); }));
    s.folder.leftOut.insert(kept.Key());   // (as the program does; else it would count as deleted)
    const Files before = all();
    calls = 0;
    s.Sync();
    s.folder.Keep(kept, s.notes);   // (it has its file)
    CHECK(calls == 0 && all() == before);
}

// Random runs: a game that makes, changes and deletes saves and is started again, over a folder
// with more in it than the card holds. After every step: each save on the card has exactly one
// .gci file, with its bytes; nothing else is there for Load but the saves that were left out; and
// every save ever left out is still in the folder, whole, unless a later start put it on the card
// (from then on it is the game's).
static void RandomRuns(const fs::path& tmp)
{
    for (uint32_t run = 0; run < 60 && !s_failed; run++)
    {
        std::mt19937 rng(run);
        auto pick = [&](int n) { return (int)(rng() % (uint32_t)n); };
        auto save = [&] {
            gci::File f = MakeSave("G8ME01", std::string(1, (char)('p' + pick(4))).c_str(), 1 + pick(6) * 20, (uint8_t)rng());
            f.data[5] = (uint8_t)rng(), f.data[6] = (uint8_t)rng(), f.data[7] = (uint8_t)rng();
            return f;
        };
        const fs::path dir = Fresh(tmp, "random");
        for (int i = pick(6); i >= 0; i--) WriteFile(dir / (std::string(1, (char)('a' + i)) + ".gci"), save().Bytes());
        std::vector<gci::File> owed;   // left out at some start, and not on the card since
        Session s(dir);
        auto started = [&] {
            for (const gci::File& f : s.onCard)
                std::erase_if(owed, [&](const gci::File& o) { return o.Key() == f.Key() && o.data == f.data; });
            for (const std::string& key : s.folder.leftOut)
            {
                gci::File f;
                std::string why;
                CHECK(gci::ParseGci(ReadFile(s.folder.paths[key]), f, why));
                bool have = false;
                for (const gci::File& o : owed) have = have || (o.Key() == f.Key() && o.data == f.data);
                if (!have) owed.push_back(f);
            }
        };
        started();
        for (int step = 0; step < 25 && !s_failed; step++)
        {
            switch (pick(4))
            {
            case 0:
            {
                const std::vector<gci::File> before = s.onCard;
                const bool allThere = s.folder.leftOut.empty();
                s.Start();
                started();
                if (allThere)   // nothing else in the folder competes for the card
                    for (const gci::File& f : before) CHECK(s.OnCard(f));
                break;
            }
            case 1:
                if (!s.onCard.empty()) s.Delete(gci::File(s.onCard[(size_t)pick((int)s.onCard.size())]));
                break;
            default:
            {
                gci::File f = save();
                int room = s.Room();
                for (const gci::File& g : s.onCard) room += g.Key() == f.Key() ? g.BlockCount() : 0;
                if (f.BlockCount() <= room) s.Put(f);
            }
            }
            std::vector<std::pair<bool, std::vector<uint8_t>>> files;   // is it a .gci file; its bytes
            for (const auto& it : fs::directory_iterator(dir))
                files.emplace_back(it.path().extension() == ".gci", ReadFile(it.path()));
            auto count = [&](const gci::File& f, bool gciOnly) {
                return std::count_if(files.begin(), files.end(), [&](const auto& x) { return (x.first || !gciOnly) && Holds(x.second, f); });
            };
            for (const gci::File& f : s.onCard) CHECK(count(f, true) == 1);
            for (const gci::File& o : owed) CHECK(count(o, false) >= 1);
        }
        if (s_failed) printf("random run %u\n", run);
        fs::remove_all(dir);
    }
}

// An old card file (hw/old_card.h): read until its saves are in the folder, and never again after that, also when it couldn't be renamed
static void OldCardFile(const fs::path& tmp)
{
    const fs::path dir = tmp / "oldcard", raw = dir / "GTSE01_A.raw", noted = dir / "GTSE01_A.raw.moved", done = dir / "GTSE01_A.raw.converted";
    fs::create_directories(dir);
    const auto put = [](const fs::path& p, const std::string& bytes) { std::ofstream(p, std::ios::binary) << bytes; };
    const auto held = [](bool on) {   // another program has the card file open
        g_saveFileFailRename = on ? +[](const fs::path&, const fs::path& to) { return to.filename().string().find(".converted") != std::string::npos; } : nullptr;
    };
    std::vector<std::string> notes;
    std::vector<uint8_t> card(8, 0xFF);
    gci::OldCard c;
    CHECK(!c.Open(raw, card, notes) && !c.There() && c.Moved() && c.Finish(notes, 0) && notes.empty());

    // whole: read, renamed, the note names the new name. A shorter file leaves the rest of the card erased, a longer one is cut
    put(raw, "abcd");
    CHECK(c.Open(raw, card, notes) && card == std::vector<uint8_t>({ 'a', 'b', 'c', 'd', 0xFF, 0xFF, 0xFF, 0xFF }) && !c.Moved());
    CHECK(c.Finish(notes, 0) && !fs::exists(raw) && fs::exists(done) && !fs::exists(noted) && !c.There());
    CHECK(notes.size() == 1 && notes[0].find("is now GTSE01_A.raw.converted") != std::string::npos);
    put(raw, "ABCDEFGHIJ");
    CHECK(c.Open(raw, card, notes) && card == std::vector<uint8_t>({ 'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H' }));

    // held: it isn't said that it has the new name, and said once; the next start (and the one after) doesn't read it
    notes.clear();
    held(true);
    CHECK(!c.Finish(notes, 0) && c.Moved() && c.There() && fs::exists(raw) && fs::exists(noted));
    CHECK(notes.size() == 1 && notes[0].find("can't be renamed yet") != std::string::npos && notes[0].find("is now") == std::string::npos);
    CHECK(!c.Finish(notes, 0) && notes.size() == 1);
    for (int start = 0; start < 2; start++)
    {
        gci::OldCard next;
        CHECK(!next.Open(raw, card, notes) && next.There() && next.Moved() && !next.Finish(notes, 0) && fs::exists(noted));
    }
    // the player puts another card file there: that one is read
    put(raw, "ABCDEFGHIK");
    CHECK(c.Open(raw, card, notes) && !c.Moved());
    CHECK(!c.Finish(notes, 0));
    // free again at a later start: renamed, without taking the place of the one that is there
    held(false);
    CHECK(!c.Open(raw, card, notes) && c.Finish(notes, 0) && !fs::exists(raw) && !fs::exists(noted));
    std::error_code ec;
    CHECK(fs::file_size(done, ec) == 4 && fs::file_size(dir / "GTSE01_A.raw.converted2", ec) == 10);

    // held, and the disk is full too: said as it is, and noted as soon as that works
    put(raw, "abcd");
    notes.clear();
    held(true);
    g_saveFileFailClose = [](const fs::path&) { return true; };
    CHECK(c.Open(raw, card, notes) && !c.Finish(notes, 0) && !fs::exists(noted) && notes.size() == 1 && notes[0].find("would come back") != std::string::npos);
    g_saveFileFailClose = nullptr;
    CHECK(!c.Finish(notes, 0) && fs::exists(noted) && notes.size() == 2);
    held(false);
    // the player took the card file away: the note goes too
    fs::remove(raw);
    CHECK(!c.Open(raw, card, notes) && !fs::exists(noted));
    // there, but nobody can read it (a folder of that name): left alone, and said
    fs::create_directories(raw / "inside");
    notes.clear();
    CHECK(!c.Open(raw, card, notes) && !c.There() && c.Finish(notes, 0) && fs::exists(raw / "inside") && notes.size() == 1 && notes[0].find("can't be read now") != std::string::npos);
    fs::remove_all(dir);
}

int main()
{
    std::vector<std::string> notes;

    // 1. card round trip: what goes on the card comes back the same
    gci::File a = MakeSave("G8ME01", "mariost_save_file", 3, 0x11);
    gci::File b = MakeSave("GALE01", "SuperSmashBros0110290334", 1, 0x22);
    std::vector<uint8_t> card = Card({a, b});
    std::vector<gci::File> back;
    CHECK(gci::ReadCard(card.data(), kCard, back, notes));
    CHECK(back.size() == 2);
    if (back.size() == 2)
    {
        CHECK(back[0].Key() == a.Key() && back[0].data == a.data);
        CHECK(back[1].Key() == b.Key() && back[1].data == b.data);
        // everything in the entry before the first-block field is the same
        CHECK(memcmp(back[0].entry.data(), a.entry.data(), 0x36) == 0);
    }

    // 2. an empty, formatted card has no saves; an unformatted one is not valid
    std::vector<uint8_t> empty = Card({});
    CHECK(gci::ReadCard(empty.data(), kCard, back, notes) && back.empty());
    std::vector<uint8_t> blank(kCard, 0xFF);
    CHECK(!gci::ReadCard(blank.data(), kCard, back, notes));

    // 3. the newer directory copy wins: delete save b in the backup copy, with a higher counter
    {
        std::vector<uint8_t> c = card;
        uint8_t* dir2 = c.data() + gci::kBlockSize * 2;
        memset(dir2 + gci::kEntrySize, 0xFF, gci::kEntrySize);
        dir2[0x1FFA] = 0; dir2[0x1FFB] = 1;
        gci::Checksum(dir2, 0x1FFC, dir2 + 0x1FFC);
        CHECK(gci::ReadCard(c.data(), kCard, back, notes) && back.size() == 1);
        // a bad checksum makes that copy invalid even with the higher counter
        dir2[0x1FFC] ^= 1;
        CHECK(gci::ReadCard(c.data(), kCard, back, notes) && back.size() == 2);
    }

    // 4. a broken block chain leaves that save out, with a note
    {
        std::vector<uint8_t> c = card;
        for (int copy = 0; copy < 2; copy++)
        {
            uint8_t* bat = c.data() + gci::kBlockSize * (3 + copy);
            bat[0x0A] = 0; bat[0x0B] = 2;   // block 5 -> block 2 (a system block)
            gci::Checksum(bat + 4, gci::kBlockSize - 4, bat);
        }
        size_t before = notes.size();
        CHECK(gci::ReadCard(c.data(), kCard, back, notes) && back.size() == 1);
        CHECK(notes.size() == before + 1);
    }

    // a broken chain that runs into another save's blocks: they stay that save's, which is whole
    {
        std::vector<uint8_t> c = Card({ a, MakeSave("G8ME01", "whole", 2, 0x23) });   // blocks 5 to 7, and 8 and 9
        for (int copy = 0; copy < 2; copy++)
        {
            uint8_t* bat = c.data() + gci::kBlockSize * (3 + copy);
            bat[0x0A] = 0; bat[0x0B] = 9;   // block 5 -> block 9, the other save's last
            gci::Checksum(bat + 4, gci::kBlockSize - 4, bat);
        }
        std::set<std::string> broken;
        CHECK(gci::ReadCard(c.data(), kCard, back, notes, &broken) && back.size() == 1);
        CHECK(back.size() == 1 && back[0].Key() == "G8ME01/whole" && back[0].data == MakeSave("G8ME01", "whole", 2, 0x23).data);
        CHECK(broken == std::set<std::string>{ a.Key() });
    }

    // 5. too many blocks: the save that does not fit is left out
    {
        std::vector<uint8_t> c(kCard, 0xFF);
        gci::FormatTables(c.data(), kCard);
        size_t before = notes.size();
        gci::WriteCard(c.data(), kCard, {MakeSave("G8ME01", "big", 250, 1), MakeSave("G8ME01", "big2", 2, 2)}, notes);
        CHECK(notes.size() == before + 1);
        CHECK(gci::ReadCard(c.data(), kCard, back, notes) && back.size() == 1);
    }

    // 6. Dolphin's file names, with characters Windows does not allow escaped
    CHECK(a.DolphinName() == "01-G8ME-mariost_save_file.gci");
    CHECK(MakeSave("G8ME01", "a/b:c", 1, 0).DolphinName() == "01-G8ME-a__2f__b__3a__c.gci");

    // 7. .gci parsing: the size has to match the block count
    gci::File parsed;
    std::string why;
    CHECK(gci::ParseGci(a.Bytes(), parsed, why) && parsed.Key() == a.Key() && parsed.data == a.data);
    std::vector<uint8_t> cut = a.Bytes();
    cut.pop_back();
    CHECK(!gci::ParseGci(cut, parsed, why));

    // 8. the folder: load, write changes, add, delete; another game's file stays
    fs::path dir = NewRunFolder("recomparch_gci_test");
    std::error_code ec;
    WriteFile(dir / "my old name.gci", a.Bytes());   // this game's save, not under Dolphin's name
    WriteFile(dir / "01-GALE-melee.gci", b.Bytes()); // another game's save
    WriteFile(dir / "junk.gci", {1, 2, 3});          // not a save
    gci::Folder folder;
    folder.dir = dir;
    folder.gameCode = "G8ME";
    size_t before = notes.size();
    std::vector<gci::File> loaded = folder.Load(notes);
    CHECK(loaded.size() == 1 && loaded[0].Key() == a.Key());
    CHECK(notes.size() == before + 1);   // the junk file

    // nothing changed: nothing written
    std::vector<uint8_t> c = Card(loaded);
    auto stamp = fs::last_write_time(dir / "my old name.gci");
    before = notes.size();
    folder.Sync(c.data(), kCard, notes);
    CHECK(notes.size() == before);
    CHECK(fs::last_write_time(dir / "my old name.gci") == stamp);

    // the game changed its save and made a second one: the first goes back to its own file
    gci::File a2 = MakeSave("G8ME01", "mariost_save_file", 3, 0x33);
    gci::File n = MakeSave("G8ME01", "mariost_option", 1, 0x44);
    c = Card({a2, n});
    folder.Sync(c.data(), kCard, notes);
    CHECK(Holds(ReadFile(dir / "my old name.gci"), a2));
    CHECK(Holds(ReadFile(dir / "01-G8ME-mariost_option.gci"), n));
    CHECK(!fs::exists(dir / "01-G8ME-mariost_save_file.gci"));

    // the game deleted the first save: its file goes; the other game's files stay
    c = Card({n});
    folder.Sync(c.data(), kCard, notes);
    CHECK(!fs::exists(dir / "my old name.gci"));
    CHECK(fs::exists(dir / "01-G8ME-mariost_option.gci"));
    CHECK(ReadFile(dir / "01-GALE-melee.gci") == b.Bytes());
    CHECK(fs::exists(dir / "junk.gci"));

    // a card that is not valid at the moment (being formatted) writes and removes nothing
    folder.Sync(blank.data(), kCard, notes);
    CHECK(fs::exists(dir / "01-G8ME-mariost_option.gci"));

    // two saves that don't fit on one card together (251 blocks): the second is left out of the
    // card, and stays in the folder when the game writes to the card
    {
        fs::path full = dir / "full";
        fs::create_directories(full);
        gci::File big1 = MakeSave("G8ME01", "big one", 200, 0x31), big2 = MakeSave("G8ME01", "big two", 200, 0x32);
        WriteFile(full / "a.gci", big1.Bytes());
        WriteFile(full / "b.gci", big2.Bytes());
        gci::Folder f;
        f.dir = full;
        f.gameCode = "G8ME";
        std::vector<gci::File> both = f.Load(notes);
        CHECK(both.size() == 2);
        std::vector<uint8_t> card(kCard, 0xFF);
        gci::FormatTables(card.data(), kCard);
        gci::WriteCard(card.data(), kCard, both, notes, &f.leftOut);
        CHECK(f.leftOut.size() == 1);
        f.Sync(card.data(), kCard, notes);
        CHECK(fs::exists(full / "a.gci") && fs::exists(full / "b.gci"));

        // a save whose block chain on the card is damaged: not written out, and its file not removed
        const size_t bat = gci::kBlockSize * 3;
        card[bat + 0x0A] = 0xFF;       // the first block's successor: not a block of the card
        card[bat + 0x0B] = 0x00;
        gci::Checksum(card.data() + bat + 4, gci::kBlockSize - 4, card.data() + bat);
        memcpy(card.data() + bat + gci::kBlockSize, card.data() + bat, gci::kBlockSize);
        f.Sync(card.data(), kCard, notes);
        CHECK(ReadFile(full / "a.gci") == big1.Bytes());
        CHECK(fs::exists(full / "b.gci"));
    }

    // damaged cards: every directory entry naming the same blocks (127 saves as big as the card
    // would be 127 times its size in memory), and files no card's size
    {
        std::vector<uint8_t> card = Card({ MakeSave("G8ME01", "one", 100, 0x41) });
        uint8_t* d = card.data() + gci::kBlockSize;
        for (int i = 1; i < gci::kMaxEntries; i++)
        {
            memcpy(d + i * gci::kEntrySize, d, gci::kEntrySize);
            d[i * gci::kEntrySize + 8] = (uint8_t)i;   // (another file name)
        }
        gci::Checksum(d, 0x1FFC, d + 0x1FFC);
        memcpy(d + gci::kBlockSize, d, gci::kBlockSize);
        std::vector<gci::File> got;
        CHECK(gci::ReadCard(card.data(), card.size(), got, notes));
        CHECK(got.size() == 1);   // each block belongs to one save

        std::vector<uint8_t> huge((size_t)gci::kBlockSize * 4096, 0xFF);
        gci::FormatTables(huge.data(), huge.size());
        CHECK(!gci::ReadCard(huge.data(), huge.size(), got, notes));
        CHECK(!gci::ReadCard(card.data(), gci::kBlockSize * 4, got, notes));
    }

    // saves that didn't fit, in every order of events; files that aren't the save's own
    LeftOutSaves(dir);
    OtherFiles(dir);
    BeforeAChange(dir);
    RandomRuns(dir);
    FailedWrites(dir);
    KeptForNextTime(dir);
    OldCardFile(dir);
    RealCutOff(dir);
    TmpNameTaken(dir);
    KeepRetried(dir);
    ImportExportRestore(dir);
    WiiSaves(dir);
    ChannelDiscs(dir);
    LockedCards(dir);
    WaitingSaves(dir);

    // no temporary files left behind
    int tmp = 0;
    for (const auto& it : fs::directory_iterator(dir)) tmp += it.path().extension() == ".tmp";
    CHECK(tmp == 0);

    // 9. regions
    CHECK(gci::RegionFolder("G8ME01") == "USA" && gci::RegionFolder("G8MJ01") == "JAP" &&
          gci::RegionFolder("G8MP01") == "EUR");

    fs::remove_all(dir, ec);   // only the folder this test made
    printf("%d of %d checks passed\n", s_checks - s_failed, s_checks);
    return s_failed ? 1 : 0;
}
