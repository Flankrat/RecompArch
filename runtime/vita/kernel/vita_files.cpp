// SPDX-License-Identifier: GPL-3.0-or-later
// A recompiled Vita program's files and folders: "ux0:data/x" lies below the player's folder for it, "app0:" is the game and stays as it is.
// Written from VitaSDK's public headers (names, numbers, structures) and from what its C library and samples expect.
//
// What the PC can't write is told to the program: nothing is kept back (no buffer of the C library's), a write that fails says so, and so
// do the next sceIoSyncByFd and sceIoClose, for programs that look only there. A save must not get lost without a word.
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <utility>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include "vita_system.h"

namespace vita
{
namespace
{
namespace fs = std::filesystem;
using K = VitaKernel;
using C = VitaCpu;
using File = K::System::File;

// 0x80010000 + errno
constexpr uint32_t kNoFile = 0x80010002, kBroken = 0x80010005, kBadFile = 0x80010009, kFull = 0x8001001C, kNoAccess = 0x8001000D, kExists = 0x80010011, kNoFolder = 0x80010014, kIsFolder = 0x80010015,
                   kBadArgument = 0x80010016, kNotEmpty = 0x8001005A;
constexpr uint32_t kRead = 1, kWrite = 2, kAppend = 0x100, kCreate = 0x200, kEmpty = 0x400, kOnlyNew = 0x800;     // SCE_O_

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
// To the disk itself, not only to the PC's memory. (Some file systems can't: that is no fault)
bool ToDisk(FILE* f)
{
#ifdef _WIN32
    return !_commit(_fileno(f)) || errno == EINVAL;
#else
    return !fsync(fileno(f)) || errno == EINVAL || errno == ENOTSUP;
#endif
}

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

struct Place
{
    fs::path path;              // empty: there is no such place
    bool game = false;          // the game's own: only to be read
    bool root = false;          // the device itself
    fs::file_type kind = fs::file_type::not_found;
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
            text += "/" + part;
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
    return out;
}
Place Find(K& k, uint32_t address) { return Find(k, k.memory.Text(address, 1024)); }
FILE* OpenHost(const fs::path& path, const char* mode)
{
#ifdef _WIN32
    wchar_t wide[4]{};
    for (int i = 0; mode[i] && i < 3; i++) wide[i] = (wchar_t)mode[i];
    return _wfopen(path.c_str(), wide);
#else
    return std::fopen(path.c_str(), mode);
#endif
}

uint32_t Open(K& k, C& c)
{
    const std::string path = k.memory.Text(c.r[0], 1024);
    const uint32_t flags = c.r[1];
    auto& sys = k.Sys();
    if (path.rfind("tty", 0) == 0)
    {
        sys.files[sys.nextFile] = {nullptr, true, false};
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
    FILE* const f = OpenHost(at.path, !write ? "rb" : at.Nothing() || flags & kEmpty ? "w+b" : "r+b");
    if (!f) return at.Nothing() ? kNoFile : kNoAccess;
    std::setvbuf(f, nullptr, _IONBF, 0);
    sys.files[sys.nextFile] = {f, false, (flags & kAppend) != 0, !write || flags & kRead, write};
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
    if (f->host && std::fclose(f->host) && !error) error = WhatWentWrong();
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
    Go(f->host, 0, f->append ? SEEK_END : SEEK_CUR);        // (C wants a seek between reading and writing)
    errno = 0;
    const size_t done = std::fwrite(from, 1, size, f->host);
    if (done == size) return size;
    f->error = WhatWentWrong();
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
    return Describe(k, c.r[1], at.IsFile() ? Kind::File : Kind::Folder, at.IsFile() ? SizeOf(at.path) : 0) ? 0 : kErrorIllegalAddress;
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
    if (f->host && f->writes && (std::fflush(f->host) || !ToDisk(f->host)) && !f->error) f->error = WhatWentWrong();
    return std::exchange(f->error, 0);
}
uint32_t Remove(K& k, C& c)
{
    const Place at = Find(k, c.r[0]);
    if (at.path.empty() || at.Nothing()) return kNoFile;
    if (at.game) return kNoAccess;
    if (!at.IsFile()) return at.IsFolder() ? kIsFolder : kNoAccess;
    std::error_code error;
    return fs::remove(at.path, error) ? 0 : kNoAccess;
}
uint32_t Rename(K& k, C& c)
{
    const Place from = Find(k, c.r[0]), to = Find(k, c.r[1]);
    if (from.path.empty() || from.Nothing() || to.path.empty()) return kNoFile;
    if (from.game || to.game || from.root || to.root) return kNoAccess;
    if (!to.Nothing()) return kExists;
    std::error_code error;
    fs::rename(from.path, to.path, error);
    return error ? kNoAccess : 0;
}
uint32_t MakeFolder(K& k, C& c)
{
    const Place at = Find(k, c.r[0]);
    if (at.path.empty()) return kNoFile;
    if (at.game) return kNoAccess;
    if (!at.Nothing()) return kExists;
    std::error_code error;
    return fs::create_directory(at.path, error) && !error ? 0 : kNoFile;
}
uint32_t RemoveFolder(K& k, C& c)
{
    const Place at = Find(k, c.r[0]);
    if (at.path.empty() || at.Nothing()) return kNoFile;
    if (at.game || at.root) return kNoAccess;
    if (!at.IsFolder()) return kNoFolder;
    std::error_code error;
    if (!fs::is_empty(at.path, error)) return error ? kNoAccess : kNotEmpty;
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
        const std::u8string name = it->path().filename().u8string();
        if (it->is_regular_file(none)) list.names.push_back({std::string(name.begin(), name.end()), false, SizeOf(it->path())});
        else if (it->is_directory(none)) list.names.push_back({std::string(name.begin(), name.end()), true, 0});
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

std::span<const VitaNamed> VitaFiles() { return kFiles; }
}   // namespace vita
