// SPDX-License-Identifier: GPL-3.0-or-later
// Saves on the Wii's NAND (runtime/ios/nand_host.h: "Whatever moment the program ends at, a file on
// the PC is the old one or the new one, whole"). Included by main.cpp, twice over:
//  * SaveRuleTests: each rule by itself, with a made-up clock;
//  * StopAndKillTests: a made-up game that saves in the ways games do runs as a program of its own
//    (this one, started with --saver) and is stopped 48 times and killed 24 times at random moments,
//    always on the same NAND. After each the files must be whole, and no older than the last save the
//    game had finished.
#include <atomic>
#include <chrono>
#include <random>
#include <thread>
#ifdef _WIN32
#include <process.h>
#else
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

static const std::string kSaveFolder = "/title/00010000/52534245/data";

static u64 s_clock = 0;
static u64 MadeUpClock() { return s_clock; }

static void MakeSaveFolder(FS::NandHostFileSystem& nand)
{
    for (const char* dir : {"/title", "/title/00010000", "/title/00010000/52534245", "/title/00010000/52534245/data", "/tmp"})
        nand.CreateDirectory(0, 0, dir, 0, kRW);
}

// the file made (if it isn't there), written and closed, as a game does
static bool Save(FS::NandHostFileSystem& nand, const std::string& path, const std::string& text)
{
    nand.CreateFile(0, 0, path, 0, kRW);
    auto f = nand.OpenFile(0, 0, path, FS::Mode::Write);
    if (!f) return false;
    const FS::Fd fd = f->Release();
    return nand.WriteBytesToFile(fd, (const u8*)text.data(), (u32)text.size()).has_value() && nand.Close(fd) == ResultCode::Success;
}

static std::string Load(FS::NandHostFileSystem& nand, const std::string& path)
{
    auto f = nand.OpenFile(0, 0, path, FS::Mode::Read);
    if (!f) return "(none)";
    const FS::Fd fd = f->Release();
    std::string s(nand.GetFileStatus(fd)->size, '\0');
    nand.ReadBytesFromFile(fd, (u8*)s.data(), (u32)s.size());
    nand.Close(fd);
    return s;
}

static void Wait(FS::NandHostFileSystem& nand, u64 ms)
{
    s_clock += ms;
    nand.Settle();
}

static bool s_diskFull = false, s_held = false;

// another program has the file and lets nobody read it, as long as this lives
struct Unreadable
{
#ifdef _WIN32
    HANDLE h;
    explicit Unreadable(const fs::path& p) : h(CreateFileW(p.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr)) {}
    ~Unreadable() { CloseHandle(h); }
    bool Works() const { return h != INVALID_HANDLE_VALUE; }
#else
    fs::path p;
    explicit Unreadable(const fs::path& path) : p(path) { fs::permissions(p, fs::perms::none); }
    ~Unreadable() { fs::permissions(p, fs::perms::owner_read | fs::perms::owner_write); }
    bool Works() const { return geteuid() != 0; }   // (root may read everything)
#endif
};

static void SaveRuleTests(const fs::path& root)
{
    s_clock = 1'000'000;
    FS::NandHostFileSystem nand(Utf8(root), MadeUpClock);
    MakeSaveFolder(nand);
    const std::string file = kSaveFolder + "/save.bin", other = kSaveFolder + "/other.bin";
    const fs::path host = nand.HostPath(file), hostOther = nand.HostPath(other);
    Wait(nand, 1000);
    CHECK(!nand.Unfinished());

    // delete, create, write, close: the old file is there until the new one is whole
    CHECK(Save(nand, file, "old save"));
    CHECK(ReadHostFile(host) == "old save");
    CHECK(nand.Delete(0, 0, file) == ResultCode::Success);
    CHECK(nand.GetMetadata(0, 0, file).error() == ResultCode::NotFound);   // the game sees it gone
    CHECK(nand.OpenFile(0, 0, file, FS::Mode::Read).error() == ResultCode::NotFound);
    CHECK(nand.Delete(0, 0, file) == ResultCode::NotFound);
    CHECK(nand.ReadDirectory(0, 0, kSaveFolder)->empty());
    CHECK(nand.GetDirectoryStats(kSaveFolder)->used_inodes == 1);
    CHECK(ReadHostFile(host) == "old save");
    CHECK(nand.CreateFile(0, 0, file, 0, kRW) == ResultCode::Success);
    CHECK(nand.CreateFile(0, 0, file, 0, kRW) == ResultCode::AlreadyExists);
    CHECK(nand.GetMetadata(0, 0, file)->size == 0 && Load(nand, file).empty());
    CHECK(ReadHostFile(host) == "old save");
    {
        const FS::Fd fd = nand.OpenFile(0, 0, file, FS::Mode::ReadWrite)->Release();
        CHECK(*nand.WriteBytesToFile(fd, (const u8*)"new ", 4) == 4u);
        CHECK(nand.GetMetadata(0, 0, file)->size == 4);   // (the size is what the game has written)
        Wait(nand, 500);
        CHECK(*nand.WriteBytesToFile(fd, (const u8*)"save!", 5) == 5u);
        CHECK(ReadHostFile(host) == "old save" && nand.Unfinished());
        CHECK(nand.Close(fd) == ResultCode::Success);
    }
    CHECK(ReadHostFile(host) == "new save!");
    Wait(nand, 299);
    CHECK(nand.Unfinished());   // (the game may be about to write the next file)
    Wait(nand, 1);
    CHECK(!nand.Unfinished());

    // an empty file comes after a second without a change, one that stays deleted goes five seconds after that
    CHECK(nand.Delete(0, 0, file) == ResultCode::Success);
    CHECK(nand.CreateFile(0, 0, other, 0, kRW) == ResultCode::Success);
    Wait(nand, 999);
    CHECK(fs::exists(host) && !fs::exists(hostOther) && nand.Unfinished());
    Wait(nand, 1);
    CHECK(fs::exists(host) && fs::exists(hostOther));
    Wait(nand, 4999);
    CHECK(fs::exists(host));
    Wait(nand, 1);
    CHECK(!fs::exists(host) && !nand.Unfinished());
    // ... and not while its successor is half written under another name
    CHECK(Save(nand, file, "whole") && nand.Delete(0, 0, other) == ResultCode::Success);
    Wait(nand, 5000);
    CHECK(!fs::exists(hostOther) && nand.CreateFile(0, 0, other, 0, kRW) == ResultCode::Success);
    {
        const FS::Fd fd = nand.OpenFile(0, 0, other, FS::Mode::Write)->Release();
        CHECK(nand.Delete(0, 0, file) == ResultCode::Success);
        for (int i = 0; i < 28; i++)
        {
            nand.WriteBytesToFile(fd, (const u8*)"piece", 5);
            Wait(nand, 100);
        }
        Wait(nand, 7400);   // (longer than kDeletedLongest since it was deleted, all at once)
        CHECK(fs::exists(host));
        CHECK(nand.Close(fd) == ResultCode::Success);
        Wait(nand, 5000);
        CHECK(!fs::exists(host));
        CHECK(nand.Delete(0, 0, other) == ResultCode::Success);
        Wait(nand, 5000);
        Save(nand, other, "");
        Wait(nand, 1000);
    }
    // ... and when the game goes on changing other things, after ten
    CHECK(nand.Delete(0, 0, other) == ResultCode::Success);
    for (int i = 0; i < 99; i++)
    {
        Save(nand, file, "x");
        Wait(nand, 100);
    }
    CHECK(fs::exists(hostOther));
    Save(nand, file, "x");
    Wait(nand, 100);
    CHECK(!fs::exists(hostOther));

    // made and deleted again before it was ever written: nothing on the PC
    CHECK(nand.CreateFile(0, 0, other, 0, kRW) == ResultCode::Success && nand.Delete(0, 0, other) == ResultCode::Success);
    Wait(nand, 5000);
    CHECK(!fs::exists(hostOther) && !nand.Unfinished());

    // a rename over the old save: in one step, also of contents that aren't on the PC yet
    CHECK(Save(nand, file, "one") && Save(nand, "/tmp/next", "two"));
    CHECK(nand.Rename(0, 0, "/tmp/next", file) == ResultCode::Success);
    CHECK(ReadHostFile(host) == "two" && !fs::exists(root / "tmp" / "next"));
    CHECK(Save(nand, other, "three") && nand.Delete(0, 0, file) == ResultCode::Success);
    CHECK(ReadHostFile(host) == "two");
    CHECK(nand.Rename(0, 0, other, file) == ResultCode::Success);
    CHECK(ReadHostFile(host) == "three" && Load(nand, file) == "three" && Load(nand, other) == "(none)");
    CHECK(nand.CreateFile(0, 0, other, 0, kRW) == ResultCode::Success);   // (empty, not on the PC)
    CHECK(nand.Rename(0, 0, other, file) == ResultCode::Success);
    CHECK(fs::exists(host) && ReadHostFile(host).empty() && nand.ReadDirectory(0, 0, kSaveFolder)->size() == 1);
    CHECK(nand.Rename(0, 0, file, kSaveFolder + "/no/file") == ResultCode::NotFound);

    // a deleted folder made anew doesn't show what was in it, and its files stay until they are written
    const std::string slot = kSaveFolder + "/slot";
    CHECK(nand.CreateDirectory(0, 0, slot, 0, kRW) == ResultCode::Success);
    CHECK(Save(nand, slot + "/a", "a1") && Save(nand, slot + "/b", "b1"));
    CHECK(nand.Delete(0, 0, slot) == ResultCode::Success);
    CHECK(nand.ReadDirectory(0, 0, slot).error() == ResultCode::NotFound);
    CHECK(nand.CreateFile(0, 0, slot + "/a", 0, kRW) == ResultCode::NotFound);
    CHECK(nand.CreateDirectory(0, 0, slot, 0, kRW) == ResultCode::Success);
    CHECK(nand.ReadDirectory(0, 0, slot)->empty());
    CHECK(Save(nand, slot + "/a", "a2"));
    CHECK(ReadHostFile(nand.HostPath(slot + "/a")) == "a2" && ReadHostFile(nand.HostPath(slot + "/b")) == "b1");
    CHECK(*nand.ReadDirectory(0, 0, slot) == std::vector<std::string>{"a"});
    Wait(nand, 5000);
    CHECK(!fs::exists(nand.HostPath(slot + "/b")) && ReadHostFile(nand.HostPath(slot + "/a")) == "a2");
    CHECK(nand.Delete(0, 0, slot) == ResultCode::Success);
    Wait(nand, 5000);
    CHECK(!fs::exists(nand.HostPath(slot)));
    // a file where a deleted folder was, and a folder where a deleted file was
    CHECK(nand.CreateDirectory(0, 0, slot, 0, kRW) == ResultCode::Success && Save(nand, slot + "/a", "a"));
    CHECK(nand.Delete(0, 0, slot) == ResultCode::Success && Save(nand, slot, "a file"));
    CHECK(ReadHostFile(nand.HostPath(slot)) == "a file");
    CHECK(nand.Delete(0, 0, slot) == ResultCode::Success && nand.CreateDirectory(0, 0, slot, 0, kRW) == ResultCode::Success);
    Wait(nand, 1000);
    CHECK(fs::is_directory(nand.HostPath(slot)));

    // two handles on one file share it (The Beatles: Rock Band, PokePark), whichever closes last
    {
        CHECK(Save(nand, file, "........"));
        const FS::Fd a = nand.OpenFile(0, 0, file, FS::Mode::ReadWrite)->Release();
        const FS::Fd b = nand.OpenFile(0, 0, file, FS::Mode::ReadWrite)->Release();
        CHECK(*nand.WriteBytesToFile(a, (const u8*)"AAAA", 4) == 4u);
        u8 four[4] = {};
        CHECK(*nand.ReadBytesFromFile(b, four, 4) == 4u && std::memcmp(four, "AAAA", 4) == 0);
        CHECK(*nand.WriteBytesToFile(b, (const u8*)"BBBB", 4) == 4u);
        CHECK(nand.Delete(0, 0, file) == ResultCode::InUse && nand.Delete(0, 0, kSaveFolder) == ResultCode::InUse);
        CHECK(nand.Rename(0, 0, file, other) == ResultCode::InUse);
        CHECK(nand.Close(b) == ResultCode::Success && ReadHostFile(host) == "AAAABBBB");
        CHECK(nand.Close(a) == ResultCode::Success && ReadHostFile(host) == "AAAABBBB");
    }

    // a file kept open and written all the time: on the PC every 5 s at the latest, from 3 s on at a rest
    {
        const FS::Fd fd = nand.OpenFile(0, 0, file, FS::Mode::ReadWrite)->Release();
        auto write = [&](const char* text) {
            nand.SeekFile(fd, 0, FS::SeekMode::Set);
            nand.WriteBytesToFile(fd, (const u8*)text, 8);
        };
        for (int i = 0; i < 49; i++)
        {
            write(i % 2 ? "firstONE" : "firstTWO");
            Wait(nand, 100);
        }
        CHECK(ReadHostFile(host) == "AAAABBBB");
        write("firstEND");
        Wait(nand, 100);
        CHECK(ReadHostFile(host) == "firstEND");
        write("a rested");
        Wait(nand, 2999);
        CHECK(ReadHostFile(host) == "firstEND");
        Wait(nand, 1);
        CHECK(ReadHostFile(host) == "a rested");
        CHECK(!nand.Unfinished());
        CHECK(nand.Close(fd) == ResultCode::Success);
    }

    // a new file over a save that is still open (Dolphin asks this only of the old name): the new one
    // is the save, and what the old handle still writes goes nowhere
    {
        CHECK(Save(nand, file, "forgotten open"));
        const FS::Fd fd = nand.OpenFile(0, 0, file, FS::Mode::ReadWrite)->Release();
        nand.WriteBytesToFile(fd, (const u8*)"FORG", 4);
        CHECK(Save(nand, other, "the new one"));
        CHECK(nand.Rename(0, 0, other, file) == ResultCode::Success);
        CHECK(ReadHostFile(host) == "the new one" && Load(nand, file) == "the new one" && Load(nand, other) == "(none)");
        CHECK(nand.WriteBytesToFile(fd, (const u8*)"OTTEN", 5).has_value());
        Wait(nand, 6000);
        CHECK(nand.Close(fd) == ResultCode::Success);
        Wait(nand, 6000);
        CHECK(ReadHostFile(host) == "the new one" && Load(nand, file) == "the new one" && !nand.Unfinished());
    }

    // a save that is there but can't be read is not "not found": the game would make a new one over it
    {
        CHECK(Save(nand, file, "a whole save"));
        {
            const Unreadable held(host);
            if (held.Works())
            {
                CHECK(nand.OpenFile(0, 0, file, FS::Mode::Read).error() == ResultCode::AccessDenied);
                CHECK(nand.CreateFile(0, 0, file, 0, kRW) == ResultCode::AlreadyExists);
            }
            else printf("(not tested: a save that can't be read)\n");
        }
        CHECK(Load(nand, file) == "a whole save" && nand.Delete(0, 0, file) == ResultCode::Success);
    }

    // a full disk: the old file stays, the game goes on with the new contents, it is tried again, and
    // the player is told once, when the second try fails
    {
        Save(nand, file, "the old ");
        g_saveFileFailClose = [](const fs::path&) { return s_diskFull; };
        s_diskFull = true;
        s_notices.clear();
        CHECK(Save(nand, file, "the NEW "));
        CHECK(ReadHostFile(host) == "the old " && Load(nand, file) == "the NEW " && nand.GetMetadata(0, 0, file)->size == 8);
        CHECK(s_notices.empty());
        s_diskFull = false;
        Wait(nand, 999);
        CHECK(ReadHostFile(host) == "the old ");
        s_diskFull = true;
        Wait(nand, 1);       // (the second try, in vain; the next one after 2 s)
        CHECK(s_notices == std::vector<std::string>{"Save not written"});
        s_diskFull = false;
        Wait(nand, 1999);
        CHECK(ReadHostFile(host) == "the old " && !nand.Unfinished());
        CHECK(s_notices.size() == 1);
        Wait(nand, 1);
        CHECK(ReadHostFile(host) == "the NEW ");
        CHECK((s_notices == std::vector<std::string>{"Save not written", "Save written"}));
        g_saveFileFailClose = nullptr;
    }

    // a rename on a full disk: it takes no space
    {
        CHECK(Save(nand, file, "old one") && Save(nand, other, "new save"));
        g_saveFileFailClose = [](const fs::path&) { return s_diskFull; };
        g_saveFileFailRename = [](const fs::path&, const fs::path& to) { return s_held && to.filename() == "save.bin"; };
        s_diskFull = true;
        CHECK(nand.Rename(0, 0, other, file) == ResultCode::Success);
        CHECK(ReadHostFile(host) == "new save" && !fs::exists(hostOther) && Load(nand, other) == "(none)");
        // another program has the save, too: the game goes on, and the new contents stay on the PC under
        // their old name, whatever happens to that name, until they are in their place
        s_diskFull = false;
        CHECK(Save(nand, other, "newer"));
        s_diskFull = s_held = true;
        CHECK(nand.Rename(0, 0, other, file) == ResultCode::Success);
        CHECK(Load(nand, file) == "newer" && Load(nand, other) == "(none)" && nand.ReadDirectory(0, 0, kSaveFolder)->size() == 2);
        Wait(nand, 20'000);
        nand.WriteAll();
        CHECK(ReadHostFile(host) == "new save" && ReadHostFile(hostOther) == "newer");
        s_diskFull = false;   // (there is room for this one, but not on top of "newer")
        CHECK(Save(nand, other, "next"));
        CHECK(ReadHostFile(host) == "new save" && ReadHostFile(hostOther) == "newer" && Load(nand, other) == "next");
        CHECK(nand.Delete(0, 0, other) == ResultCode::Success);
        Wait(nand, 20'000);
        CHECK(ReadHostFile(hostOther) == "newer" && Load(nand, other) == "(none)");
        s_held = false;
        Wait(nand, 60'000);
        CHECK(ReadHostFile(host) == "newer");
        Wait(nand, 60'000);
        CHECK(!fs::exists(hostOther) && !nand.Unfinished());
        g_saveFileFailClose = nullptr;
        g_saveFileFailRename = nullptr;
    }

    // a save begun anew over an older one and never closed: the older one stays for half a minute, and
    // the end of the program is no reason to put half a save over it
    const auto begin = [&](FS::NandHostFileSystem& game) {
        CHECK(Save(game, file, "whole old save") && game.Delete(0, 0, file) == ResultCode::Success);
        CHECK(game.CreateFile(0, 0, file, 0, kRW) == ResultCode::Success);
    };
    const auto write = [&](FS::NandHostFileSystem& game, const char* text) {
        const FS::Fd fd = game.OpenFile(0, 0, file, FS::Mode::Write)->Release();
        game.WriteBytesToFile(fd, (const u8*)text, (u32)std::strlen(text));
        return fd;
    };
    {
        FS::NandHostFileSystem stopped(Utf8(root), MadeUpClock);
        begin(stopped);
        const FS::Fd fd = write(stopped, "half");
        stopped.BeginEnding();
        for (int i = 0; i < 400; i++) Wait(stopped, 100);
        CHECK(ReadHostFile(host) == "whole old save" && stopped.Unfinished());
        stopped.WriteAll();   // (the game itself ends, or crashes)
        CHECK(ReadHostFile(host) == "whole old save");
        CHECK(stopped.Close(fd) == ResultCode::Success);   // (it did come to its end)
        CHECK(ReadHostFile(host) == "half");
    }
    {
        FS::NandHostFileSystem stopped(Utf8(root), MadeUpClock);
        begin(stopped);       // (made, and nothing written yet)
        stopped.BeginEnding();
        for (int i = 0; i < 400; i++) Wait(stopped, 100);
        stopped.WriteAll();
        CHECK(ReadHostFile(host) == "whole old save" && stopped.Unfinished());
    }
    {
        begin(nand);
        const FS::Fd fd = write(nand, "half and more.");
        Wait(nand, 29'999);
        CHECK(ReadHostFile(host) == "whole old save");
        Wait(nand, 1);
        CHECK(ReadHostFile(host) == "half and more.");
        nand.WriteBytesToFile(fd, (const u8*)" And more", 9);
        Wait(nand, 3000);     // (one kept open like any other from now on)
        CHECK(ReadHostFile(host) == "half and more. And more");
        CHECK(nand.Close(fd) == ResultCode::Success);
    }
    // ... and longer, as long as it is shorter than the older one
    {
        CHECK(nand.Delete(0, 0, file) == ResultCode::Success);
        Wait(nand, 5000);
        begin(nand);
        Wait(nand, 100'000);
        CHECK(ReadHostFile(host) == "whole old save");
        const FS::Fd fd = write(nand, "one byte less");
        Wait(nand, 100'000);
        CHECK(ReadHostFile(host) == "whole old save");
        nand.WriteBytesToFile(fd, (const u8*)"!", 1);
        Wait(nand, 1);
        CHECK(ReadHostFile(host) == "one byte less!");
        CHECK(nand.Close(fd) == ResultCode::Success);
    }

    // deleted, and the program ends before the new one is there: the old one stays, and nothing waits
    for (const u64 before : { 0, 500, 1100, 4900 })
    {
        FS::NandHostFileSystem stopped(Utf8(root), MadeUpClock);
        CHECK(Save(stopped, file, "whole old save") && stopped.Delete(0, 0, file) == ResultCode::Success);
        Wait(stopped, before);
        stopped.BeginEnding();
        Wait(stopped, 300);
        CHECK(!stopped.Unfinished());
        for (int i = 0; i < 400; i++) Wait(stopped, 100);
        stopped.WriteAll();
        CHECK(ReadHostFile(host) == "whole old save");
    }
    {
        FS::NandHostFileSystem ended(Utf8(root), MadeUpClock);
        CHECK(ended.Delete(0, 0, file) == ResultCode::Success);
        ended.WriteAll();     // (but the game itself has ended: what it deleted is gone)
        CHECK(!fs::exists(host));
    }
    // deleted, and its successor can't be written: the old one stays until it can
    {
        CHECK(Save(nand, file, "the old one"));
        g_saveFileFailClose = [](const fs::path&) { return s_diskFull; };
        s_diskFull = true;
        CHECK(Save(nand, other, "the new one") && nand.Delete(0, 0, file) == ResultCode::Success);
        Wait(nand, 60'000);
        nand.WriteAll();
        CHECK(ReadHostFile(host) == "the old one");
        s_diskFull = false;
        nand.WriteAll();
        CHECK(!fs::exists(host) && ReadHostFile(hostOther) == "the new one");
        // in /tmp, too, a file that couldn't be written is gone when the game deletes it
        s_diskFull = true;
        CHECK(Save(nand, "/tmp/full", "x") && nand.Delete(0, 0, "/tmp/full") == ResultCode::Success);
        CHECK(Load(nand, "/tmp/full") == "(none)" && nand.CreateFile(0, 0, "/tmp/full", 0, kRW) == ResultCode::Success);
        s_diskFull = false;
        CHECK(nand.Delete(0, 0, "/tmp/full") == ResultCode::Success && nand.Delete(0, 0, other) == ResultCode::Success);
        nand.WriteAll();
        g_saveFileFailClose = nullptr;
        CHECK(Save(nand, file, "x"));
    }

    // a folder over another one: the program was ended while the old one was put aside. It has its name
    // again at the next start, or goes if the new one is there. A folder of the game's called .old stays
    {
        const fs::path hostSlot = nand.HostPath(slot), aside = hostSlot.string() + ".old-save-1";
        CHECK(nand.Delete(0, 0, slot) == ResultCode::Success);
        nand.WriteAll();
        fs::create_directories(aside);
        WriteHostFile(aside / "a", "aside");
        // (another program is in the way of its name: it stays for the next time)
        g_saveFileFailRename = [](const fs::path&, const fs::path& to) { return to.filename() == "slot"; };
        {
            FS::NandHostFileSystem next(Utf8(root), MadeUpClock);
            CHECK(!fs::exists(hostSlot) && ReadHostFile(aside / "a") == "aside");
        }
        g_saveFileFailRename = nullptr;
        {
            FS::NandHostFileSystem next(Utf8(root), MadeUpClock);
            CHECK(!fs::exists(aside) && Load(next, slot + "/a") == "aside");
        }
        fs::create_directories(aside);
        WriteHostFile(aside / "a", "older");
        {
            FS::NandHostFileSystem next(Utf8(root), MadeUpClock);
            CHECK(!fs::exists(aside) && Load(next, slot + "/a") == "aside");
            CHECK(next.CreateDirectory(0, 0, slot + ".old", 0, kRW) == ResultCode::Success && Save(next, slot + ".old/x", "the game's"));
            CHECK(next.CreateDirectory(0, 0, slot + "2", 0, kRW) == ResultCode::Success && Save(next, slot + "2/a", "new folder"));
            CHECK(next.Rename(0, 0, slot + "2", slot) == ResultCode::Success);
            CHECK(Load(next, slot + "/a") == "new folder" && Load(next, slot + ".old/x") == "the game's" && !fs::exists(aside));
            CHECK(next.Delete(0, 0, slot + ".old") == ResultCode::Success);
        }
    }

    // another program holds the save until the game has ended: the new one lies beside it, the game never
    // sees that file, and the next start puts it in its place, or reads it from there while it still can't
    {
        CHECK(Save(nand, file, "held old"));
        g_saveFileFailRename = [](const fs::path&, const fs::path& to) { return s_held && to.filename() == "save.bin"; };
        s_held = true;
        const auto kept = [&] {
            size_t n = 0;
            for (const auto& e : fs::directory_iterator(host.parent_path())) n += SaveFile_IsHelper(e.path());
            return n;
        };
        {
            FS::NandHostFileSystem one(Utf8(root), MadeUpClock);
            CHECK(Save(one, file, "held NEW"));
            CHECK(ReadHostFile(host) == "held old" && Load(one, file) == "held NEW" && kept() == 1);
            CHECK(*one.ReadDirectory(0, 0, kSaveFolder) == (std::vector<std::string>{ "slot", "save.bin" }));
        }
        {
            FS::NandHostFileSystem two(Utf8(root), MadeUpClock);
            CHECK(ReadHostFile(host) == "held old" && Load(two, file) == "held NEW");
        }
        s_held = false;
        s_notices.clear();
        {
            FS::NandHostFileSystem three(Utf8(root), MadeUpClock);
            CHECK(ReadHostFile(host) == "held NEW" && Load(three, file) == "held NEW" && kept() == 0);
            CHECK(s_notices == std::vector<std::string>{"Save recovered"});
            // deleted by the game: what was kept for it doesn't come back
            s_held = true;
            CHECK(Save(three, file, "held 3rd") && kept() == 1);
            CHECK(three.Delete(0, 0, file) == ResultCode::Success);
            s_held = false;
            Wait(three, 5000);
            CHECK(!fs::exists(host) && kept() == 0);
            // nor for one that never had its place
            s_held = true;
            CHECK(Save(three, file, "held 4th") && kept() == 1 && !fs::exists(host));
            CHECK(three.Delete(0, 0, file) == ResultCode::Success && kept() == 0);
            s_held = false;
        }
        FS::NandHostFileSystem four(Utf8(root), MadeUpClock);
        CHECK(Load(four, file) == "(none)");
        g_saveFileFailRename = nullptr;
    }

    // the program ends (BeginEnding): what is complete goes to the PC without the long waits
    {
        CHECK(Save(nand, file, "complete") && Save(nand, other, "kept open"));
        Wait(nand, 5000);
        const FS::Fd fd = nand.OpenFile(0, 0, other, FS::Mode::ReadWrite)->Release();
        nand.WriteBytesToFile(fd, (const u8*)"KEPT", 4);
        Wait(nand, 5000);                                       // (written once while open)
        CHECK(ReadHostFile(hostOther) == "KEPT open");
        nand.WriteBytesToFile(fd, (const u8*)" OPEN", 5);
        CHECK(nand.Delete(0, 0, file) == ResultCode::Success);
        nand.BeginEnding();
        CHECK(nand.Unfinished());
        Wait(nand, 299);
        CHECK(ReadHostFile(hostOther) == "KEPT open");
        Wait(nand, 1);
        CHECK(ReadHostFile(hostOther) == "KEPT OPEN" && ReadHostFile(host) == "complete" && !nand.Unfinished());
        CHECK(Save(nand, file, "written anew"));                // (it was in the middle of this)
        CHECK(ReadHostFile(host) == "written anew");
        // one that never rests is written once more all the same, and then holds nothing up
        for (int i = 0; i < 12; i++)
        {
            nand.SeekFile(fd, 0, FS::SeekMode::Set);
            nand.WriteBytesToFile(fd, (const u8*)"on", 2);
            Wait(nand, 100);
        }
        CHECK(ReadHostFile(hostOther) == "onPT OPEN");
        nand.Close(fd);
    }
    // the game itself ends: everything as it left it
    {
        FS::NandHostFileSystem last(Utf8(root), MadeUpClock);
        const FS::Fd fd = last.OpenFile(0, 0, file, FS::Mode::Write)->Release();
        last.WriteBytesToFile(fd, (const u8*)"WRITTEN", 7);
        CHECK(last.Delete(0, 0, other) == ResultCode::Success);
        last.WriteAll();
        CHECK(ReadHostFile(host) == "WRITTEN anew" && !fs::exists(hostOther));
    }
}

// ================================================================== stopped and killed
// A save's contents: its number, its length and bytes that follow from the number, so that a part of
// one, or a mix of two, is told from a whole one
static std::string SaveContents(uint32_t number)
{
    std::mt19937 random(number);
    const uint32_t size = 16 + random() % 200'000;
    std::string s = std::format("{:08x}{:08x}", number, size);
    while (s.size() < size) s += (char)random();
    return s;
}
// the number of a whole save, or -1
static int64_t WholeSave(const std::string& s)
{
    if (s.size() < 16) return -1;
    const uint32_t number = (uint32_t)std::strtoul(s.substr(0, 8).c_str(), nullptr, 16);
    return s == SaveContents(number) ? (int64_t)number : -1;
}

static constexpr int kWays = 5;
static constexpr int kStopped = 7;   // the exit code after a Stop

// the program ends as the real one does (platform.cpp Platform_Terminate): at once, nothing cleaned up
[[noreturn]] static void EndAtOnce(int code)
{
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(), (UINT)code);
    for (;;) Sleep(INFINITE);
#else
    _exit(code);
#endif
}

// The made-up game. args: the NAND, a folder for its notes, the first save's number, the way it saves,
// "always" (one save after the other), "once" or "hang" (stuck in the middle of its save), and how long
// a Stop may take (ms). It notes each save it begins and finishes, and is stopped by a file "stop".
static int SaverMain(char** args)
{
    const fs::path root = U8(args[0]), notes = U8(args[1]);
    uint32_t number = (uint32_t)std::atoi(args[2]);
    const int way = std::atoi(args[3]);
    const std::string mode = args[4];
    const int limitMs = std::atoi(args[5]);
    using Clock = std::chrono::steady_clock;
    static const Clock::time_point start = Clock::now();
    FS::NandHostFileSystem nand(Utf8(root),
                                [] { return (u64)std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count(); });
    std::thread([&] {
        std::error_code ec;
        while (!fs::exists(notes / "stop", ec)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        // (ios.cpp IOS_FinishNandSaves)
        nand.BeginEnding();
        const auto until = Clock::now() + std::chrono::milliseconds(limitMs);
        while (nand.Unfinished() && Clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        EndAtOnce(kStopped);
    }).detach();

    FILE* note = fopen((notes / "notes.txt").string().c_str(), "ab");
    auto say = [&](char what) {
        fprintf(note, "%c%u\n", what, number);
        fflush(note);
    };
    std::mt19937 random(std::random_device{}());
    auto step = [&] {   // the game does something else for a moment
        nand.Settle();
        if (random() % 2) std::this_thread::sleep_for(std::chrono::microseconds(random() % 2000));
    };
    auto write = [&](const std::string& path, const std::string& s) {
        auto f = nand.OpenFile(0, 0, path, FS::Mode::ReadWrite);
        if (!f) EndAtOnce(3);
        const FS::Fd fd = f->Release();
        for (size_t at = 0; at < s.size();)
        {
            const size_t n = std::min<size_t>(s.size() - at, 1 + random() % 60'000);
            nand.WriteBytesToFile(fd, (const u8*)s.data() + at, (u32)n);
            at += n;
            step();
            if (mode == "hang")
                for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
        }
        nand.Close(fd);
        step();
    };
    MakeSaveFolder(nand);
    const std::string file = kSaveFolder + "/save.bin", next = kSaveFolder + "/next.bin", slot = kSaveFolder + "/slot";
    // (files of an older save that is longer would keep their end: a game writes a fixed size)
    bool begun = false;
    auto begins = [&] {
        if (!std::exchange(begun, true)) say('b');
    };
    auto fresh = [&](const std::string& path) {
        if (nand.Delete(0, 0, path) == ResultCode::Success) begins();
        step();
        if (nand.CreateFile(0, 0, path, 0, kRW) != ResultCode::Success) EndAtOnce(4);
        begins();
        step();
    };
    for (;; number++)
    {
        const std::string s = SaveContents(number);
        begun = false;
        switch (way)
        {
        case 0:   // deleted, made anew, written
            fresh(file);
            write(file, s);
            break;
        case 1:   // written in /tmp and moved over the old one
            fresh("/tmp/save.bin");
            write("/tmp/save.bin", s);
            if (nand.Rename(0, 0, "/tmp/save.bin", file) != ResultCode::Success) EndAtOnce(5);
            break;
        case 2:   // written beside it, the old one deleted, the new one given its name
            fresh(next);
            write(next, s);
            nand.Delete(0, 0, file);
            step();
            if (nand.Rename(0, 0, next, file) != ResultCode::Success) EndAtOnce(5);
            break;
        case 3:   // two handles on it, written through both
        {
            fresh(file);
            auto f = nand.OpenFile(0, 0, file, FS::Mode::Read);
            if (!f) EndAtOnce(3);
            write(file, s);
            nand.Close(f->Release());
            break;
        }
        default:   // the whole folder deleted and made anew
            nand.Delete(0, 0, slot);
            nand.CreateDirectory(0, 0, slot, 0, kRW);
            begins();
            step();
            fresh(slot + "/a.bin");
            write(slot + "/a.bin", s);
            break;
        }
        say('e');
        while (mode == "once")
        {
            nand.Settle();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        step();
    }
}

struct Program
{
#ifdef _WIN32
    HANDLE process = nullptr;
#else
    pid_t pid = -1;
#endif
};

static std::string s_self;   // argv[0]

static Program Start(const std::vector<std::string>& args)
{
    Program p;
#ifdef _WIN32
    wchar_t self[MAX_PATH * 4];
    GetModuleFileNameW(nullptr, self, MAX_PATH * 4);
    std::wstring line = L"\"" + std::wstring(self) + L"\"";
    for (const std::string& a : args) line += L" \"" + U8(a.c_str()).wstring() + L"\"";
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(self, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
    {
        CloseHandle(pi.hThread);
        p.process = pi.hProcess;
    }
#else
    std::vector<char*> argv{ s_self.data() };
    std::vector<std::string> copy = args;
    for (std::string& a : copy) argv.push_back(a.data());
    argv.push_back(nullptr);
    const fs::path self = Platform_SelfPath();
    fflush(nullptr);
    p.pid = fork();
    if (p.pid == 0)
    {
        freopen("/dev/null", "w", stdout);
        execv(self.c_str(), argv.data());
        _exit(127);
    }
#endif
    return p;
}

// ends it at once (kill), or waits for its own end; its exit code (-1: killed)
static int End(Program& p, bool kill)
{
#ifdef _WIN32
    if (!p.process) return -2;
    if (kill) TerminateProcess(p.process, 9);
    WaitForSingleObject(p.process, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(p.process, &code);
    CloseHandle(p.process);
    return kill ? -1 : (int)code;
#else
    if (p.pid < 0) return -2;
    if (kill) ::kill(p.pid, SIGKILL);
    int status = 0;
    waitpid(p.pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}

static void StopAndKillTests(const fs::path& base)
{
    std::mt19937 random(std::random_device{}());
    const fs::path root = base / "nand";
    fs::create_directories(root);
    const fs::path data = root / "title" / "00010000" / "52534245" / "data";
    uint32_t number = 1;
    int64_t onDisk[2] = { -1, -1 };   // save.bin, slot/a.bin: the last save seen there
    auto round = [&](const char* what, const char* mode, int way, bool kill, int limitMs) {
        const fs::path notes = base / "notes";
        std::error_code ec;
        fs::remove_all(notes, ec);
        fs::create_directories(notes);
        Program p = Start({ "--saver", Utf8(root), Utf8(notes), std::to_string(number), std::to_string(way), mode, std::to_string(limitMs) });
        // (it has begun: then a random moment)
        while (ReadHostFile(notes / "notes.txt").empty()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        std::this_thread::sleep_for(std::chrono::microseconds(random() % 40'000));
        if (!kill) WriteHostFile(notes / "stop", "");
        const int code = End(p, kill);
        int64_t begun = 0, ended = 0;
        std::istringstream lines(ReadHostFile(notes / "notes.txt"));
        for (std::string l; std::getline(lines, l);) (l[0] == 'b' ? begun : ended) = std::atoll(l.c_str() + 1);
        const int which = way == 4;
        const fs::path file = which ? data / "slot" / "a.bin" : data / "save.bin";
        const bool there = fs::exists(file);
        const int64_t now = there ? WholeSave(ReadHostFile(file)) : -1;
        // whole; not older than the last finished save, nor than what was there before
        bool ok = there || (onDisk[which] < 0 && !ended);
        if (there) ok = now >= 0 && now >= ended && now >= onDisk[which] && now <= begun;
        if (std::string(mode) == "once" && !kill) ok = ok && now == begun;   // (Stop let the save end)
        if (!kill) ok = ok && code == kStopped;
        if (!ok)
            printf("%s, way %d: exit %d, begun %lld, ended %lld, before %lld, on the PC %s %lld\n", what, way, code, (long long)begun,
                   (long long)ended, (long long)onDisk[which], there ? "save" : "nothing", (long long)now);
        CHECK(ok);
        if (now >= 0) onDisk[which] = now;
        number = (uint32_t)begun + 1;
    };
    for (int i = 0; i < 24; i++) round("stopped in a save", "once", i % kWays, false, 60'000);
    for (int i = 0; i < 24; i++) round("stopped, always saving", "always", i % kWays, false, 400);
    for (int i = 0; i < 24; i++) round("killed", "always", i % kWays, true, 0);
    round("stopped while it hangs", "hang", 0, false, 400);
    // and what a killed one leaves doesn't stand in the way of the next
    for (int i = 0; i < kWays; i++) round("after a kill", "once", i, false, 60'000);
}
