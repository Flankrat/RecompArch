// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_nand_test: checks the Wii NAND as a folder on the PC (runtime/ios/nand_host.cpp,
// behind Dolphin's /dev/fs proxy, runtime/ios/fs_proxy.cpp) and what the NAND holds at boot
// (runtime/ios/nand_init.cpp), in a temporary NAND folder of its own:
//  * paths: the NAND path below the NAND root, as UTF-8, no escaping; invalid paths refused;
//  * files: open, read and write modes, reads at the end, growing writes, seeks, file stats,
//    write-back on close only after a change (through <name>.tmp), handles that share the file, a
//    failed write-back (the rename, or the .tmp itself) leaving the old file;
//  * saves that survive a Stop or a kill at any moment (saves.inc);
//  * create, delete, rename, directory listing (files are "invalid", descending byte order), metadata,
//    directory and NAND stats; the top-level folders can't be deleted or renamed;
//  * the save backup hook before changes to a title's save folder;
//  * /dev/fs through the proxy: MakeNandFile's results (paths of 64 bytes or more refused, at
//    most 16 files open), GetStats, listings (never past the game's buffer), its reply times;
//  * the boot contents: folders, SYSCONF with RecompArch's values, setting.txt only when absent,
//    WiiConnect24's files only where missing, /tmp cleared when FS starts;
//  * /dev/di at boot: the disc's data partition open before the game's first read, as Dolphin's
//    emulated Wii boot leaves it, and closed again by DVDLowReset or an IOS reload;
//  * the disc (runtime/ios/disc.cpp): the file texts reported to the TAS runtime for the system
//    files, a disc file (none for the FST), a mod's file (native separators) and a mod file that fell back;
//    a disc file missing from the host folder reads as zeros and is not reported;
//  * a NAND folder made by an earlier version (plain names with "__" and "*", nested save folders,
//    no metadata file) opens, lists, reads and is rewritten in place with nothing new beside it;
//  * the disc layer's answers case by case (DiscLayerTests, recorded in disc_golden.inc): the data
//    partition offset for images with two data partitions, none, a count the file cannot hold or a
//    table past the end, raw reads in range / at the end / past it, the header, FST and data folder
//    accessors, an image named by a non-ASCII UTF-8 path, no image or a missing one, a failed open
//    that is retried, and by-path reads with a mod overlay and different letter case;
//  * the disc layer on discs made for the rest (DiscInitialStateTests, DiscFixtureTests): its state before
//    the first Disc_Open, a capital Z in a mod-replaced file's name found by any letter case, a file of no
//    bytes, a Shift JIS name from the FST, a non-ASCII data folder, an image whose path text is a disc
//    file's text plus a letter, a file replaced on the host while the game holds it open (the share mode on
//    Windows), the open-file cache (at most 64 open files; a file read repeatedly opened once).
// Usage: recomparch_nand_test (no arguments). Prints each failed check; exits non-zero if any failed.
#include "ios/device.h"
#include "ios/disc.h"
#include "ios/fs_proxy.h"
#include "ios/nand_host.h"
#include "ios/settings_handler.h"
#include "ios/sysconf.h"

#include "config.h"
#include "dolphin_flags.h"
#include "gx/video.h"
#include "mods/mods.h"
#include "notices.h"
#include "platform/save_file.h"
#include "platform/self_path.h"
#include "region.h"
#include "../test_harness/test_harness.h"

#include <algorithm>
#include <cstdio>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

namespace fs = std::filesystem;
using namespace IOS::HLE;
using FS::ResultCode;

// ---- what the linked runtime files need from the rest of the program (the log hook, CHECK and
// the host-file helpers come from tools/test_harness/test_harness.h)
static std::vector<fs::path> s_backups;   // SaveBackup_Before calls
void SaveBackup_Before(const fs::path& dir) { s_backups.push_back(dir); }
static std::vector<std::string> s_notices;   // Notice_Post titles
void Notice_Post(NoticeKind, const std::string& title, const std::string&) { s_notices.push_back(title); }
uint8_t* g_base = nullptr;
Config g_config;
VideoConfig g_videoConfig;
static GameRelease s_release{};
const GameRelease& Region_Current() { return s_release; }
bool Region_Selected() { return true; }
std::string Region_TitleDataDir() { return "/title/00010000/52534245/data"; }
void Sched_AddPollHook(void (*)()) {}
static std::vector<uint32_t> s_replies;
void IOS_SendDelayedReply(uint32_t addr, int32_t, uint64_t) { s_replies.push_back(addr); }
static std::string s_root;
const std::string& IOS_NandRoot() { return s_root; }
uint64_t Timebase_Now() { return 0; }
// /dev/di's disc and read backend (runtime/ios/disc.cpp, di_backend.cpp): the commands it hands on
struct DiQueued
{
    bool partitionRead;   // a decrypting read (else an answer)
    uint64_t offset;
    int32_t value;
};
static std::vector<DiQueued> s_diQueue;
void DIBackend_QueuePartitionRead(uint32_t, uint64_t offset, uint32_t, uint32_t, int32_t value)
{
    s_diQueue.push_back({true, offset, value});
}
void DIBackend_QueueRawRead(uint32_t, uint64_t, uint32_t, uint32_t, int32_t) {}
void DIBackend_QueueReply(uint32_t, int32_t value, uint64_t, uint32_t, uint32_t) { s_diQueue.push_back({false, 0, value}); }
// the disc itself is the real runtime/ios/disc.cpp; what it needs from the TAS runtime and the
// mod loader: the file texts it reports, and a made-up overlay (disc path -> mod file)
static std::vector<std::string> s_tasFiles;
void Tas_OnFileRead(const std::string& path) { s_tasFiles.push_back(path); }
static std::map<std::string, ModOverride> s_overlay;
std::map<std::string, ModOverride> Mods_BuildOverlay(const std::vector<ModInfo>&, const std::vector<std::string>&,
                                                     const fs::path&)
{
    return s_overlay;
}

static std::string Utf8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// a name given as UTF-8 (never through the system's code page)
static fs::path U8(const char* s)
{
    return fs::path(std::u8string((const char8_t*)s));
}


// every path below a folder (relative, generic form)
static std::set<std::string> Tree(const fs::path& root)
{
    std::set<std::string> out;
    for (auto& e : fs::recursive_directory_iterator(root))
    {
        const std::u8string u = fs::relative(e.path(), root).generic_u8string();
        out.insert(std::string(u.begin(), u.end()));
    }
    return out;
}

static const FS::Modes kRW{FS::Mode::ReadWrite, FS::Mode::ReadWrite, FS::Mode::ReadWrite};

#include "saves.inc"

// ---- the host layer through Dolphin's FileSystem interface
static void HostLayerTests(const fs::path& root)
{
    FS::NandHostFileSystem nand(Utf8(root));

    // 3.2 paths
    for (const char* bad : {"", "relative", "/a//b", "/a/", "/a/./b", "/a/../b", "/..", "/a\\b", "/C:/x", "/a\x01", "/\xff\xfe",
                            "/\xc0\xaf"})
    {
        CHECK(nand.CreateFile(0, 0, bad, 0, kRW) == ResultCode::Invalid);
        CHECK(!nand.OpenFile(0, 0, bad, FS::Mode::Read) && nand.OpenFile(0, 0, bad, FS::Mode::Read).error() == ResultCode::Invalid);
    }
    CHECK(nand.ReadDirectory(0, 0, "/").has_value());
    CHECK(nand.CreateFile(0, 0, "/", 0, kRW) == ResultCode::Invalid);
    CHECK(FS::NandHostFileSystem::IsValidNandPath("/title/caf\xc3\xa9", false));   // UTF-8 names are fine

    // 3.7 create
    CHECK(nand.CreateDirectory(0, 0, "/title", 0, kRW) == ResultCode::Success);
    CHECK(nand.CreateDirectory(0, 0, "/title", 0, kRW) == ResultCode::AlreadyExists);
    CHECK(nand.CreateFile(0, 0, "/nope/file", 0, kRW) == ResultCode::NotFound);   // parent missing
    CHECK(nand.CreateDirectory(0, 0, "/shared2", 0, kRW) == ResultCode::Success);
    CHECK(nand.CreateFile(0, 0, "/shared2/f.bin", 0, kRW) == ResultCode::Success);
    CHECK(nand.CreateFile(0, 0, "/shared2/f.bin", 0, kRW) == ResultCode::AlreadyExists);
    CHECK(nand.CreateFile(0, 0, "/shared2/f.bin/x", 0, kRW) == ResultCode::NotFound);   // parent is a file
    nand.WriteAll();
    CHECK(fs::is_regular_file(root / "shared2" / "f.bin") && fs::file_size(root / "shared2" / "f.bin") == 0);
    CHECK(LogContains("new file /shared2/f.bin"));
    // 3.1 the same path on the PC, and nothing else (no metadata file)
    CHECK(Tree(root) == (std::set<std::string>{"title", "shared2", "shared2/f.bin"}));

    // 3.5 files
    CHECK(nand.OpenFile(0, 0, "/shared2/none", FS::Mode::Read).error() == ResultCode::NotFound);
    CHECK(nand.OpenFile(0, 0, "/shared2", FS::Mode::Read).error() == ResultCode::NotFound);   // a folder
    {
        auto w = nand.OpenFile(0, 0, "/shared2/f.bin", FS::Mode::Write);
        CHECK(w.has_value());
        u8 buf[8] = {};
        const FS::Fd fd = w->Release();
        CHECK(nand.ReadBytesFromFile(fd, buf, 4).error() == ResultCode::AccessDenied);   // write-only
        CHECK(nand.Close(fd) == ResultCode::Success);
    }
    {
        auto r = nand.OpenFile(0, 0, "/shared2/f.bin", FS::Mode::Read);
        const FS::Fd fd = r->Release();
        CHECK(nand.WriteBytesToFile(fd, (const u8*)"x", 1).error() == ResultCode::AccessDenied);   // read-only
        CHECK(nand.Close(fd) == ResultCode::Success);
    }
    {
        auto f = nand.OpenFile(0, 0, "/shared2/f.bin", FS::Mode::ReadWrite);
        const FS::Fd fd = f->Release();
        CHECK(*nand.WriteBytesToFile(fd, (const u8*)"hello", 5) == 5u);   // grows the file
        CHECK(nand.GetFileStatus(fd)->size == 5 && nand.GetFileStatus(fd)->offset == 5);
        CHECK(*nand.SeekFile(fd, 1, FS::SeekMode::Set) == 1u);
        CHECK(*nand.SeekFile(fd, 2, FS::SeekMode::Current) == 3u);
        CHECK(*nand.SeekFile(fd, (u32)-1, FS::SeekMode::End) == 4u);
        CHECK(nand.SeekFile(fd, 6, FS::SeekMode::Set).error() == ResultCode::Invalid);           // past the end
        CHECK(nand.SeekFile(fd, (u32)-5, FS::SeekMode::Current).error() == ResultCode::Invalid); // below 0
        CHECK(nand.GetFileStatus(fd)->offset == 4);   // (a refused seek moves nothing)
        CHECK(*nand.SeekFile(fd, 3, FS::SeekMode::Set) == 3u);
        CHECK(*nand.WriteBytesToFile(fd, (const u8*)"LOWORLD", 7) == 7u);   // over the end
        CHECK(*nand.SeekFile(fd, 0, FS::SeekMode::Set) == 0u);
        u8 buf[32] = {};
        CHECK(*nand.ReadBytesFromFile(fd, buf, 32) == 10u);   // stops at the end
        CHECK(std::string((char*)buf, 10) == "helLOWORLD");
        CHECK(*nand.ReadBytesFromFile(fd, buf, 32) == 0u);
        CHECK(ReadHostFile(root / "shared2" / "f.bin").empty());   // not written until closed
        CHECK(nand.Close(fd) == ResultCode::Success);
        CHECK(ReadHostFile(root / "shared2" / "f.bin") == "helLOWORLD");
        CHECK(!fs::exists(root / "shared2" / "f.bin.tmp"));
        CHECK(nand.Close(fd) == ResultCode::Invalid);
    }
    {
        // handles share the file, as in Dolphin; one that changed nothing writes nothing back
        auto a = nand.OpenFile(0, 0, "/shared2/f.bin", FS::Mode::ReadWrite);
        auto b = nand.OpenFile(0, 0, "/shared2/f.bin", FS::Mode::Read);
        const FS::Fd fa = a->Release(), fb = b->Release();
        CHECK(*nand.WriteBytesToFile(fa, (const u8*)"J", 1) == 1u);
        u8 c = 0;
        CHECK(*nand.ReadBytesFromFile(fb, &c, 1) == 1u && c == 'J');
        const auto before = fs::last_write_time(root / "shared2" / "f.bin");
        CHECK(nand.Close(fb) == ResultCode::Success);
        CHECK(fs::last_write_time(root / "shared2" / "f.bin") == before);
        CHECK(nand.Close(fa) == ResultCode::Success);
        CHECK(ReadHostFile(root / "shared2" / "f.bin") == "JelLOWORLD");
    }
    {
        // a write-back that can't replace the file: logged, no .tmp left, nothing else lost
        CHECK(nand.CreateFile(0, 0, "/shared2/g.bin", 0, kRW) == ResultCode::Success);
        auto f = nand.OpenFile(0, 0, "/shared2/g.bin", FS::Mode::ReadWrite);
        const FS::Fd fd = f->Release();
        CHECK(*nand.WriteBytesToFile(fd, (const u8*)"data", 4) == 4u);
        nand.WriteAll();
        CHECK(*nand.WriteBytesToFile(fd, (const u8*)"more", 4) == 4u);
        fs::remove(root / "shared2" / "g.bin");
        fs::create_directories(root / "shared2" / "g.bin" / "inside");   // (rename over a full folder fails)
        LogClear();
        CHECK(nand.Close(fd) == ResultCode::Success);
        CHECK(LogContains("could not write /shared2/g.bin (a folder has its name)"));
        CHECK(fs::is_directory(root / "shared2" / "g.bin" / "inside"));
        for (const auto& e : fs::directory_iterator(root / "shared2")) CHECK(!SaveFile_IsHelper(e.path()));
        fs::remove_all(root / "shared2" / "g.bin");
        nand.WriteAll();   // (kept meanwhile, and written once it can be)
        CHECK(ReadHostFile(root / "shared2" / "g.bin") == "datamore");
        CHECK(nand.Delete(0, 0, "/shared2/g.bin") == ResultCode::Success);
    }
    {
        // a write-back whose end can't be written (a full disk): logged, and the real file keeps its
        // old bytes untouched
        WriteHostFile(root / "shared2" / "h.bin", "before");
        auto f = nand.OpenFile(0, 0, "/shared2/h.bin", FS::Mode::ReadWrite);
        CHECK(f.has_value());
        const FS::Fd fd = f->Release();
        CHECK(*nand.WriteBytesToFile(fd, (const u8*)"AFTER!!!", 8) == 8u);
        g_saveFileFailClose = [](const fs::path&) { return true; };
        LogClear();
        CHECK(nand.Close(fd) == ResultCode::Success);
        CHECK(LogContains("could not write /shared2/h.bin"));
        CHECK(ReadHostFile(root / "shared2" / "h.bin") == "before");
        g_saveFileFailClose = nullptr;
        CHECK(nand.Delete(0, 0, "/shared2/h.bin") == ResultCode::Success);
        nand.WriteAll();
    }

    // 3.4 metadata
    {
        auto m = nand.GetMetadata(0, 0, "/shared2/f.bin");
        CHECK(m && m->uid == 0x1000 && m->gid == 0x3031 && m->attribute == 0 && m->is_file && m->size == 10);
        CHECK(m && m->modes == kRW);
        auto d = nand.GetMetadata(0, 0, "/shared2");
        CHECK(d && !d->is_file && d->uid == 0x1000 && d->gid == 0x3031);
        CHECK(nand.GetMetadata(0, 0, "/shared2/none").error() == ResultCode::NotFound);
        CHECK(nand.SetMetadata(0, "/shared2/f.bin", 5, 6, 7, {FS::Mode::Read, FS::Mode::None, FS::Mode::None}) ==
              ResultCode::Success);
        m = nand.GetMetadata(0, 0, "/shared2/f.bin");
        CHECK(m && m->uid == 0x1000 && m->modes == kRW);   // (nothing stored)
    }

    // 3.9 listings: Dolphin's order for entries without metadata, descending bytes (bytes 0x80 and
    // up first, then lower case, then "_", then upper case), not by letter. No two names differ
    // only in case: NTFS and APFS would keep just one of them.
    for (const char* n : {"c", "B", "a", "_x", "Z", "\xc3\xa9"}) WriteHostFile(root / "shared2" / "list" / U8(n), "");
    {
        auto l = nand.ReadDirectory(0, 0, "/shared2/list");
        CHECK(l && *l == (std::vector<std::string>{"\xc3\xa9", "c", "a", "_x", "Z", "B"}));
        CHECK(nand.ReadDirectory(0, 0, "/shared2/f.bin").error() == ResultCode::Invalid);   // a file
        CHECK(nand.ReadDirectory(0, 0, "/shared2/none").error() == ResultCode::NotFound);
    }

    // 3.3 / 3.8 delete and rename
    // (the game's requests: the PPC's uid; IOS itself is uid 0)
    constexpr FS::Uid kGame = 0x1000;
    CHECK(nand.Delete(kGame, 0, "/") == ResultCode::Invalid);
    CHECK(nand.Delete(0, 0, "/") == ResultCode::Invalid);
    CHECK(nand.Delete(kGame, 0, "/shared2") == ResultCode::Invalid);
    CHECK(nand.Rename(kGame, 0, "/shared2", "/other") == ResultCode::Invalid);
    CHECK(nand.Rename(kGame, 0, "/shared2/f.bin", "/f.bin") == ResultCode::Invalid);
    CHECK(fs::exists(root / "shared2" / "f.bin"));
    CHECK(nand.Delete(0, 0, "/shared2/none") == ResultCode::NotFound);
    CHECK(nand.Rename(0, 0, "/shared2/none", "/shared2/x") == ResultCode::NotFound);
    CHECK(nand.Delete(0, 0, "/shared2/list") == ResultCode::Success);
    nand.WriteAll();
    CHECK(!fs::exists(root / "shared2" / "list"));
    WriteHostFile(root / "shared2" / "dst.bin", "old");
    CHECK(nand.Rename(0, 0, "/shared2/f.bin", "/shared2/dst.bin") == ResultCode::Success);   // replaces it
    nand.WriteAll();   // (the old name goes after a while)
    CHECK(ReadHostFile(root / "shared2" / "dst.bin") == "JelLOWORLD" && !fs::exists(root / "shared2" / "f.bin"));
    CHECK(nand.Rename(0, 0, "/shared2/dst.bin", "/shared2/dst.bin") == ResultCode::Success);
    CHECK(fs::exists(root / "shared2" / "dst.bin"));
    // a rename that changes only the letter case keeps the file and its data, also on a host
    // that ignores case (there the new name already "exists": it is the file itself); the
    // listing shows the new spelling. Then back to the old name for the checks below.
    CHECK(nand.Rename(0, 0, "/shared2/dst.bin", "/shared2/Dst.BIN") == ResultCode::Success);
    CHECK(ReadHostFile(root / "shared2" / "Dst.BIN") == "JelLOWORLD");
    {
        auto l = nand.ReadDirectory(0, 0, "/shared2");
        CHECK(l && std::count(l->begin(), l->end(), "Dst.BIN") == 1 && std::count(l->begin(), l->end(), "dst.bin") == 0);
    }
    CHECK(nand.Rename(0, 0, "/shared2/Dst.BIN", "/shared2/dst.bin") == ResultCode::Success);
    CHECK(ReadHostFile(root / "shared2" / "dst.bin") == "JelLOWORLD");

    // 3.6 the save backup hook
    {
        const std::string data = "/title/00010000/52534245/data";
        CHECK(nand.CreateDirectory(0, 0, "/title/00010000", 0, kRW) == ResultCode::Success);
        CHECK(nand.CreateDirectory(0, 0, "/title/00010000/52534245", 0, kRW) == ResultCode::Success);
        s_backups.clear();
        CHECK(nand.CreateDirectory(0, 0, data, 0, kRW) == ResultCode::Success);
        CHECK(s_backups.size() == 1 && s_backups[0] == root / "title" / "00010000" / "52534245" / "data");
        s_backups.clear();
        CHECK(nand.CreateFile(0, 0, data + "/save.bin", 0, kRW) == ResultCode::Success);
        CHECK(s_backups.size() == 1);
        s_backups.clear();
        {
            auto f = nand.OpenFile(0, 0, data + "/save.bin", FS::Mode::ReadWrite);
            const FS::Fd fd = f->Release();
            CHECK(s_backups.empty());   // (opening changes nothing)
            CHECK(*nand.WriteBytesToFile(fd, (const u8*)"S", 1) == 1u);
            CHECK(nand.Close(fd) == ResultCode::Success);
        }
        CHECK(s_backups.size() == 1);
        // a file written in /tmp and renamed into the save folder: the new name counts
        CHECK(nand.CreateDirectory(0, 0, "/tmp", 0, kRW) == ResultCode::Success);
        CHECK(nand.CreateFile(0, 0, "/tmp/new.bin", 0, kRW) == ResultCode::Success);
        s_backups.clear();
        CHECK(nand.Rename(0, 0, "/tmp/new.bin", data + "/new.bin") == ResultCode::Success);
        CHECK(!s_backups.empty() && s_backups[0] == root / "title" / "00010000" / "52534245" / "data");
        s_backups.clear();
        CHECK(nand.Delete(0, 0, data + "/new.bin") == ResultCode::Success);
        CHECK(s_backups.size() == 1);
        s_backups.clear();
        CHECK(nand.CreateFile(0, 0, "/tmp/other.bin", 0, kRW) == ResultCode::Success);
        CHECK(nand.CreateFile(0, 0, "/title/00010000/52534245/notdata", 0, kRW) == ResultCode::Success);
        CHECK(s_backups.empty());   // (not a save folder)
    }

    // 3.10 directory stats: 16 KiB clusters, the folder and everything below it
    {
        WriteHostFile(root / "stats" / "a.bin", std::string(1, 'a'));          // 1 cluster
        WriteHostFile(root / "stats" / "b.bin", std::string(0x4000, 'b'));     // 1 cluster
        WriteHostFile(root / "stats" / "sub" / "c.bin", std::string(0x4001, 'c'));   // 2 clusters
        WriteHostFile(root / "stats" / "sub" / "empty.bin", "");               // 0 clusters
        fs::create_directories(root / "stats" / "sub" / "deeper");
        auto s = nand.GetDirectoryStats("/stats");
        CHECK(s && s->used_clusters == 4 && s->used_inodes == 7);
        auto missing = nand.GetDirectoryStats("/title/00000001/00000002/content");
        CHECK(missing && missing->used_clusters == 0 && missing->used_inodes == 0);
        CHECK(nand.GetDirectoryStats("/stats/a.bin").error() == ResultCode::Invalid);
        fs::remove_all(root / "stats");
    }

    // 3.11 NAND stats
    {
        auto s = nand.GetNandStats();
        CHECK(s && s->cluster_size == 0x4000 && s->free_clusters == 0x5DEC && s->used_clusters == 0x1DD4 &&
              s->bad_clusters == 0x10 && s->reserved_clusters == 0x10 && s->free_inodes == 0x146B &&
              s->used_inodes == 0x394);
    }

    // formatting is refused
    CHECK(nand.Format(0) == ResultCode::AccessDenied && fs::exists(root / "shared2" / "dst.bin"));

#ifndef _WIN32
    // names Windows can't have but Linux and Android can: kept as they are
    CHECK(nand.CreateFile(0, 0, "/shared2/a*b?c", 0, kRW) == ResultCode::Success);
    nand.WriteAll();
    CHECK(fs::exists(root / "shared2" / "a*b?c"));
#endif
}

// ---- a NAND folder made by an earlier version
static void OldNandTests(const fs::path& root)
{
    const fs::path save = root / "title" / "00010000" / "52534245" / "data";
    WriteHostFile(save / "a__b.dat", "under");
#ifndef _WIN32
    WriteHostFile(save / "st*r.dat", "star");
#endif
    WriteHostFile(save / "slot" / "1" / "deep.bin", "deep");
    WriteHostFile(root / "shared2" / "sys" / "SYSCONF", std::string(0x4000, '\0'));
    const std::set<std::string> before = Tree(root);

    FS::NandHostFileSystem nand(Utf8(root));
    const std::string data = "/title/00010000/52534245/data";
    auto l = nand.ReadDirectory(0, 0, data);
#ifndef _WIN32
    CHECK(l && *l == (std::vector<std::string>{"st*r.dat", "slot", "a__b.dat"}));
#else
    CHECK(l && *l == (std::vector<std::string>{"slot", "a__b.dat"}));
#endif
    for (const char* name : {"/a__b.dat", "/slot/1/deep.bin"
#ifndef _WIN32
                             , "/st*r.dat"
#endif
         })
    {
        auto f = nand.OpenFile(0, 0, data + name, FS::Mode::ReadWrite);
        CHECK(f.has_value());
        if (!f) continue;
        const FS::Fd fd = f->Release();
        u8 buf[16] = {};
        const u32 n = *nand.ReadBytesFromFile(fd, buf, 16);
        CHECK(n == nand.GetFileStatus(fd)->size && n > 0);
        CHECK(*nand.SeekFile(fd, 0, FS::SeekMode::Set) == 0u);
        CHECK(*nand.WriteBytesToFile(fd, (const u8*)"NEW", 3) == 3u);   // rewritten in place
        CHECK(nand.Close(fd) == ResultCode::Success);
    }
    CHECK(ReadHostFile(save / "a__b.dat") == "NEWer");
    CHECK(ReadHostFile(save / "slot" / "1" / "deep.bin") == "NEWp");
#ifndef _WIN32
    CHECK(ReadHostFile(save / "st*r.dat") == "NEWr");
#endif
    CHECK(Tree(root) == before);   // nothing new beside them
}

// ---- /dev/fs through Dolphin's proxy, with guest memory
static void ProxyTests(const fs::path& root)
{
    EmulationKernel::Get().SetFS(std::make_shared<FS::NandHostFileSystem>(Utf8(root)));
    fs::create_directories(root / "shared2" / "sys");
    WriteHostFile(root / "shared2" / "sys" / "x.bin", "0123456789");
    WriteHostFile(root / "tmp" / "leftover.bin", "x");

    // 3.12 MakeNandFile (the proxy's FS starts here: /tmp is cleared)
    int32_t err = 0;
    CHECK(!MakeNandFile("/shared2//x.bin", 1, &err) && err == -101);
    CHECK(!MakeNandFile("/shared2/sys/none", 1, &err) && err == -106);
    CHECK(fs::is_directory(root / "tmp") && fs::is_empty(root / "tmp"));
    auto file = MakeNandFile("/shared2/sys/x.bin", 1, &err);
    CHECK(file && err == 0);
    if (file)
    {
        // a read: into guest memory, with Dolphin's timing (overhead + a cluster read + the copy)
        const IOSReply r = file->Read(0x1000, 4);
        CHECK(!r.pending && r.value == 4 && std::memcmp(PhysPtr(0x1000), "0123", 4) == 0);
        CHECK(r.delayTicks >= 2700 + 165000);   // (IOS version 0 in this memory: an old IOS's figures)
        const IOSReply s = file->Seek(-2, 2);
        CHECK(s.value == 8);
        CHECK(file->Write(0x1000, 1).value == -102);   // opened read-only
        CHECK(file->Close().value == 0);
    }

    // a path of 64 bytes or more (with its NUL it doesn't fit IOS's 64-byte path) is refused with
    // FS invalid, even to a file that exists; 63 bytes is fine
    {
        const std::string dir = "/shared2/long/";   // (14 bytes)
        const std::string name63(63 - 14, 'a'), name64(64 - 14, 'b');
        WriteHostFile(root / "shared2" / "long" / name63, "63");
        WriteHostFile(root / "shared2" / "long" / name64, "64");
        WriteHostFile(root / "shared2" / "long" / (name64 + "c"), "65");
        CHECK((dir + name63).size() == 63 && (dir + name64).size() == 64);
        auto ok = MakeNandFile(dir + name63, 1, &err);
        CHECK(ok && err == 0);
        if (ok) CHECK(ok->Close().value == 0);
        CHECK(!MakeNandFile(dir + name64, 1, &err) && err == -101);
        CHECK(!MakeNandFile(dir + name64 + "c", 1, &err) && err == -101);
    }

    // 16 files open through /dev/fs: the 17th open is refused (FS_EFDEXHAUSTED, -109); a close
    // frees one
    {
        std::vector<std::shared_ptr<IOSDevice>> open;
        for (int i = 0; i < 16; i++)
        {
            auto f = MakeNandFile("/shared2/sys/x.bin", 1, &err);
            CHECK(f && err == 0);
            if (f) open.push_back(f);
        }
        CHECK(!MakeNandFile("/shared2/sys/x.bin", 1, &err) && err == -109);
        CHECK(open.size() == 16 && open[3]->Close().value == 0);
        auto again = MakeNandFile("/shared2/sys/x.bin", 1, &err);
        CHECK(again && err == 0);
        if (again) open[3] = again;
        for (auto& f : open) CHECK(f->Close().value == 0);
    }

    // GetStats (ioctl 2): the output buffer cleared first, then the stats
    auto dev = MakeFSDevice();
    CHECK(dev->Open("/dev/fs", 0).value >= 0);
    const uint32_t req = 0x2000, out = 0x3000;
    std::memset(PhysPtr(out), 0xAA, 0x40);
    Write32(0x80000000 | req, 6);
    Write32(0x80000000 | (req + 0x0C), 2);
    Write32(0x80000000 | (req + 0x10), 0);
    Write32(0x80000000 | (req + 0x14), 0);
    Write32(0x80000000 | (req + 0x18), out);
    Write32(0x80000000 | (req + 0x1C), 0x40);
    IOSRequest r;
    r.addr = req;
    CHECK(dev->Ioctl(r).value == 0);
    CHECK(Read32(0x80000000 | out) == 0x4000 && Read32(0x80000000 | (out + 4)) == 0x5DEC);
    CHECK(Read32(0x80000000 | (out + 0x1C)) == 0 && Read32(0x80000000 | (out + 0x3C)) == 0);

    // ReadDirectory (ioctlv 4) with only the count: /shared2/sys has 1 entry
    const uint32_t vreq = 0x2100, table = 0x2200, path = 0x2300, count = 0x2400;
    std::memset(PhysPtr(path), 0, 64);
    std::memcpy(PhysPtr(path), "/shared2/sys", 12);
    Write32(0x80000000 | count, 10);
    Write32(0x80000000 | vreq, 7);
    Write32(0x80000000 | (vreq + 0x0C), 4);
    Write32(0x80000000 | (vreq + 0x10), 1);
    Write32(0x80000000 | (vreq + 0x14), 1);
    Write32(0x80000000 | (vreq + 0x18), table);
    Write32(0x80000000 | table, path);
    Write32(0x80000000 | (table + 4), 64);
    Write32(0x80000000 | (table + 8), count);
    Write32(0x80000000 | (table + 12), 4);
    IOSRequest v;
    v.addr = vreq;
    const IOSReply lr = dev->Ioctlv(v);
    CHECK(lr.value == 0 && Read32(0x80000000 | count) == 1);
    CHECK(lr.delayTicks == 2700);   // (Dolphin's FS reply: the IPC overhead)

    // ReadDirectory with names: a folder holding a 16-byte host name (what an interrupted
    // write-back leaves) next to the real save. The game asks for the count, then lists into
    // 13 bytes per entry; a NAND name can't be over 12 bytes, so the long one is left out.
    WriteHostFile(root / "shared2" / "save" / "savedata.bin", "s");
    WriteHostFile(root / "shared2" / "save" / "savedata.bin.tmp", "t");
    std::memset(PhysPtr(path), 0, 64);
    std::memcpy(PhysPtr(path), "/shared2/save", 13);
    Write32(0x80000000 | count, 10);
    CHECK(dev->Ioctlv(v).value == 0 && Read32(0x80000000 | count) == 1);   // (savedata.bin only)
    {
        const uint32_t maxc = 0x2500, names = 0x2600, cnt = 0x2700;
        Write32(0x80000000 | maxc, 1);   // (the game sizes its buffer for that count)
        std::memset(PhysPtr(names), 0xEE, 64);   // (bytes 13 on must stay as they are)
        Write32(0x80000000 | cnt, 0);
        Write32(0x80000000 | (vreq + 0x10), 2);   // 2 in vectors (path, max count)
        Write32(0x80000000 | (vreq + 0x14), 2);   // 2 io vectors (names, count)
        Write32(0x80000000 | table, path);
        Write32(0x80000000 | (table + 4), 64);
        Write32(0x80000000 | (table + 8), maxc);
        Write32(0x80000000 | (table + 12), 4);
        Write32(0x80000000 | (table + 16), names);
        Write32(0x80000000 | (table + 20), 13);
        Write32(0x80000000 | (table + 24), cnt);
        Write32(0x80000000 | (table + 28), 4);
        CHECK(dev->Ioctlv(v).value == 0);
        const uint8_t* n = PhysPtr(names);
        bool outsideKept = true;
        for (int i = 13; i < 64; i++) outsideKept = outsideKept && n[i] == 0xEE;
        CHECK(outsideKept);   // nothing written past the game's 13 bytes
        // the 16-byte "savedata.bin.tmp" (which sorts first, descending) is left out, so the
        // real save is listed
        CHECK(Read32(0x80000000 | cnt) == 1);
        CHECK(std::strcmp((const char*)n, "savedata.bin") == 0);
    }
    CHECK(dev->Close().value == 0);
}

// ---- /dev/di at boot (Dolphin's Boot_BS2Emu.cpp EmulatedBS2_Wii): the data partition is open
// before the game's first command, so its first read is served
static void DIBootTests()
{
    // DVDLowRead (0x71): 0x40 bytes from partition offset 0x2440 >> 2
    const uint32_t req = 0x4000, in = 0x4100, out = 0x4200;
    std::memset(PhysPtr(in), 0, 0x20);
    Write32(0x80000000 | in, 0x71000000);
    Write32(0x80000000 | (in + 4), 0x40);
    Write32(0x80000000 | (in + 8), 0x2440 >> 2);
    auto read = [&](const std::shared_ptr<IOSDevice>& dev) {
        Write32(0x80000000 | req, 6);
        Write32(0x80000000 | (req + 0x0C), 0x71);
        Write32(0x80000000 | (req + 0x10), in);
        Write32(0x80000000 | (req + 0x14), 0x20);
        Write32(0x80000000 | (req + 0x18), out);
        Write32(0x80000000 | (req + 0x1C), 0x40);
        IOSRequest r;
        r.addr = req;
        s_diQueue.clear();
        return dev->Ioctl(r);
    };

    // without the boot state: no partition, the read is a security error (32)
    ResetDIDevice();
    {
        auto dev = MakeDIDevice();
        CHECK(dev->Open("/dev/di", 0).value == 0);
        CHECK(read(dev).pending);
        CHECK(s_diQueue.size() == 1 && !s_diQueue[0].partitionRead && s_diQueue[0].value == 32);
    }

    // with it: the game's open doesn't close the partition, and its first read is queued
    ResetDIDevice();
    BootDIWithPartition(0xF800000);
    {
        auto dev = MakeDIDevice();
        CHECK(dev->Open("/dev/di", 0).value == 0);
        CHECK(read(dev).pending);
        CHECK(s_diQueue.size() == 1 && s_diQueue[0].partitionRead && s_diQueue[0].offset == 0x2440 && s_diQueue[0].value == 1);
        CHECK(dev->Close().value == 0);
        // a second open (the first-use reset is done) keeps it open too
        auto again = MakeDIDevice();
        CHECK(again->Open("/dev/di", 0).value == 0);
        read(again);
        CHECK(s_diQueue.size() == 1 && s_diQueue[0].partitionRead);
    }

    // DVDLowReset (0x8a) after the boot state closes the partition (Dolphin's ResetDIRegisters):
    // the next decrypting read is a security error
    ResetDIDevice();
    BootDIWithPartition(0xF800000);
    {
        auto dev = MakeDIDevice();
        CHECK(dev->Open("/dev/di", 0).value == 0);
        read(dev);
        CHECK(s_diQueue.size() == 1 && s_diQueue[0].partitionRead);   // (open until the reset)
        const uint32_t resetReq = 0x4300, resetIn = 0x4400;
        std::memset(PhysPtr(resetIn), 0, 0x20);
        Write32(0x80000000 | resetIn, 0x8a000000);
        Write32(0x80000000 | (resetIn + 4), 1);   // (spin the drive up)
        Write32(0x80000000 | resetReq, 6);
        Write32(0x80000000 | (resetReq + 0x0C), 0x8a);
        Write32(0x80000000 | (resetReq + 0x10), resetIn);
        Write32(0x80000000 | (resetReq + 0x14), 0x20);
        Write32(0x80000000 | (resetReq + 0x18), out);
        Write32(0x80000000 | (resetReq + 0x1C), 0x20);
        IOSRequest r;
        r.addr = resetReq;
        s_diQueue.clear();
        CHECK(dev->Ioctl(r).pending);
        CHECK(s_diQueue.size() == 1 && !s_diQueue[0].partitionRead && s_diQueue[0].value == 1);   // (success)
        read(dev);
        CHECK(s_diQueue.size() == 1 && !s_diQueue[0].partitionRead && s_diQueue[0].value == 32);
    }

    // an IOS reload starts /dev/di afresh: the game opens the partition itself again
    ResetDIDevice();
    {
        auto dev = MakeDIDevice();
        CHECK(dev->Open("/dev/di", 0).value == 0);
        read(dev);
        CHECK(s_diQueue.size() == 1 && !s_diQueue[0].partitionRead && s_diQueue[0].value == 32);
    }
    ResetDIDevice();
}

// ---- a small extracted Wii disc for DiscTextTests, described as data

// adds `value` to the end of `bytes` in the disc's byte order (most significant byte first)
static void PushBigEndian32(std::vector<uint8_t>& bytes, uint32_t value)
{
    for (int shift = 24; shift >= 0; shift -= 8)
        bytes.push_back(static_cast<uint8_t>(value >> shift));
}

// one file of the synthetic disc: its FST path ('/' between folders), where its bytes sit on the
// disc (bytes, not yet divided by 4), how long it is and the byte it is filled with
struct FixtureDiscFile
{
    std::string fstPath;    // as stored in fst.bin (raw bytes: may be Shift JIS)
    uint64_t discOffset;
    uint32_t length;
    char fill;
    std::string hostPath;   // the same file's path under files/ as UTF-8 when it differs from fstPath
};

// the disc's files, in FST order (a folder's entry is made before its first file)
static const std::vector<FixtureDiscFile> kFixtureFiles = {
    {"dir/a.bin", 0x10000, 0x10, 'A'},
    {"b.bin", 0x10100, 0x10, 'B'},
    {"c.bin", 0x3FFFFF000ull, 0x10, 'C'},   // (high up: a bigger mod file has no room above it)
};

// where main.dol and the FST sit on the disc (bytes)
constexpr uint64_t kFixtureDolAt = 0x4000;
constexpr uint64_t kFixtureFstAt = 0x5000;

// builds fst.bin from kFixtureFiles: 12-byte entries (the root first), then the name table.
// A folder entry: flag 1 | name offset, its parent's index, the index just past its contents.
// A file entry: flag 0 | name offset, disc offset / 4, length.
static std::vector<uint8_t> BuildFixtureFst(const std::vector<FixtureDiscFile>& discFiles = kFixtureFiles)
{
    struct Node
    {
        bool folder;
        uint32_t nameAt;   // into the name table
        uint32_t second;   // folder: parent index; file: disc offset / 4
        uint32_t third;    // folder: index past its contents (filled when it closes); file: length
    };
    std::vector<Node> nodes{{true, 0, 0, 0}};   // the root (its name is never read)
    std::string names;
    // the folders open right now, root first: their FST path ("" for the root) and node index
    std::vector<std::pair<std::string, uint32_t>> open{{"", 0}};
    const auto closeTop = [&] {
        nodes[open.back().second].third = (uint32_t)nodes.size();
        open.pop_back();
    };
    const auto addName = [&](const std::string& name) {
        const uint32_t at = (uint32_t)names.size();
        names += name;
        names += '\0';
        return at;
    };

    for (const FixtureDiscFile& file : discFiles)
    {
        // split the path into its folders and its file name
        std::vector<std::string> parts;
        std::string_view rest = file.fstPath;
        for (size_t slash; (slash = rest.find('/')) != std::string_view::npos; rest.remove_prefix(slash + 1))
            parts.emplace_back(rest.substr(0, slash));
        // keep the open folders on this file's path, close the rest (deepest first)
        size_t keep = 1;
        std::string prefix;
        while (keep < open.size() && keep - 1 < parts.size())
        {
            prefix += parts[keep - 1] + "/";
            if (open[keep].first != prefix) break;
            keep++;
        }
        while (open.size() > keep) closeTop();
        // open the folders this file still needs
        for (size_t depth = open.size() - 1; depth < parts.size(); depth++)
        {
            nodes.push_back({true, addName(parts[depth]), open.back().second, 0});
            open.emplace_back(open.back().first + parts[depth] + "/", (uint32_t)nodes.size() - 1);
        }
        nodes.push_back({false, addName(std::string(rest)), (uint32_t)(file.discOffset >> 2), file.length});
    }
    while (!open.empty()) closeTop();   // (the root last: its third word is the entry count)

    std::vector<uint8_t> fst;
    for (const Node& n : nodes)
    {
        PushBigEndian32(fst, (n.folder ? 0x01000000u : 0u) | n.nameAt);
        PushBigEndian32(fst, n.second);
        PushBigEndian32(fst, n.third);
    }
    fst.insert(fst.end(), names.begin(), names.end());
    return fst;
}

// writes the whole synthetic disc under `dir`: sys/ (boot.bin, bi2.bin, apploader.img, main.dol,
// fst.bin) and files/ (one host file per kFixtureFiles row)
static void WriteFixtureDisc(const fs::path& dir, const std::vector<FixtureDiscFile>& discFiles = kFixtureFiles)
{
    // boot.bin: the game ID, then (a Wii disc) main.dol's and the FST's offsets / 4 at 0x420
    std::vector<uint8_t> boot{'R', 'T', 'S', 'T', '0', '1'};
    boot.resize(0x420, 0);
    PushBigEndian32(boot, (uint32_t)(kFixtureDolAt >> 2));
    PushBigEndian32(boot, (uint32_t)(kFixtureFstAt >> 2));
    boot.resize(0x440, 0);
    const std::vector<uint8_t> fst = BuildFixtureFst(discFiles);

    // the system files: name under sys/ and contents
    const std::pair<const char*, std::string> systemFiles[] = {
        {"boot.bin", std::string(boot.begin(), boot.end())},
        {"bi2.bin", std::string(0x2000, '\0')},
        {"apploader.img", std::string(0x60, '\x5A')},   // (any small size and fill: nothing reads it)
        {"main.dol", std::string(0x100, 'D')},
        {"fst.bin", std::string(fst.begin(), fst.end())},
    };
    for (const auto& [name, contents] : systemFiles)
        WriteHostFile(dir / "sys" / name, contents);
    for (const FixtureDiscFile& file : discFiles)
        WriteHostFile(dir / "files" / U8((file.hostPath.empty() ? file.fstPath : file.hostPath).c_str()),
                      std::string(file.length, file.fill));
}

// ---- the file texts disc.cpp reports to the TAS runtime:
//  * a system or disc file: the data folder text exactly as Disc_Open was given it, followed by
//    /sys/<name> or /files/<FST path>;
//  * reads of the FST are never reported;
//  * a file replaced by a mod: the replacement's host path, UTF-8, with every separator turned
//    into the platform's preferred one (a backslash on Windows, a forward slash elsewhere);
//  * a mod file that has no room left on the disc is not used: the disc's own file is read and
//    reported under its disc-file text
static void DiscTextTests(const fs::path& root)
{
    // the data folder, given in native form (backslashes on Windows): the texts keep it exactly
    // as given and only add their own parts with '/' (a host path's generic form would not)
    const fs::path dir = (root / "disc").make_preferred();
    const std::string dataDir = Utf8(dir);
#ifdef _WIN32
    CHECK(dataDir.find('\\') != std::string::npos);
#endif
    WriteFixtureDisc(dir);
    // the mod: b.bin (same size, kept in place) and c.bin (larger: no room, so the disc's own),
    // their paths built from generic text so the native form differs on Windows
    const std::u8string modBase = (root / "mods" / "m1").generic_u8string();
    const fs::path modB(modBase + u8"/b.bin"), modC(modBase + u8"/c.bin");
    WriteHostFile(modB, std::string(0x10, 'M'));
    WriteHostFile(modC, std::string(0x20, 'N'));
    s_overlay = {{"b.bin", {modB, 0x10, 0}}, {"c.bin", {modC, 0x20, 0}}};
    std::string modBText = Utf8(fs::path(modB).make_preferred());
#ifdef _WIN32
    CHECK(modBText.find('\\') != std::string::npos && modBText.find('/') == std::string::npos);
#else
    CHECK(modBText.find('/') != std::string::npos && modBText.find('\\') == std::string::npos);
#endif

    CHECK(Disc_Open(dataDir, "", {}));
    std::vector<uint8_t> buf(0x440);
    // reads that start at a piece's first byte report its text
    const auto reported = [&](uint64_t offset, uint32_t len) {
        s_tasFiles.clear();
        buf.assign(len, 0);
        Disc_ReadPartition(offset, len, buf.data());
        return s_tasFiles;
    };
    using Texts = std::vector<std::string>;
    CHECK(reported(0, 0x440) == Texts{dataDir + "/sys/boot.bin"});
    CHECK(reported(0x440, 0x10) == Texts{dataDir + "/sys/bi2.bin"});
    CHECK(reported(0x2440, 0x10) == Texts{dataDir + "/sys/apploader.img"});
    CHECK(reported(0x4000, 0x10) == Texts{dataDir + "/sys/main.dol"});
    CHECK(reported(0x5000, 0x10).empty());   // (the in-memory FST is not reported)
    CHECK(reported(0x10000, 0x10) == Texts{dataDir + "/files/dir/a.bin"} && buf[0] == 'A');
    CHECK(reported(0x10100, 0x10) == Texts{modBText} && buf[0] == 'M');
    CHECK(reported(0x3FFFFF000ull, 0x10) == Texts{dataDir + "/files/c.bin"} && buf[0] == 'C');
    // a read that starts inside a piece reports nothing
    CHECK(reported(0x10004, 4).empty() && buf[0] == 'A');
    s_overlay.clear();

    // a file the FST lists but whose host file is gone: its bytes read as zero and it is not
    // reported (only a file that opened is); the next file on the disc still reads and is reported
    CHECK(Disc_Open(dataDir, "", {}));   // (afresh, no mods: no file is held open from above)
    std::error_code gone;
    CHECK(fs::remove(dir / "files" / "dir" / "a.bin", gone) && !fs::exists(dir / "files" / "dir" / "a.bin"));
    const auto allZero = [&] { return std::all_of(buf.begin(), buf.end(), [](uint8_t b) { return b == 0; }); };
    CHECK(reported(0x10000, 0x10).empty() && allZero());
    CHECK(reported(0x10100, 0x10) == Texts{dataDir + "/files/b.bin"} && buf[0] == 'B');
    // one read across both: only b.bin is reported, a.bin's part stays zero
    CHECK(reported(0x10000, 0x110) == Texts{dataDir + "/files/b.bin"} && buf[0] == 0 && buf[0x100] == 'B');
}

// ---- the boot contents
void NAND_InitSystemFiles();
std::vector<uint8_t> BuildSettingTxt();

static void BootTests(const fs::path& root)
{
    s_release.area = "USA";
    s_release.model = "RVL-001(USA)";
    s_release.code = "LU";
    s_release.video = "NTSC";
    s_release.game = "US";
    s_release.country = 49;
    g_config.language = 3;
    g_config.widescreen = false;
    g_videoConfig.dolphinFlags = DF_NO_PROGRESSIVE;

    // an existing setting.txt and a changed WiiConnect24 file stay as they are
    WriteHostFile(root / "title" / "00000001" / "00000002" / "data" / "setting.txt", "mine");
    WriteHostFile(root / "shared2" / "wc24" / "misc.bin", "changed by the game");
    WriteHostFile(root / "tmp" / "old.bin", "x");

    EmulationKernel::Get().SetFS(std::make_shared<FS::NandHostFileSystem>(Utf8(root)));
    NAND_InitSystemFiles();
    CHECK(!fs::exists(root / "tmp" / "old.bin") && fs::is_directory(root / "tmp"));   // /tmp cleared
    for (const char* d : {"shared2/sys", "title/00010000/52534245/data", "title/00000001/00000002/data", "tmp", "meta", "sys"})
        CHECK(fs::is_directory(root / d));
    CHECK(ReadHostFile(root / "title" / "00000001" / "00000002" / "data" / "setting.txt") == "mine");
    CHECK(ReadHostFile(root / "shared2" / "wc24" / "misc.bin") == "changed by the game");
    const std::string cfg = ReadHostFile(root / "shared2" / "wc24" / "nwc24msg.cfg");
    CHECK(cfg.size() == 1024 && cfg.compare(0, 4, "WcCf") == 0);
    CHECK(fs::file_size(root / "shared2" / "wc24" / "nwc24dl.bin") == 63488);

    // SYSCONF
    const std::string sc = ReadHostFile(root / "shared2" / "sys" / "SYSCONF");
    CHECK(sc.size() == 0x4000 && sc.compare(0, 4, "SCv0") == 0 && sc.compare(0x3FFC, 4, "SCed") == 0);
    {
        SysConf conf(EmulationKernel::Get().GetFS());
        CHECK(conf.GetData<u8>("IPL.LNG", 0xFF) == 3);
        CHECK(conf.GetData<u8>("IPL.AR", 0xFF) == 0);
        CHECK(conf.GetData<u8>("IPL.PGS", 0xFF) == 0);
        CHECK(conf.GetData<u8>("IPL.E60", 0xFF) == 0);   // (PAL60: never for an NTSC game)
        // stereo where there was no entry, as Dolphin
        CHECK(conf.GetData<u8>("IPL.SND", 0xFF) == 1);
        CHECK(conf.GetData<u8>("IPL.SSV", 0xFF) == 1);
        CHECK(conf.GetData<u8>("IPL.EULA", 0xFF) == 1);
        CHECK(conf.GetData<u32>("IPL.CB", 0xFF) == 0);
        CHECK(conf.GetData<u8>("BT.BAR", 0xFF) == 1 && conf.GetData<u8>("BT.MOT", 0xFF) == 1);
        CHECK(conf.GetData<u32>("NET.WCFG", 0xFF) == 1);
        const SysConf::Entry* sadr = conf.GetEntry("IPL.SADR");
        CHECK(sadr && sadr->bytes.size() == 0x1008 && sadr->bytes[0] == 49);
        const SysConf::Entry* nik = conf.GetEntry("IPL.NIK");
        CHECK(nik && nik->bytes.size() == 22 && nik->bytes[1] == 'R' && nik->bytes[11] == 'p' && nik->bytes[21] == 6);
    }
    // again, with other settings: SYSCONF follows them each boot
    g_config.widescreen = true;
    g_videoConfig.dolphinFlags = 0;
    NAND_InitSystemFiles();
    {
        SysConf conf(EmulationKernel::Get().GetFS());
        CHECK(conf.GetData<u8>("IPL.AR", 0xFF) == 1 && conf.GetData<u8>("IPL.PGS", 0xFF) == 1);
    }
    // the player's own sound mode (0 mono, 2 surround) stays through a boot
    for (const u8 mode : {u8{0}, u8{2}})
    {
        {
            SysConf conf(EmulationKernel::Get().GetFS());
            conf.SetData<u8>("IPL.SND", SysConf::Entry::Byte, mode);
        }   // (written here)
        NAND_InitSystemFiles();
        SysConf conf(EmulationKernel::Get().GetFS());
        CHECK(conf.GetData<u8>("IPL.SND", 0xFF) == mode);
    }
    // PAL60 on for a PAL game, also right after an NTSC one in the same NAND, and off again after it
    for (const char* video : {"PAL", "NTSC"})
    {
        s_release.video = video;
        NAND_InitSystemFiles();
        SysConf conf(EmulationKernel::Get().GetFS());
        CHECK(conf.GetData<u8>("IPL.E60", 0xFF) == (std::string(video) == "PAL" ? 1 : 0));
    }

    // setting.txt is made when absent
    fs::remove(root / "title" / "00000001" / "00000002" / "data" / "setting.txt");
    NAND_InitSystemFiles();
    const std::string st = ReadHostFile(root / "title" / "00000001" / "00000002" / "data" / "setting.txt");
    CHECK(st.size() == 0x100);

    // 3.16 setting.txt's contents
    const std::vector<uint8_t> bytes = BuildSettingTxt();
    CHECK(bytes.size() == 0x100 && std::string(bytes.begin(), bytes.end()) == st);
    Common::SettingsBuffer buf;
    std::copy(bytes.begin(), bytes.end(), buf.begin());
    Common::SettingsReader reader(buf);
    CHECK(reader.GetValue("AREA") == "USA" && reader.GetValue("MODEL") == "RVL-001(USA)");
    CHECK(reader.GetValue("DVD") == "0" && reader.GetValue("MPCH") == "0x7FFE" && reader.GetValue("CODE") == "LU");
    CHECK(reader.GetValue("SERNO") == "123456789" && reader.GetValue("VIDEO") == "NTSC" && reader.GetValue("GAME") == "US");
}

// ---- the disc layer (runtime/ios/disc.cpp), case by case
// DiscLayerTests opens the fixture disc with unencrypted.bin images of several shapes (two data partitions,
// none, a partition count the file cannot hold, a table past the end, no image, an image named by a
// non-ASCII UTF-8 path, a missing one), prints after each Disc_Open the partition offset, header, FST,
// data folder, raw reads (in range, at the end, past the end, prefilled 0xEE) and partition reads as
// hashes, then a file missing for one read and back for the next, and by-path reads with a mod overlay.
// The lines are compared with kDiscGolden (disc_golden.inc), the output the disc layer had when they
// were first recorded (it equals the output of the program's disc layer from before its rewrite). If a
// change is on purpose, record the new lines with
//   NAND_TEST_SAVE_GOLDEN=<file> recomparch_nand_test      and copy the file's text into disc_golden.inc.
static const char kDiscGolden[] =
#include "disc_golden.inc"
    ;
static std::string s_discProbe, s_probeDir;
static void DP(const char* fmt, ...)
{
    char t[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    s_discProbe += t;
    s_discProbe += '\n';
}
static uint32_t ProbeHash(const uint8_t* p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}
static void PutBe32(std::string& s, size_t at, uint32_t v)
{
    s[at] = (char)(v >> 24); s[at + 1] = (char)(v >> 16); s[at + 2] = (char)(v >> 8); s[at + 3] = (char)v;
}
static void ProbeState(const char* label, bool opened, uint64_t imageSize)
{
    const uint8_t* h = Disc_Header();
    DP("%s: open=%d partoff=%llx header=%02x%02x%02x%02x%02x%02x fst=%zu/%08x datadir=%s", label, opened,
       (unsigned long long)Disc_PartitionOffset(), h[0], h[1], h[2], h[3], h[4], h[5], Disc_Fst().size(),
       ProbeHash(Disc_Fst().data(), Disc_Fst().size()), Disc_DataDir() == s_probeDir ? "same" : Disc_DataDir().c_str());
    const std::pair<uint64_t, uint32_t> raws[] = {{0, 16}, {0x40000, 8}, {imageSize - 4, 8}, {imageSize + 0x100, 8}, {0x40020, 32}};
    for (const auto& [off, len] : raws)
    {
        std::vector<uint8_t> b(len, 0xEE);
        const bool ok = Disc_ReadRaw(off, len, b.data());
        DP("  raw %llx/%x ok=%d %08x", (unsigned long long)off, len, ok, ProbeHash(b.data(), b.size()));
    }
    std::vector<uint8_t> part(0x10200, 0xEE);
    Disc_ReadPartition(0, (uint32_t)part.size(), part.data());
    DP("  part 0/%zx %08x", part.size(), ProbeHash(part.data(), part.size()));
    std::vector<uint8_t> tail(0x20, 0xEE);
    Disc_ReadPartition(0x3FFFFF000ull - 0x10, (uint32_t)tail.size(), tail.data());
    DP("  part tail %08x", ProbeHash(tail.data(), tail.size()));
}
static std::string ProbeImage(std::initializer_list<std::pair<uint32_t, uint32_t>> entries, uint32_t count, uint32_t tableAt,
                              size_t size)
{
    std::string img(size, '\0');
    for (int i = 0; i < 16; i++) img[i] = (char)(0x10 + i);
    for (size_t i = 0x100; i < size; i += 0x1000) img[i] = (char)(i >> 12);
    img[size - 1] = 'E';
    PutBe32(img, 0x40000, count);
    PutBe32(img, 0x40004, tableAt >> 2);
    size_t at = tableAt;
    for (const auto& [offset, type] : entries)
    {
        if (at + 8 > size) break;
        PutBe32(img, at, offset >> 2);
        PutBe32(img, at + 4, type);
        at += 8;
    }
    return img;
}
static void DiscLayerTests(const fs::path& root)
{
    const fs::path dir = (root / "disc").make_preferred();
    s_probeDir = Utf8(dir);
    WriteFixtureDisc(dir);
    s_overlay.clear();
    const fs::path image = dir / "disc" / "unencrypted.bin";
    const size_t size = 0x41000;

    WriteHostFile(image, ProbeImage({{0x50000, 1}, {0xF800000, 0}, {0x2000000, 0}, {0x60000, 2}}, 4, 0x40020, size));
    ProbeState("two-data", Disc_Open(s_probeDir, "", {}), size);
    WriteHostFile(image, ProbeImage({{0x50000, 1}, {0xF800000, 3}}, 2, 0x40020, size));
    ProbeState("no-data", Disc_Open(s_probeDir, "", {}), size);
    WriteHostFile(image, ProbeImage({{0x1230000, 0}, {0x4560000, 0}}, 64, 0x40FF8, size));
    ProbeState("count-clipped", Disc_Open(s_probeDir, "", {}), size);
    WriteHostFile(image, ProbeImage({{0x1230000, 0}}, 1, 0x50000, size));
    ProbeState("table-past-end", Disc_Open(s_probeDir, "", {}), size);

    std::error_code ec;
    fs::rename(image, dir / "disc" / "unencrypted.bin.away", ec);
    ProbeState("no-image", Disc_Open(s_probeDir, "", {}), size);
    const fs::path iso = root / U8("im\xC3\xA4ge \xE6\x97\xA5.iso");
    WriteHostFile(iso, ProbeImage({{0x7700000, 0}}, 1, 0x40020, size));
    ProbeState("iso-utf8", Disc_Open(s_probeDir, Utf8(iso), {}), size);
    ProbeState("iso-missing", Disc_Open(s_probeDir, Utf8(root / "nothing.iso"), {}), size);

    // a file missing for one read, then back: the failed open is not remembered
    CHECK(Disc_Open(s_probeDir, "", {}));
    const fs::path a = dir / "files" / "dir" / "a.bin";
    fs::rename(a, dir / "files" / "dir" / "a.bin.away", ec);
    std::vector<uint8_t> b(0x10, 0xEE);
    Disc_ReadPartition(0x10000, 0x10, b.data());
    DP("missing-a: %08x", ProbeHash(b.data(), b.size()));
    fs::rename(dir / "files" / "dir" / "a.bin.away", a, ec);
    b.assign(0x10, 0xEE);
    Disc_ReadPartition(0x10000, 0x10, b.data());
    DP("back-a: %08x", ProbeHash(b.data(), b.size()));

    // by path, with a mod overlay (lower-case keys) and without
    const fs::path modB = root / "mods" / "b.bin";
    WriteHostFile(modB, std::string(0x10, 'M'));
    s_overlay = {{"b.bin", {modB, 0x10, 0}}};
    CHECK(Disc_Open(s_probeDir, "", {}));
    for (const char* path : {"b.bin", "B.BIN", "dir/a.bin", "DIR/A.BIN", "nothing.bin"})
    {
        std::string out;
        const bool ok = Disc_ReadFileByPath(path, out);
        DP("bypath %s ok=%d size=%zu %08x", path, ok, out.size(), ProbeHash((const uint8_t*)out.data(), out.size()));
    }
    {
        // an output string that already holds text is replaced, not appended to (R4 mutant D07), whether the
        // file comes from the overlay or from the disc folder
        std::string out = "stale";
        CHECK(Disc_ReadFileByPath("b.bin", out));
        CHECK(out == std::string(0x10, 'M'));
        out = "stale";
        CHECK(Disc_ReadFileByPath("dir/a.bin", out));
        CHECK(out.size() == 0x10 && out.find("stale") == std::string::npos);
    }
    s_overlay.clear();
    if (const char* save = std::getenv("NAND_TEST_SAVE_GOLDEN"))
    {
        std::ofstream f(save, std::ios::binary);
        f << s_discProbe;
    }
    std::string want(kDiscGolden), got = s_discProbe;
#ifndef _WIN32
    // "DIR/A.BIN" for the file dir/a.bin is found on Windows only because its file system ignores case
    // (the line was recorded there); a case-sensitive host does not find it, which is the host's rule
    // and not the disc layer's, so the line is left out of both sides
    for (std::string* t : {&want, &got})
    {
        const size_t at = t->find("bypath DIR/A.BIN");
        if (at != std::string::npos) t->erase(at, t->find('\n', at) + 1 - at);
    }
#endif
    CheckGoldenLines("disc layer", want, got);   // (63 lines; 62 off Windows)
}

// ---- the disc layer on discs made for the cases the golden lines above cannot reach (R4 mutants
// D01-D04, D16-D20). Every disc is synthetic and written under the test's own folder; no game data.

// the disc's state before the first Disc_Open (R4 mutants D19, D20: the file table and the partition
// offset start empty / 0). Must run first in main(): any Disc_Open resets the state to what this checks.
static void DiscInitialStateTests()
{
    CHECK(Disc_Fst().empty());
    CHECK(Disc_PartitionOffset() == 0);
    CHECK(Disc_DataDir().empty());
    CHECK(Disc_RecentFiles().empty());
    const uint8_t* header = Disc_Header();
    CHECK(header != nullptr && std::all_of(header, header + 0x440, [](uint8_t b) { return b == 0; }));
    // reads with no disc open: raw reads say so and give zeros, partition reads give zeros
    std::vector<uint8_t> raw(8, 0xEE), part(8, 0xEE);
    CHECK(!Disc_ReadRaw(0, 8, raw.data()) && raw == std::vector<uint8_t>(8, 0));
    CHECK(Disc_ReadPartition(0, 8, part.data()) && part == std::vector<uint8_t>(8, 0));
}

// the number of handles (Windows) or file descriptors (Linux) this process holds; -1 where not known
static long OpenHandleCount()
{
#ifdef _WIN32
    DWORD count = 0;
    return GetProcessHandleCount(GetCurrentProcess(), &count) ? static_cast<long>(count) : -1;
#else
    std::error_code ec;
    long count = 0;
    for (fs::directory_iterator it("/proc/self/fd", ec), end; !ec && it != end; it.increment(ec)) count++;
    return ec ? -1 : count;
#endif
}

static std::string GenericUtf8(const fs::path& p)
{
    const std::u8string u = p.generic_u8string();
    return std::string(u.begin(), u.end());
}

static void DiscFixtureTests(const fs::path& root)
{
    using Texts = std::vector<std::string>;
    // fullwidth "stg" as the disc stores it (Shift JIS) and as the installer names the host file (UTF-8)
    const std::string sjisName = "\x82\x93\x82\x94\x82\x87", sjisHost = "\xEF\xBD\x93\xEF\xBD\x94\xEF\xBD\x87";
    const std::vector<FixtureDiscFile> extras = {
        {"ZDir/Zed.BIN", 0x10000, 0x10, 'Z', ""},   // a capital Z in a folder and in a file name (D01)
        {"e.bin", 0x10080, 0, 'E', ""},             // a file of no bytes (D04)
        {sjisName, 0x10100, 0x10, 'S', sjisHost},   // a name in the disc's Shift JIS (D03)
    };
    // the data folder's name is not ASCII (D03: on Windows its text must not go through the code page)
    const fs::path dir = root / U8("d\xC3\xA4ta \xE6\x97\xA5");
    WriteFixtureDisc(dir, extras);
    const std::string dataDir = GenericUtf8(dir);   // (forward slashes: the texts below are built from it)
    const fs::path zHost = dir / "files" / "ZDir" / "Zed.BIN";
    std::vector<uint8_t> buf;
    const auto readPart = [&](uint64_t offset, uint32_t len) {
        s_tasFiles.clear();
        buf.assign(len, 0xEE);
        Disc_ReadPartition(offset, len, buf.data());
        return s_tasFiles;
    };

    // an empty file is not a piece: a read across its place reports the files around it and not it
    s_overlay.clear();
    CHECK(Disc_Open(dataDir, "", {}));
    CHECK(Disc_DataDir() == dataDir);
    CHECK(readPart(0x10000, 0x200) == (Texts{dataDir + "/files/ZDir/Zed.BIN", dataDir + "/files/" + sjisHost}));
    CHECK(buf[0] == 'Z' && buf[0x0F] == 'Z' && buf[0x10] == 0 && buf[0x80] == 0 && buf[0x100] == 'S' && buf[0x10F] == 'S');
    // the Shift JIS name reached the host as UTF-8 (the file was found: its bytes were read) and the
    // disc's FST still holds the Shift JIS bytes
    const std::vector<uint8_t> sjisBytes(sjisName.begin(), sjisName.end());   // (unsigned, to compare with the FST)
    CHECK(std::search(Disc_Fst().begin(), Disc_Fst().end(), sjisBytes.begin(), sjisBytes.end()) != Disc_Fst().end());

    // letter case of by-path reads: the overlay is keyed by the disc's own spelling (a name with capitals
    // and a Z) and found by the same name in any case, 'Z' included (D01)
    const fs::path modZ = root / "mods" / "z.bin";
    WriteHostFile(modZ, std::string(0x10, 'W'));
    s_overlay = {{"ZDir/Zed.BIN", {modZ, 0x10, 0}}};
    CHECK(Disc_Open(dataDir, "", {}));
    for (const char* path : {"zdir/zed.bin", "ZDIR/ZED.BIN", "ZDir/Zed.BIN", "zDIR/zED.bin"})
    {
        std::string out;
        CHECK(Disc_ReadFileByPath(path, out) && out == std::string(0x10, 'W'));
    }
    {
        std::string out;
        CHECK(!Disc_ReadFileByPath("zdir/zed.bin.x", out));   // (not a prefix match)
        CHECK(Disc_ReadFileByPath(sjisHost, out) && out == std::string(0x10, 'S'));   // (not in the overlay: the disc folder's file)
    }
    s_overlay.clear();

    // the image's cache key is its path text. This image is named like a disc file's text plus one
    // letter, so a key that lost its last byte (D02) would be the disc file's key: the image and the
    // file would share one stream
    {
        const fs::path imagePath = dir / "files" / "ZDir" / "Zed.BIN1";
        const size_t size = 0x41000;
        WriteHostFile(imagePath, ProbeImage({{0x1230000, 0}}, 1, 0x40020, size));
        CHECK(Disc_Open(dataDir, GenericUtf8(imagePath), {}));
        CHECK(Disc_PartitionOffset() == 0x1230000);
        readPart(0x10000, 0x10);   // (the file's own bytes, not the image's)
        CHECK(buf == std::vector<uint8_t>(0x10, 'Z'));
        std::vector<uint8_t> head(16, 0xEE);
        CHECK(Disc_ReadRaw(0, 16, head.data()));
        CHECK(head[0] == 0x10 && head[15] == 0x1F);   // (the image's first bytes, from ProbeImage)
        readPart(0x10000, 0x10);
        CHECK(buf == std::vector<uint8_t>(0x10, 'Z'));
    }

    // a host file replaced while the game runs (a mod manager): the stream the game holds goes on
    // reading the file it opened, and the next start reads the new one. On Windows this needs the file
    // opened with every share mode (D18); elsewhere it holds anyway
    CHECK(Disc_Open(dataDir, "", {}));
    readPart(0x10000, 0x10);
    CHECK(buf == std::vector<uint8_t>(0x10, 'Z'));
    {
        std::ofstream append(zHost, std::ios::binary | std::ios::app);   // (a writer while the game has it open)
        CHECK(append.is_open());
        append << "XX";
        append.close();
        CHECK(!append.fail());
    }
    std::error_code ec;
    fs::rename(zHost, dir / "files" / "ZDir" / "Zed.away", ec);
    CHECK(!ec);
    WriteHostFile(zHost, std::string(0x10, 'N'));
    readPart(0x10000, 0x10);
    CHECK(buf == std::vector<uint8_t>(0x10, 'Z'));   // (the opened file, not the new one)
    CHECK(Disc_Open(dataDir, "", {}));
    readPart(0x10000, 0x10);
    CHECK(buf == std::vector<uint8_t>(0x10, 'N'));   // (a new start: the new file)

    // the open-file cache: 150 files, one read each. The cache holds at most 64 open files and starts
    // again when it is full (D16: never flushed would hold all 150); a file read again and again is
    // opened once (D17: opened for every read, each stream left open)
    std::vector<FixtureDiscFile> many;
    for (int i = 0; i < 150; i++)
    {
        char name[32];
        snprintf(name, sizeof name, "m/f%03d.bin", i);
        many.push_back({name, 0x20000u + static_cast<uint64_t>(i) * 0x40, 4, static_cast<char>('a' + i % 26), ""});
    }
    const fs::path manyDir = root / "many";
    WriteFixtureDisc(manyDir, many);
    CHECK(Disc_Open(Utf8(manyDir), "", {}));
    const auto readMany = [&](int i) {
        readPart(0x20000u + static_cast<uint64_t>(i) * 0x40, 4);
        return buf == std::vector<uint8_t>(4, static_cast<uint8_t>('a' + i % 26));
    };
    CHECK(readMany(0));   // (the first open may start things up: count from here)
    const long beforeMany = OpenHandleCount();
    bool allRead = true;
    for (int i = 1; i < 150; i++) allRead = readMany(i) && allRead;
    CHECK(allRead);
    const long afterMany = OpenHandleCount();
    if (beforeMany >= 0 && afterMany >= 0)
    {
        // (150 files with a flush each time 64 are held leave 22 open; none or all 150 would be wrong)
        CHECK(afterMany - beforeMany >= 10 && afterMany - beforeMany <= 64);
    }
    CHECK(readMany(0));   // (flushed meanwhile: opened again)
    const long beforeAgain = OpenHandleCount();
    bool againOk = true;
    for (int n = 0; n < 100; n++) againOk = readMany(0) && againOk;
    CHECK(againOk);
    const long afterAgain = OpenHandleCount();
    if (beforeAgain >= 0 && afterAgain >= 0) CHECK(afterAgain - beforeAgain <= 2);
}

int main(int argc, char** argv)
{
    s_self = argv[0];
    // (saves.inc's made-up game, started by its test)
    if (argc == 8 && std::string(argv[1]) == "--saver") return SaverMain(argv + 2);
#ifndef _WIN32
    // guest memory: the program maps 0x80000000-0x9FFFFFFF over a base; here, the same with nothing
    // behind it but what is touched
    void* m = mmap(nullptr, 0x100000000ull, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED)
    {
        printf("cannot reserve guest memory\n");
        return 1;
    }
    g_base = (uint8_t*)m;
#else
    g_base = (uint8_t*)VirtualAlloc(nullptr, 0x100000000ull, MEM_RESERVE, PAGE_NOACCESS);
    VirtualAlloc(g_base + 0x80000000u, 0x01800000, MEM_COMMIT, PAGE_READWRITE);
#endif

    DiscInitialStateTests();   // (first: before any Disc_Open)
    const fs::path base = FreshTestRoot("recomparch_nand_test");
    std::error_code ec;
    s_root = Utf8(base / "host");
    fs::create_directories(base / "host");
    HostLayerTests(base / "host");
    fs::create_directories(base / "rules");
    SaveRuleTests(base / "rules");
    StopAndKillTests(base / "stops");
    fs::create_directories(base / "old");
    OldNandTests(base / "old");
    fs::create_directories(base / "proxy");
    ProxyTests(base / "proxy");
    fs::create_directories(base / "boot");
    BootTests(base / "boot");
    DIBootTests();
    DiscTextTests(base / "disctext");
    DiscLayerTests(base / "discprobe");
    DiscFixtureTests(base / "discfix");
    EmulationKernel::Get().SetFS(nullptr);
    fs::remove_all(base, ec);

    return TestSummary();
}
