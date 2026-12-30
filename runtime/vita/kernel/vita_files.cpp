// SPDX-License-Identifier: GPL-3.0-or-later
// A recompiled Vita program's files and folders: "ux0:data/x" lies below the player's folder for it, "app0:" is the game and stays as it is.
// Written from VitaSDK's public headers (names, numbers, structures) and from what its C library and samples expect.
//
// What the PC can't write is told to the program: nothing is kept back (no buffer of the C library's), a write that fails says so, and so
// do the next sceIoSyncByFd and sceIoClose, for programs that look only there. A save must not get lost without a word.
//
// Nor may it be cut short: a file opened for writing is a copy in the folder .unfinished beside the player's, and takes the file's place when it is
// closed (System::Unfinished). To the program it looks as if it wrote to the file itself: whoever asks for the file's name gets the copy.
// A file that stays open (a log) takes its place about every second, as it is then. One the program removes goes a second later, so that an old save
// that is removed and written anew is there until the new one is.
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <thread>
#include <utility>
#include "platform/save_file.h"     // (windows.h, on Windows)
#include "vita_system.h"

namespace vita
{
namespace
{
namespace fs = std::filesystem;
using K = VitaKernel;
using C = VitaCpu;
using File = K::System::File;
using Unfinished = K::System::Unfinished;

// 0x80010000 + errno
constexpr uint32_t kNoFile = 0x80010002, kBroken = 0x80010005, kBadFile = 0x80010009, kFull = 0x8001001C, kNoAccess = 0x8001000D, kExists = 0x80010011, kNoFolder = 0x80010014, kIsFolder = 0x80010015,
                   kBadArgument = 0x80010016, kNotEmpty = 0x8001005A;
constexpr uint32_t kRead = 1, kWrite = 2, kAppend = 0x100, kCreate = 0x200, kEmpty = 0x400, kOnlyNew = 0x800;     // SCE_O_
constexpr uintmax_t kTooLongToCopy = 64 << 20;          // a longer file that is only changed is changed where it lies: a copy of it would make the program wait

uint32_t Arg(K& k, const C& c, int n) { return n < 4 ? c.r[n] : k.memory.Read<uint32_t>(c.r[13] + 4 * (uint32_t)(n - 4)); }

int64_t Tell(FILE* f)
{
#ifdef _WIN32
    return _ftelli64(f);
#else
    return ftello(f);
#endif
}
bool Go(FILE* f, int64_t to, int from)
{
#ifdef _WIN32
    return !_fseeki64(f, to, from);
#else
    return !fseeko(f, (off_t)to, from);
#endif
}

uint32_t WhatWentWrong() { return errno == ENOSPC ? kFull : kBroken; }
// Names Windows takes for devices, whatever stands behind a dot: a save called NUL would be gone. Refused everywhere, so that saves can move
bool IsDevice(const std::string& name)
{
    std::string s;
    for (const char ch : name.substr(0, name.find('.'))) s += ch >= 'a' && ch <= 'z' ? (char)(ch - 32) : ch;
    while (!s.empty() && s.back() == ' ') s.pop_back();
    if (s == "CON" || s == "PRN" || s == "AUX" || s == "NUL" || s == "CONIN$" || s == "CONOUT$") return true;
    if (s.rfind("COM", 0) && s.rfind("LPT", 0)) return false;
    const std::string rest = s.substr(3);
    return (rest.size() == 1 && rest[0] >= '0' && rest[0] <= '9') || rest == "\xC2\xB9" || rest == "\xC2\xB2" || rest == "\xC2\xB3";     // (and with a raised 1, 2, 3)
}

// The console takes "G.TXT" and "g.txt" for the same file; Linux doesn't. So where there is no such name, one that differs only in that is taken
std::string AsItLies(const std::string& folder, const std::string& name)
{
#ifdef _WIN32
    // (Windows finds it either way; but we compare names, so it is always the one it was given)
    WIN32_FIND_DATAW found;
    try
    {
        const fs::path path = fs::path(std::u8string(folder.begin(), folder.end())) / fs::path(std::u8string(name.begin(), name.end()));
        const HANDLE h = FindFirstFileW(path.c_str(), &found);
        if (h == INVALID_HANDLE_VALUE) return name;
        FindClose(h);
        const std::u8string real = fs::path(found.cFileName).u8string();
        return std::string(real.begin(), real.end());
    }
    catch (const std::exception&)       // (not UTF-8)
    {
        return name;
    }
#else
    const auto same = [](char a, char b)
    {
        const auto small = [](char ch) { return ch >= 'A' && ch <= 'Z' ? (char)(ch + 32) : ch; };
        return small(a) == small(b);
    };
    std::error_code error;
    if (fs::exists(folder + "/" + name, error)) return name;
    std::string found;          // (of several the first by name, so that it is always the same one)
    for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
        if (const std::string other = it->path().filename().string(); std::equal(other.begin(), other.end(), name.begin(), name.end(), same) && (found.empty() || other < found)) found = other;
    return found.empty() ? name : found;
#endif
}

bool IsRemoved(const K::System& sys, const fs::path& path)
{
    return std::any_of(sys.removed.begin(), sys.removed.end(), [&](const auto& r) { return r.path == path; });
}
void Delete(const fs::path& path)
{
    std::error_code error;
    SaveFile_Forget(path);          // (nor may one that was kept for it come back)
    fs::remove(path, error);
}
void ForgetRemoved(K::System& sys, const fs::path& path) { std::erase_if(sys.removed, [&](const auto& r) { return r.path == path; }); }
// Those below this folder (or itself) go from the disk now
void FinishRemoved(K::System& sys, const fs::path& folder)
{
    std::erase_if(sys.removed, [&](const auto& r)
    {
        const fs::path below = r.path.lexically_relative(folder);
        return !below.empty() && *below.begin() != ".." && (Delete(r.path), true);
    });
}

struct Place
{
    fs::path path;              // empty: there is no such place
    bool game = false;          // the game's own: only to be read
    bool root = false;          // the device itself
    fs::file_type kind = fs::file_type::not_found;
    std::shared_ptr<Unfinished> way;        // of a file that is being written
    const fs::path& Now() const { return way ? way->copy : path; }          // where its bytes are
    bool IsFile() const { return kind == fs::file_type::regular; }
    bool IsFolder() const { return kind == fs::file_type::directory; }
    bool Nothing() const { return kind == fs::file_type::not_found; }
};
// Nothing for a path that would leave its folder, a device there is no folder for, or a name that not every PC can hold
Place Find(K& k, const std::string& path)
{
    Place out;
    const size_t colon = path.find(':');
    const std::string device = colon == std::string::npos ? "" : path.substr(0, colon);
    out.game = device == "app0";
    const std::string& root = out.game ? k.Sys().gameFolder : k.Sys().dataFolder;
    if (device.empty() || root.empty() || device.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789") != std::string::npos) return out;
    std::string text = out.game ? root : root + "/" + device, part;
    out.root = true;
    for (const char ch : path.substr(colon + 1) + "/")
    {
        if ((unsigned char)ch < 32 || std::strchr("\\:*?\"<>|", ch)) return out;
        if (ch != '/') { part += ch; continue; }
        if (!part.empty() && part != ".")
        {
            if (part.back() == '.' || part.back() == ' ' || IsDevice(part)) return out;     // "..", and names Windows would shorten
            text += "/" + AsItLies(text, part);
            out.root = false;
        }
        part.clear();
    }
    try
    {
        out.path = fs::path(std::u8string(text.begin(), text.end()));
    }
    catch (const std::exception&)       // (not UTF-8, on Windows)
    {
        return out;
    }
    std::error_code error;
    if (device == "ux0" || device == "savedata0")       // these are always there, as on the console
        fs::create_directories(fs::path(std::u8string(root.begin(), root.end())) / (device == "ux0" ? "ux0/data" : "savedata0"), error);
    out.kind = fs::status(out.path, error).type();
    if (out.kind == fs::file_type::none) out.kind = fs::file_type::not_found;
    if (IsRemoved(k.Sys(), out.path)) out.kind = fs::file_type::not_found;
    for (const auto& way : k.Sys().unfinished)          // it is being written: the copy speaks for it
        if (way->target == out.path && !way->gone) out.way = way, out.kind = fs::file_type::regular;
    return out;
}
Place Find(K& k, uint32_t address) { return Find(k, k.memory.Text(address, 1024)); }
// How long a file is written to before it counts as one that stays open. Of one that is written over an older one what is there may be the half of a save, so that takes longer
uint64_t LongOpen(const Unfinished& way) { return (way.anew ? 30 : way.grows ? 1 : 5) * 1000000ull * K::kCyclesPerUs; }

constexpr uint64_t kRest = 1000000ull * K::kCyclesPerUs;        // nothing was written for so long: what comes next is something new
constexpr uint64_t kLongRest = 5 * kRest;        // (in a file begun empty over an older one: what was there before the rest wasn't the save)
// changed: at the end of the file (adds: every byte that was there still is)
void Changed(K& k, Unfinished* way, bool adds = false)
{
    const uint64_t now = k.Cycles();
    if (!way) return (void)(k.Sys().filesChanged = now);
    if (!adds) way->grows = false;
    if (now > way->changedAt + kRest) way->since = now, way->lasting = false;       // (after a rest a save may begin, in a file that has been open for long)
    // How long it has been out of date. Short rests don't begin that anew: a program that saves every two seconds into an open file would never get anything to the disk
    if (!way->changed || (way->anew && now > way->changedAt + kLongRest)) way->waits = now;
    way->changed = true, way->changedAt = now;
    way->lasting = way->lasting || (!k.Sys().stopping && now > way->since + LongOpen(*way));
    if (!way->lasting) k.Sys().filesChanged = now;
}
// `from` takes the place of `to`, at once: whoever looks finds the one or the other. Whoever has the old one open goes on reading that (save_file.h: every
// file is opened with SaveFile_Open for that)
void Lost(K::System& sys, const std::string& why)
{
    if (!std::exchange(sys.lostTold, true) && sys.lost) sys.lost(why);
}
// The program's own handle on a copy is closed. What it wrote is brought to the disk before that: afterwards somebody else (a virus scanner) may have the copy
// open and let nobody write
bool CloseHost(FILE* f, bool writes, Unfinished* way)
{
    const bool flushed = !writes || SaveFile_Flush(f), closed = !std::fclose(f);
    if (way && writes) way->failed = way->failed || !flushed || !closed;
    return flushed && closed;
}
// A closed copy goes where it belongs. False: the PC doesn't let it now. Then it stays, and is tried again
bool Settle(K::System& sys, Unfinished& way)
{
    std::error_code error;
    const bool whole = !way.failed;
    if (!way.gone && !whole) Lost(sys, "It couldn't be written completely (is the disk full?). The one from before stays.");
    if (way.gone || !way.changed || (!whole && fs::exists(way.target, error)))       // (what couldn't be written whole doesn't replace an older whole one)
    {
        if (!way.gone) ForgetRemoved(sys, way.target);
        return fs::remove(way.copy, error), true;
    }
    if (!SaveFile_TakePlace(way.copy, way.target, &way.why, 0)) return false;       // (somebody has one of them open: that says nothing about the disk)
    return ForgetRemoved(sys, way.target), true;
}
fs::path CopiesFolder(const K::System& sys) { return fs::path(std::u8string(sys.dataFolder.begin(), sys.dataFolder.end())) / ".unfinished"; }
// The same while the program goes on writing: what is there now, as a second copy
bool SettleOpen(K::System& sys, Unfinished& way)
{
    if (!way.changed || way.gone || way.failed) return true;
    const fs::path second = CopiesFolder(sys) / (std::to_string(sys.nextCopy++) + "b");
    std::error_code error;
    if (!fs::copy_file(way.copy, second, fs::copy_options::overwrite_existing, error) || !SaveFile_TakePlace(second, way.target, &way.why, 0)) return fs::remove(second, error), false;
    ForgetRemoved(sys, way.target);
    way.changed = way.anew = false;
    return true;
}
// Makes the copy that is written to. begin: with what the file holds. Null: the PC refuses
std::shared_ptr<Unfinished> MakeCopy(K& k, const Place& at, bool begin)
{
    K::System& sys = k.Sys();
    const fs::path folder = CopiesFolder(sys);
    std::error_code error;
    if (sys.nextCopy == 1) fs::remove_all(folder, error);           // (left by a run that was cut off)
    fs::create_directories(folder, error);
    auto way = std::make_shared<Unfinished>();
    way->target = at.path, way->copy = folder / std::to_string(sys.nextCopy++);
    way->since = way->changedAt = way->waits = k.Cycles();
    way->grows = begin || !fs::exists(at.path, error);
    if (begin && !fs::copy_file(at.Now(), way->copy, fs::copy_options::overwrite_existing, error)) return nullptr;
    way->changed = !begin, way->anew = !way->grows;
    sys.unfinished.push_back(way);
    return way;
}
void LetGo(K::System& sys, const std::shared_ptr<Unfinished>& way)
{
    if (!way || --way->open) return;
    if (!way->gone && way->changed && !way->failed)     // an earlier one that waits for its place is out of date now
        std::erase_if(sys.unfinished, [&](const auto& other)
        {
            std::error_code error;
            return other != way && other->tries && other->target == way->target && (fs::remove(other->copy, error), true);
        });
    if (Settle(sys, *way)) std::erase(sys.unfinished, way);
    else way->tries = 1;            // (its copy goes on speaking for it, and KeepFiles tries again)
}

uint32_t Open(K& k, C& c)
{
    const std::string path = k.memory.Text(c.r[0], 1024);
    const uint32_t flags = c.r[1];
    auto& sys = k.Sys();
    if (path.rfind("tty", 0) == 0)
    {
        sys.files[sys.nextFile] = {nullptr, true, false, false, false, 0, nullptr};
        return (uint32_t)sys.nextFile++;
    }
    const Place at = Find(k, path);
    if (at.path.empty()) return kNoFile;
    if (at.IsFolder()) return kIsFolder;
    const bool write = flags & kWrite, create = write && flags & kCreate;
    if (write && at.game) return kNoAccess;
    if (at.Nothing() && !create) return kNoFile;
    if (!at.Nothing() && !at.IsFile()) return kNoAccess;                // (a pipe or a device of the PC's)
    if (at.IsFile() && create && flags & kOnlyNew) return kExists;
    const bool empty = at.Nothing() || flags & kEmpty;
    // (one that waits for its place is whole: it isn't written to, but copied once more)
    // Begun empty while an earlier handle on it is still open (a program that forgot to close its last save): a copy of its own, so that closing this one puts it in its place,
    // and what is on the disk stays until then. The earlier one is nobody's any more
    const bool afresh = write && empty && at.way && !at.way->tries;
    std::shared_ptr<Unfinished> way = write && at.way && !at.way->tries && !afresh ? at.way : nullptr;
    if (write && !way)
    {
        std::error_code error;
        if (at.Nothing() ? !fs::is_directory(at.path.parent_path(), error) : false) return kNoFile;         // (as the PC itself would say)
        if (empty || at.way || fs::file_size(at.path, error) <= kTooLongToCopy)
            if (!(way = MakeCopy(k, at, !empty))) return at.Nothing() ? kNoFile : kNoAccess;
        if (afresh) at.way->gone = true;
    }
    FILE* f = SaveFile_Open(way ? way->copy : at.Now(), !write ? "rb" : empty ? "w+b" : "r+b");
#ifdef _WIN32
    for (int i = 0; !f && errno == EACCES && !at.Nothing() && i < 50; i++)      // (somebody looks at it and lets nobody write, or read, for a moment)
        Sleep(20), f = SaveFile_Open(way ? way->copy : at.Now(), !write ? "rb" : empty ? "w+b" : "r+b");
#endif
    if (way) way->open++, way->tries = 0;
    if (!f)
    {
        if (way && way->open == 1) way->gone = true;        // (made just now, for nothing)
        return LetGo(sys, way), at.Nothing() ? kNoFile : kNoAccess;
    }
    if (write && empty) Changed(k, way.get(), way && way->grows && way->open == 1);
    std::setvbuf(f, nullptr, _IONBF, 0);
    sys.files[sys.nextFile] = {f, false, (flags & kAppend) != 0, !write || flags & kRead, write, 0, way};
    return (uint32_t)sys.nextFile++;
}
File* FileOf(K& k, uint32_t id)
{
    const auto it = k.Sys().files.find((int)id);
    return it == k.Sys().files.end() ? nullptr : &it->second;
}
uint32_t Close(K& k, C& c)
{
    File* f = FileOf(k, c.r[0]);
    if (!f) return kBadFile;
    uint32_t error = f->error;
    errno = 0;
    if (f->host && !CloseHost(f->host, f->writes, f->way.get()) && !error) error = WhatWentWrong();
    if (f->writes) k.Sys().filesChanged = k.Cycles();
    LetGo(k.Sys(), f->way);
    k.Sys().files.erase((int)c.r[0]);
    return error;
}
uint32_t Write(K& k, C& c)
{
    const uint32_t size = c.r[2];
    const void* from = size ? k.memory.At(c.r[1], size) : "";
    if (!from) return kErrorIllegalAddress;
    File* f = FileOf(k, c.r[0]);
    if (c.r[0] == 1 || c.r[0] == 2 || (f && f->console))
    {
        k.Sys().Say(std::string((const char*)from, size));
        return size;
    }
    if (!f || !f->writes) return kBadFile;
    if (!size) return 0;
    const int64_t at = Tell(f->host);
    Go(f->host, 0, SEEK_END);                               // (C wants a seek between reading and writing)
    const bool adds = f->append || at == Tell(f->host);
    if (!adds) Go(f->host, at, SEEK_SET);
    errno = 0;
    const size_t done = std::fwrite(from, 1, size, f->host);
    Changed(k, f->way.get(), adds);
    if (done == size) return size;
    f->error = WhatWentWrong();
    if (f->way) f->way->failed = true;
    std::clearerr(f->host);
    return done ? (uint32_t)done : f->error;
}
uint32_t Read(K& k, C& c)
{
    const uint32_t size = c.r[2];
    if (!size) return 0;
    void* to = k.memory.At(c.r[1], size);
    if (!to) return kErrorIllegalAddress;
    File* f = FileOf(k, c.r[0]);
    if (!f && c.r[0] > 2) return kBadFile;
    if (!f || !f->host) return 0;
    if (!f->reads) return kBadFile;
    Go(f->host, 0, SEEK_CUR);
    const size_t done = std::fread(to, 1, size, f->host);
    return done || !std::ferror(f->host) ? (uint32_t)done : kBroken;
}
int64_t Seek(K& k, uint32_t id, int64_t to, uint32_t from)
{
    File* f = FileOf(k, id);
    if (!f || !f->host) return (int64_t)(int32_t)kBadFile;
    if (from > 2 || !Go(f->host, to, from == 0 ? SEEK_SET : from == 1 ? SEEK_CUR : SEEK_END)) return (int64_t)(int32_t)kBadArgument;
    return Tell(f->host);
}
uint32_t Seek64(K& k, C& c)
{
    const int64_t at = Seek(k, c.r[0], (int64_t)((uint64_t)c.r[3] << 32 | c.r[2]), Arg(k, c, 4));
    c.r[1] = (uint32_t)((uint64_t)at >> 32);
    return (uint32_t)at;
}
uint32_t Seek32(K& k, C& c) { return (uint32_t)Seek(k, c.r[0], (int32_t)c.r[1], c.r[2]); }

// ---- what is there ----
// SceIoStat: kind and rights, attributes, size; the times stay 0, so that a run doesn't depend on the PC's clock
enum class Kind { Device, File, Folder };
bool Describe(K& k, uint32_t to, Kind kind, int64_t size)
{
    uint8_t* s = (uint8_t*)k.memory.At(to, 88);
    if (!s) return false;
    const uint32_t mode = kind == Kind::File ? 0x21B6 : kind == Kind::Folder ? 0x11FF : 0x41B6, attributes = kind == Kind::File ? 0x20 : kind == Kind::Folder ? 0x10 : 0;
    std::memset(s, 0, 88);
    std::memcpy(s, &mode, 4);
    std::memcpy(s + 4, &attributes, 4);
    std::memcpy(s + 8, &size, 8);
    return true;
}
int64_t SizeOf(const fs::path& path)
{
    std::error_code error;
    const uintmax_t size = fs::file_size(path, error);
    return error ? 0 : (int64_t)size;
}
uint32_t State(K& k, C& c)
{
    const Place at = Find(k, c.r[0]);
    if (at.path.empty() || (!at.IsFile() && !at.IsFolder())) return kNoFile;
    return Describe(k, c.r[1], at.IsFile() ? Kind::File : Kind::Folder, at.IsFile() ? SizeOf(at.Now()) : 0) ? 0 : kErrorIllegalAddress;
}
uint32_t StateByFile(K& k, C& c)
{
    File* f = FileOf(k, c.r[0]);
    if (!f && c.r[0] > 2) return kBadFile;
    int64_t size = 0;
    if (f && f->host)
    {
        const int64_t at = Tell(f->host);
        Go(f->host, 0, SEEK_END);
        size = Tell(f->host);
        Go(f->host, at, SEEK_SET);
    }
    return Describe(k, c.r[1], f && f->host ? Kind::File : Kind::Device, size) ? 0 : kErrorIllegalAddress;
}
uint32_t Sync(K& k, C& c)
{
    File* f = FileOf(k, c.r[0]);
    if (!f) return kBadFile;
    if (f->host && f->writes && !SaveFile_Flush(f->host) && !f->error) f->error = WhatWentWrong();
    if (f->way && !SettleOpen(k.Sys(), *f->way) && !f->error) f->error = kBroken;
    return std::exchange(f->error, 0);
}
uint32_t Remove(K& k, C& c)
{
    const Place at = Find(k, c.r[0]);
    if (at.path.empty() || at.Nothing()) return kNoFile;
    if (at.game) return kNoAccess;
    if (!at.IsFile()) return at.IsFolder() ? kIsFolder : kNoAccess;
    std::error_code error;
    Changed(k, nullptr);
    if (at.way) at.way->gone = true;                // (whoever writes to it goes on, and at the end nothing is left)
    if (fs::exists(at.path, error) && !IsRemoved(k.Sys(), at.path)) k.Sys().removed.push_back({at.path, k.Cycles()});
    return 0;
}
// Is something being written below this folder?
bool Busy(const K::System& sys, const fs::path& folder)
{
    return std::any_of(sys.unfinished.begin(), sys.unfinished.end(), [&](const auto& way)
    {
        const fs::path below = way->target.lexically_relative(folder);
        return !way->gone && !below.empty() && *below.begin() != "..";
    });
}
uint32_t Rename(K& k, C& c)
{
    const Place from = Find(k, c.r[0]), to = Find(k, c.r[1]);
    if (from.path.empty() || from.Nothing() || to.path.empty()) return kNoFile;
    if (from.game || to.game || from.root || to.root) return kNoAccess;
    if (!to.Nothing()) return kExists;
    if (from.IsFolder() && Busy(k.Sys(), from.path)) return kNoAccess;
    std::error_code error;
    if (!fs::is_directory(to.path.parent_path(), error)) return kNoFile;        // (also for one that is still being written: it would never find its place)
    Changed(k, nullptr);
    if (from.way)                                   // it gets its new name when it is closed; what lay there before it moves now
    {
        if (fs::exists(from.path, error) && !IsRemoved(k.Sys(), from.path))
        {
            if (!SaveFile_Rename(from.path, to.path, nullptr, 200)) return kNoAccess;
            ForgetRemoved(k.Sys(), to.path);
        }
        from.way->target = to.path;
        return 0;
    }
    // (a folder can't take the place of a file, and takes along what lies in it)
    if (from.IsFolder()) FinishRemoved(k.Sys(), from.path), FinishRemoved(k.Sys(), to.path);
    if (!SaveFile_Rename(from.path, to.path, nullptr, 200)) return kNoAccess;
    return ForgetRemoved(k.Sys(), to.path), 0;
}
uint32_t MakeFolder(K& k, C& c)
{
    const Place at = Find(k, c.r[0]);
    if (at.path.empty()) return kNoFile;
    if (at.game) return kNoAccess;
    if (!at.Nothing()) return kExists;
    std::error_code error;
    FinishRemoved(k.Sys(), at.path);
    return fs::create_directory(at.path, error) && !error ? 0 : kNoFile;
}
uint32_t RemoveFolder(K& k, C& c)
{
    const Place at = Find(k, c.r[0]);
    if (at.path.empty() || at.Nothing()) return kNoFile;
    if (at.game || at.root) return kNoAccess;
    if (!at.IsFolder()) return kNoFolder;
    std::error_code error;
    FinishRemoved(k.Sys(), at.path);
    if (!fs::is_empty(at.path, error)) return error ? kNoAccess : kNotEmpty;
    if (Busy(k.Sys(), at.path)) return kNotEmpty;
    return fs::remove(at.path, error) ? 0 : kNoAccess;
}

// ---- lists of a folder ----
uint32_t OpenFolder(K& k, C& c)
{
    const Place at = Find(k, c.r[0]);
    if (at.path.empty() || at.Nothing()) return kNoFile;
    if (!at.IsFolder()) return kNoFolder;
    K::System::Folder list;
    std::error_code error;
    for (fs::directory_iterator it(at.path, error), end; !error && it != end; it.increment(error))
    {
        std::error_code none;
        if (IsRemoved(k.Sys(), it->path()) || SaveFile_IsHelper(it->path())) continue;
        const std::u8string name = it->path().filename().u8string();
        if (it->is_regular_file(none)) list.names.push_back({std::string(name.begin(), name.end()), false, SizeOf(it->path())});
        else if (it->is_directory(none)) list.names.push_back({std::string(name.begin(), name.end()), true, 0});
    }
    for (const auto& way : k.Sys().unfinished)          // a new file that is being written lies there too, to the program
    {
        if (way->gone || way->target.parent_path() != at.path) continue;
        const std::u8string u = way->target.filename().u8string();
        const std::string name(u.begin(), u.end());
        const auto known = std::find_if(list.names.begin(), list.names.end(), [&](const auto& e) { return e.name == name; });
        if (known == list.names.end()) list.names.push_back({name, false, SizeOf(way->copy)});
        else known->size = SizeOf(way->copy);
    }
    // By name: the PC's own order isn't the same everywhere
    std::sort(list.names.begin(), list.names.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
    auto& sys = k.Sys();
    sys.folders[sys.nextFile] = std::move(list);
    return (uint32_t)sys.nextFile++;
}
uint32_t ReadFolder(K& k, C& c)
{
    const auto it = k.Sys().folders.find((int)c.r[0]);
    if (it == k.Sys().folders.end()) return kBadFile;
    uint8_t* to = (uint8_t*)k.memory.At(c.r[1], 0x160);         // SceIoDirent: a state and a name of 256 bytes
    if (!to) return kErrorIllegalAddress;
    auto& list = it->second;
    while (list.next < list.names.size() && list.names[list.next].name.size() > 255) list.next++;
    if (list.next == list.names.size()) return 0;
    const auto& entry = list.names[list.next++];
    std::memset(to, 0, 0x160);
    Describe(k, c.r[1], entry.folder ? Kind::Folder : Kind::File, entry.size);
    std::memcpy(to + 88, entry.name.data(), entry.name.size());
    return 1;
}
uint32_t CloseFolder(K& k, C& c) { return k.Sys().folders.erase((int)c.r[0]) ? 0 : kBadFile; }

uint32_t Stdin(K&, C&) { return 0; }
uint32_t Stdout(K&, C&) { return 1; }
uint32_t Stderr(K&, C&) { return 2; }

constexpr VitaNamed kFiles[] = {
    {"sceIoOpen", Open}, {"sceIoClose", Close}, {"sceIoWrite", Write}, {"sceIoRead", Read}, {"sceIoLseek", Seek64}, {"sceIoLseek32", Seek32},
    {"sceIoRemove", Remove}, {"sceIoRename", Rename}, {"sceIoGetstat", State}, {"sceIoGetstatByFd", StateByFile}, {"sceIoSyncByFd", Sync},
    {"sceIoMkdir", MakeFolder}, {"sceIoRmdir", RemoveFolder}, {"sceIoDopen", OpenFolder}, {"sceIoDread", ReadFolder}, {"sceIoDclose", CloseFolder},
    {"sceKernelGetStdin", Stdin}, {"sceKernelGetStdout", Stdout}, {"sceKernelGetStderr", Stderr},
};
}   // namespace

void VitaKernel::System::RecoverFiles()
{
    std::error_code error;
    const fs::path top(std::u8string(dataFolder.begin(), dataFolder.end()));
    std::vector<fs::path> folders{top};
    for (fs::recursive_directory_iterator it(top, error), end; !error && it != end; it.increment(error))
        if (std::error_code none; it->is_directory(none) && it->path() != CopiesFolder(*this)) folders.push_back(it->path());
    for (const fs::path& folder : folders)
        for (const SaveFileFound& found : SaveFile_RecoverFolder(folder, {}, 200))
        {
            const std::u8string name = found.save.filename().u8string(), file = found.file.filename().u8string();
            const std::string text(name.begin(), name.end());
            if (found.state == SaveFileFound::Restored) Say("[vita] the save " + text + " from last time is in its place now\n");
            else if (found.state == SaveFileFound::Waiting)
            {
                // the program reads the newer one, and each beat tries again to put it in its place
                auto way = std::make_shared<Unfinished>();
                way->target = found.save, way->copy = found.file, way->changed = true, way->tries = 1;
                unfinished.push_back(way);
                Lost(*this, "The newer " + text + " from last time still can't take its place: another program holds the old one. The game gets the newer one.");
            }
            else Say("[vita] a kept save isn't used, " + text + " has changed since: " + std::string(file.begin(), file.end()) + "\n");
        }
}
bool VitaKernel::System::Saving() const
{
    return !removed.empty() || std::any_of(unfinished.begin(), unfinished.end(), [](const auto& way) { return way->changed && way->open && !way->lasting && !way->gone; });
}
void VitaKernel::System::KeepFiles(uint64_t clock)
{
    constexpr uint64_t kSecond = 1000000ull * kCyclesPerUs;
    const SaveWriting writing;          // (all that is due now, not only each file: platform/save_gate.h)
    for (size_t i = 0; i < unfinished.size(); i++)
    {
        const std::shared_ptr<Unfinished> way = unfinished[i];
        if (way->tries)
        {
            if (Settle(*this, *way)) unfinished.erase(unfinished.begin() + (ptrdiff_t)i--);
            else if (++way->tries == 120) Lost(*this, "It isn't in its place yet: " + way->why + ". RecompArch goes on trying.");
            continue;
        }
        // when nobody has written to it for a second and it isn't a save any more, or when it has been out of date for long. (A large one costs time each time)
        std::error_code error;
        const uint64_t size = way->changed ? fs::file_size(way->copy, error) : 0, slower = error ? 0 : size / (4 << 20) * kSecond;
        // (nor when it is still shorter than the older one)
        if (way->anew && fs::file_size(way->copy, error) < fs::file_size(way->target, error) && !error) continue;
        if (way->changed && ((clock > way->changedAt + kRest && clock > way->waits + LongOpen(*way)) || clock > way->waits + LongOpen(*way) + slower)) SettleOpen(*this, *way);
    }
    std::erase_if(removed, [&](const Removed& r)
    {
        const bool anew = std::any_of(unfinished.begin(), unfinished.end(), [&](const auto& way) { return !way->gone && way->target == r.path; });
        return !anew && clock > r.at + kSecond && (Delete(r.path), true);
    });
}
void VitaKernel::System::EndFiles(bool keep, bool exited)
{
    const SaveWriting writing;          // (all files of a save, not only each: platform/save_gate.h)
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);       // (for all files together: Stop has two seconds)
    const auto wait = [&] { return (int)std::max<int64_t>(0, std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()).count() / 2); };
    for (auto& [id, f] : files)         // (all of them first: on some disks a file can't be replaced while somebody reads it)
        if (f.host) CloseHost(f.host, f.writes, f.way.get());
    files.clear();
    std::error_code error;
    for (const auto& way : unfinished)
    {
        if (!keep && !way->lasting && !way->tries) way->gone = true;
        if (!exited && way->anew && way->open) way->gone = true;            // (never closed: the older one is whole)
        if (Settle(*this, *way)) continue;
        if (SaveFile_IsHelper(way->copy))       // (kept by an earlier run, under the name RecoverFiles looks for: it stays as it is)
        {
            if (SaveFile_TakePlace(way->copy, way->target, nullptr, wait())) ForgetRemoved(*this, way->target);
            continue;
        }
        // It is whole and has no place: it stays beside the old one, and RecoverFiles puts it there at the next start
        std::string why;
        SaveFileOptions options;
        options.keep = true, options.wait_ms = wait();
        if (SaveFile_Commit(way->copy, way->target, &why, options)) ForgetRemoved(*this, way->target);
        else lostTold = false, Lost(*this, "It isn't in its place: " + why + ".");
    }
    unfinished.clear();
    if (keep)
        for (const Removed& r : removed) Delete(r.path);
    removed.clear();
    if (nextCopy > 1) fs::remove(CopiesFolder(*this), error);        // (only when it is empty)
}

std::span<const VitaNamed> VitaFiles() { return kFiles; }

bool VitaReadFile(VitaKernel& k, const std::string& name, size_t most, std::vector<uint8_t>& bytes)
{
    const Place place = Find(k, name);
    FILE* const f = place.IsFile() ? SaveFile_Open(place.Now(), "rb") : nullptr;
    if (!f) return false;
    const bool there = Go(f, 0, SEEK_END);
    const int64_t size = there ? Tell(f) : -1;
    bool all = size >= 0 && (uint64_t)size <= most && Go(f, 0, SEEK_SET);
    if (all) bytes.resize((size_t)size), all = std::fread(bytes.data(), 1, bytes.size(), f) == bytes.size();
    std::fclose(f);
    return all;
}
}   // namespace vita
