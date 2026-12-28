// SPDX-License-Identifier: GPL-3.0-or-later
#include "install.h"
#include "disc_folder.h"
#include "game_file.h"
#include "game.h"
#include "locked_games.h"
#include "releases.h"
#include "local_games.h"
#include "rom_games.h"
#include "rom_sets.h"
#include "xbox_disc.h"
#include "../platform/sha1.h"
#include "wii_key.h"
#include "xex_plain.h"
#include "file_names.h"
#include "room.h"

#include <nod.h>
#include <rc_consoles.h>
#include <rc_hash.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <new>
#include <span>
#include <vector>
#ifndef _WIN32
#include <cerrno>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

// The game ID in a disc header names folders and files here (the install folder, the game list's
// pictures and covers): letters and digits only, as every real one is, "" for anything else (a
// damaged or made-up header could name another folder or a drive)
static std::string PlainGameId(const char* id)
{
    for (int i = 0; i < 6; i++)
        if (!std::isalnum((unsigned char)id[i])) return {};
    return std::string(id, 6);
}

// Everything the installer accepts: GameCube/Wii discs in any format nod reads, Xbox and
// Xbox 360 images (.iso, .xiso), and the executable of an unpacked Xbox game (the folder it is
// in gets installed); a small console's game file, of the consoles that are shown (rom_games.h
// Rom_Endings: a hidden one's files aren't offered). (Linux's file dialog has its own list:
// platform/linux/ui.cpp)
std::vector<std::string> Install_Endings()
{
    std::vector<std::string> all = Rom_Endings();
    for (const std::string& e : LockedGame_Endings())
        if (std::find(all.begin(), all.end(), e) == all.end()) all.push_back(e);
    return all;
}
static const std::wstring kInstallImageFilterText = [] {
    std::wstring s = L"*.iso;*.gcm;*.rvz;*.wia;*.wbfs;*.ciso;*.gcz;*.nfs;*.tgc;*.xiso;default.xex;default.xbe;main.dol";
    for (const std::string& e : Install_Endings()) s += L";*." + std::wstring(e.begin(), e.end());   // (the endings are plain letters)
    return s;
}();
const wchar_t* const kInstallImageFilter = kInstallImageFilterText.c_str();

// The name in a disc header as UTF-8. It is stored in Latin-1; Japanese discs use Shift JIS instead, and of those
// only the ASCII characters survive
static std::string PlainGameTitle(const char* id, const char* title, size_t size)
{
    std::string s;
    for (size_t i = 0; i < size && title[i]; i++)
    {
        unsigned char c = (unsigned char)title[i];
        if (c < 0x80) s += (char)c;
        else if (id[3] != 'J') { s += (char)(0xC0 | c >> 6); s += (char)(0x80 | (c & 0x3F)); }
    }
    return s;
}

namespace
{
// The start of a disc that is never encrypted (header, partition table, region info); it is
// kept as disc/unencrypted.bin
constexpr size_t kClearPrefixBytes = 0x50000;

// Frees a nod handle (disc, partition or file) when it goes out of scope
struct DiscHandleReleaser
{
    void operator()(NodHandle* h) const { nod_free(h); }
};
using OwnedDiscHandle = std::unique_ptr<NodHandle, DiscHandleReleaser>;

// nod's message for the last failed call on this thread
std::string LastDiscLibraryMessage()
{
    const char* message = nod_error_message();
    return message && *message ? PlayerKey_ShownError(message) : "nod did not say why";
}

// A path as UTF-8, for messages (path::string() can throw on Windows for some names)
std::string Utf8(const fs::path& p)
{
    std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// Why an image can't be opened, for the player: what it is, if one of the small consoles knows, else
// the disc reader's own reason (asked for first: it is the last call's)
std::string WhyNotOpened(const fs::path& image)
{
    const std::string reason = LastDiscLibraryMessage(), what = Rom_Instead(image);
    return what.empty() ? reason : what;
}

// Opens a GameCube/Wii disc image with nod; null with error set if it can't be read
OwnedDiscHandle OpenDisc(const fs::path& image, std::string& error)
{
    WiiKey_Apply();   // the player's Wii common key, if given (a Wii disc can't be read without it)
    NodDiscOptions options{};        // zero: nod's defaults (partitions as stored on the disc)
    options.preloader_threads = 1;   // read ahead on one thread while the install copies
    NodHandle* h = nullptr;
#ifndef _WIN32
    // a file given as an open descriptor (/proc/self/fd/<n>: the Android app passes the file
    // the player picked this way, as it may not open the file's own path): read through a dup
    // of the descriptor itself, as nod would otherwise open the path again by its name
    if (const int handed = GameFile_Descriptor(image); handed >= 0)
    {
        int fd = dup(handed);
        if (fd < 0)
        {
            error = "no access to the file";
            return nullptr;
        }
        NodDiscStream st{};
        st.user_data = (void*)(intptr_t)fd;
        st.read_at = [](void* u, uint64_t off, void* out, size_t len) -> int64_t {
            ssize_t n;
            do n = pread((int)(intptr_t)u, out, len, (off_t)off);
            while (n < 0 && errno == EINTR);
            return n;
        };
        st.stream_len = [](void* u) -> int64_t {
            struct stat sb;
            return fstat((int)(intptr_t)u, &sb) == 0 ? (int64_t)sb.st_size : -1;
        };
        st.close = [](void* u) { close((int)(intptr_t)u); };
        if (nod_disc_open_stream(&st, &options, &h) != NOD_RESULT_OK)
        {
            error = WhyNotOpened(image);
            return nullptr;
        }
        return OwnedDiscHandle(h);
    }
#endif
    // an ordinary file: nod takes its path as UTF-8
    std::u8string u = image.u8string();
    if (nod_disc_open(std::string(u.begin(), u.end()).c_str(), &options, &h) != NOD_RESULT_OK)
    {
        error = WhyNotOpened(image);
        return nullptr;
    }
    return OwnedDiscHandle(h);
}

// Reads exactly len bytes from a nod handle (nod_read may return less per call); false on an
// error or the end of the data before len bytes
bool FillFromHandle(NodHandle* h, uint8_t* out, size_t len)
{
    for (size_t got = 0; got < len;)
    {
        int64_t r = nod_read(h, out + got, len - got);
        if (r <= 0) return false;
        got += (size_t)r;
    }
    return true;
}

// RetroAchievements' hash of the disc (rcheevos' rc_hash, the way RA identifies GameCube and
// Wii games): read from the plain image as nod gives it (encrypted Wii partitions as on the
// disc, whatever the file's format), through rc_hash's file reader callbacks. Its own open
// callback has no user data, so the disc being hashed is this thread's.
thread_local NodHandle* t_hashDisc = nullptr;

// A big-endian 32-bit value (disc headers are big-endian)
uint32_t BE32(const uint8_t* p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3];
}

bool RaHashDisc(NodHandle* disc, bool wii, std::string& hash)
{
    rc_hash_iterator_t it;
    memset(&it, 0, sizeof(it));
    it.path = "disc";
    it.callbacks.filereader.open = [](const char*) -> void* { return t_hashDisc; };
    it.callbacks.filereader.seek = [](void* h, int64_t off, int origin) { nod_seek((NodHandle*)h, off, origin); };
    it.callbacks.filereader.tell = [](void* h) -> int64_t { return nod_seek((NodHandle*)h, 0, SEEK_CUR); };
    it.callbacks.filereader.read = [](void* h, void* buf, size_t n) -> size_t {
        size_t got = 0;
        while (got < n)
        {
            int64_t r = nod_read((NodHandle*)h, (uint8_t*)buf + got, n - got);
            if (r <= 0) break;
            got += (size_t)r;
        }
        return got;
    };
    it.callbacks.filereader.close = [](void*) {};   // (the caller's handle)
    t_hashDisc = disc;
    char out[33] = {};
    bool ok = rc_hash_generate(out, wii ? RC_CONSOLE_WII : RC_CONSOLE_GAMECUBE, &it) != 0;
    t_hashDisc = nullptr;
    nod_seek(disc, 0, SEEK_SET);
    if (ok) hash = out;
    return ok;
}

// Writes a whole file; true only if every byte was written and the file closed cleanly
bool WriteFile(const fs::path& path, const void* data, size_t len)
{
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return false;
    bool written = len == 0 || fwrite(data, 1, len, f) == len;
    bool closed = fclose(f) == 0;   // (a full disk can show only here)
    return written && closed;
}

// SHA-1 of a block of memory
bool DigestMemory(const void* data, size_t len, uint8_t out[20]) { return Sha1_Hash(data, len, out); }

// One node of a partition's file system table (FST), in table order
struct PartitionNode
{
    uint32_t index;     // its node index
    bool dir;           // a folder
    uint32_t size;      // a file's size; for a folder the index just past its last child
    std::string name;   // as stored on the disc (empty for the root)
};

// nod_partition_iterate_fst callback: records every node, visiting them all in order
uint32_t CollectFstEntry(uint32_t index, NodNodeKind kind, const char* name, uint32_t size, void* user)
{
    auto& entries = *static_cast<std::vector<PartitionNode>*>(user);
    entries.push_back({ index, kind == NOD_NODE_KIND_DIRECTORY, size, name ? name : "" });
    return index + 1;   // the next node, so folders are entered rather than skipped
}

// The whole FST of a partition
std::vector<PartitionNode> ReadFst(NodHandle* partition)
{
    std::vector<PartitionNode> fst;
    nod_partition_iterate_fst(partition, CollectFstEntry, &fst);
    return fst;
}

// The disc's file names become files below the install folder (Install_Run, Install_DiffIso):
// each must be one plain name (file_names.h). A disc image from the internet, or a mod's
// whole-disc patch, could otherwise name "..", a separator or a drive and write files
// anywhere. Real discs never do. Every entry but the root (index 0, no name); false with
// error naming the first bad one.
bool FstNamesOk(const std::vector<PartitionNode>& fst, std::string& error)
{
    for (const PartitionNode& e : fst)
        if (e.index != 0 && !FileName_IsPlain(e.name))
        {
            error = "a file on the disc image has a name that is not usable on this computer: \"" + e.name + "\"";
            return false;
        }
    return true;
}

// Removes a folder (an unfinished install) when it goes out of scope, however the install
// ends; once the folder was renamed into place there is nothing left to remove
struct RemoveOnExit
{
    fs::path path;
    ~RemoveOnExit()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

// Replaces dest with the finished install in tmp. An existing dest is moved to <dest>.old
// first and only deleted once tmp is in place, so a failure keeps the previous install.
bool CommitInstall(const fs::path& tmp, const fs::path& dest, std::string& error)
{
    std::error_code ec;
    fs::create_directories(dest.parent_path(), ec);
    fs::path old = dest;
    old += ".old";
    bool movedOld = false;
    if (fs::exists(dest, ec))
    {
        fs::remove_all(old, ec);   // a leftover from an earlier attempt
        fs::rename(dest, old, ec);
        if (ec)
        {
            error = "could not rename the earlier install " + Utf8(dest) + " aside: " + ec.message();
            return false;
        }
        movedOld = true;
    }
    fs::rename(tmp, dest, ec);
    if (ec)
    {
        error = "could not move " + Utf8(tmp) + " into place as " + Utf8(dest) + ": " + ec.message();
        if (movedOld)
        {
            std::error_code restore;
            fs::rename(old, dest, restore);   // put the previous install back
        }
        return false;
    }
    fs::remove_all(old, ec);   // the previous install is no longer needed
    return true;
}

// Returns <dest>.partial, the working folder of an install.
// Anything already in that folder is deleted first, when it exists from an earlier install that
// stopped part-way; the caller guards the folder with RemoveOnExit.
fs::path PartialDir(const fs::path& dest)
{
    fs::path tmp = dest;
    tmp += ".partial";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    return tmp;
}

const char* CoreOf(XboxConsole c) { return c == XboxConsole::Xbox360 ? "core_x360" : "core_xbox"; }
const char* ConsoleName(XboxConsole c) { return c == XboxConsole::Xbox360 ? "Xbox 360" : "Xbox"; }

// A small console's game file (rom_games.h): copied as it is, plus kReleaseMarker
// Everything a small console's game keeps (saves, code, log) lies beside games/<Name>/game/, so two games must never
// be in one <Name>: another version of a game has the same title, and whoever chose the folder may have looked
// before the other one was installed. A folder that holds another game: this one gets <Name>_<ID>.
fs::path OwnRomFolder(const fs::path& dest, const std::string& id)
{
    const fs::path all = dest.parent_path(), folder = all.parent_path();
    std::error_code ec;
    if (all.filename() != "game" || fs::exists(dest / kReleaseMarker, ec)) return dest;   // (a reinstall stays where it is)
    for (const auto& e : fs::directory_iterator(all, ec))
        if (const std::string other = Release_InstalledId(e.path()); !other.empty() && other != id)
        {
            fs::path own = folder;
            own += "_" + id;
            return own / "game" / id;
        }
    return dest;
}

InstallResult InstallRom(const fs::path& file, fs::path& dest, InstallProgress& progress, std::string& error)
{
    RomInfo rom;
    std::vector<uint8_t> contents;
    RomSet set;   // (a disc's or a game folder's files)
    const bool locked = LockedGame_Is(file);   // (made readable while it is installed)
    // (a file of gigabytes takes a while to read through: the bar runs once for that and once for the copy)
    std::error_code sizeError;
    if (const uint64_t whole = fs::file_size(file, sizeError); !locked && !sizeError) progress.total = whole;
    progress.done = 0;
    if (locked ? !LockedGame_Read(file, 0, rom, error) : !Rom_Read(file, rom, error, &contents, &set, &progress.done, &progress.cancel))
        return progress.cancel ? InstallResult::Canceled : InstallResult::OpenFailed;
    if (const InstallAnswers& chosen = progress.answers; locked && chosen.title)
    {
        // (a disc with several games: each is a game of its own, so the ID the folder was chosen by isn't this one's)
        const std::string disc = rom.id;
        if (!LockedGame_Read(file, chosen.title, rom, error)) return InstallResult::OpenFailed;
        if (Utf8(dest.filename()) == disc) dest.replace_filename(rom.id);
        if (!chosen.titleName.empty()) rom.title = chosen.titleName;
    }
    const bool one = !locked && set.files.empty();
    progress.note = set.note;
    // (a reinstall: the game there has its own saves and code, which another game's file mustn't get)
    if (const std::string there = Utf8(dest.filename());
        Rom_IsId(there) && there != rom.id && (!locked || progress.answers.title || !LockedGame_FindTitle(file, there, PartialDir(dest), rom, progress, error)))
    {
        if (progress.cancel) return InstallResult::Canceled;
        if (locked && !progress.answers.title && !error.empty()) return InstallResult::OpenFailed;   // (a key it needs to look at the disc's games)
        error = "this file is another game, or another version of this one: install it as a new game instead";
        return InstallResult::WrongVersion;
    }
    dest = OwnRomFolder(dest, rom.id);
    std::error_code ec;
    // (a large file isn't kept in memory: it is copied in pieces, and checked again on the way)
    const uint64_t size = locked ? 0 : !one ? set.Bytes() : contents.empty() ? fs::file_size(file, ec) : contents.size();
    if (!one && !locked && !Install_RoomFor(dest, size, error)) return size > kInstallMaxBytes ? InstallResult::OpenFailed : InstallResult::WriteFailed;
    progress.total = size;
    progress.done = 0;
    const fs::path tmp = PartialDir(dest);
    RemoveOnExit cleanup{ tmp };
    fs::create_directories(tmp / "disc", ec);
    if (const fs::space_info room = fs::space(tmp, ec); one && contents.empty() && !ec && room.available < size)
    {
        error = std::format("there isn't enough room for this game: it needs {} MB, and {} MB are free on that disk", (size >> 20) + 1, room.available >> 20);
        return InstallResult::WriteFailed;
    }
    std::string marker = Rom_MarkerText(rom);
    if (locked)
    {
        if (!LockedGame_Unlock(file, rom, tmp, marker, progress, error))
            return progress.cancel ? InstallResult::Canceled
                   : error.rfind("writing", 0) == 0 || error.rfind("cannot write", 0) == 0 ? InstallResult::WriteFailed : InstallResult::OpenFailed;
    }
    else if (one ? contents.empty() && !Rom_Copy(file, tmp / kRetroGameFile, rom.id, &progress.done, &progress.cancel, error)
            : !RomSet_Copy(set, tmp, marker, &progress.done, &progress.cancel, error))
        return progress.cancel ? InstallResult::Canceled : error.rfind("writing", 0) == 0 ? InstallResult::WriteFailed : InstallResult::OpenFailed;
    if (one && contents.empty()) marker += Rom_CheckedLine(tmp / kRetroGameFile) + "\n";   // (Rom_Copy has just checked it)
    const std::u8string source = fs::absolute(file, ec).u8string();
    if ((!contents.empty() && !WriteFile(tmp / kRetroGameFile, contents.data(), contents.size())) ||
        !WriteFile(tmp / kReleaseMarker, marker.data(), marker.size()) ||
        !WriteFile(tmp / "disc" / "source_image.txt", source.data(), source.size()))
    {
        error = "writing into " + Utf8(tmp) + " failed";
        return InstallResult::WriteFailed;
    }
    progress.done = locked ? progress.total.load() : size;
    return CommitInstall(tmp, dest, error) ? InstallResult::Ok : InstallResult::WriteFailed;
}

// An Xbox / Xbox 360 game (xbox_disc.h): its files as on the disc, plus kReleaseMarker
InstallResult InstallXbox(const fs::path& image, const fs::path& dest, InstallProgress& progress, std::string& error)
{
    XboxTitle t;
    if (!XboxDisc_ReadTitle(image, t, error)) return InstallResult::OpenFailed;
    const GameRelease* rel = Release_FindTitle(CoreOf(t.console), t.titleId);
    if (!rel)
    {
        // (Xbox games can't be tried like GameCube and Wii ones: only these have a program)
        std::string xbox = Game_XboxList();
        error = std::string("this is ") + ConsoleName(t.console) + " title " + XboxDisc_TitleHex(t.titleId) +
                ", and RecompArch does not support it: " +
                (xbox.empty() ? std::string("this build includes no Xbox games") : "the supported Xbox games are " + xbox);
        return InstallResult::NotSupported;
    }
    if (rel->titleId == 0)
        fprintf(stderr, "note: the recipe of %s %s lists no title ID yet; taking title %s to be that game\n", rel->gameId, rel->name,
                XboxDisc_TitleHex(t.titleId).c_str());
    // an encrypted Xbox 360 program is stored decrypted, with the player's key (xex_plain.h):
    // asked for before anything is copied
    KeyBytes key;
    if (t.encrypted && !PlayerKey_Load(PlayerKey::Xbox360, key))
    {
        error = Xex_KeyNeeded();
        return InstallResult::OpenFailed;
    }
    // the files go to <dest>.partial first, which is removed again however this ends
    fs::path tmp = PartialDir(dest);
    RemoveOnExit cleanup{ tmp };
    std::error_code ec;
    fs::create_directories(tmp, ec);
    if (ec)
    {
        error = "could not create the folder " + Utf8(tmp) + ": " + ec.message();
        return InstallResult::WriteFailed;
    }
    bool canceled = false;
    if (!XboxDisc_Extract(image, tmp, progress, error, canceled))
        return canceled ? InstallResult::Canceled
                        : error.rfind("cannot write", 0) == 0 || error.rfind("cannot create", 0) == 0 ? InstallResult::WriteFailed
                                                                                                      : InstallResult::OpenFailed;
    if (t.encrypted)
    {
        std::string note;
        const bool ok = Xex_DecryptInstall(tmp, key, error, &note);
        PlayerKey_Wipe(key.data(), key.size());
        if (!note.empty()) fprintf(stderr, "note: %s\n", note.c_str());
        if (!ok) return InstallResult::OpenFailed;
    }
    // which release this is (Release_InstalledId), and the title ID the disc had
    std::string marker = std::string(rel->gameId) + "\n" + XboxDisc_TitleHex(t.titleId) + "\n";
    if (!WriteFile(tmp / kReleaseMarker, marker.data(), marker.size()))
    {
        error = "writing into " + Utf8(tmp) + " failed";
        return InstallResult::WriteFailed;
    }
    return CommitInstall(tmp, dest, error) ? InstallResult::Ok : InstallResult::WriteFailed;
}
}   // namespace

std::string Install_GameId(const fs::path& image) { return Install_GameId(image, nullptr, nullptr); }

std::string Install_GameId(const fs::path& image, std::atomic<uint64_t>* done, const std::atomic<bool>* cancel)
{
    if (LockedGame_Is(image))
    {
        RomInfo rom;
        std::string why;
        return LockedGame_Read(image, 0, rom, why) ? rom.id : std::string();
    }
    if (Rom_IsFile(image))
    {
        RomInfo rom;
        std::string why;
        return Rom_Read(image, rom, why, nullptr, nullptr, done, cancel) ? rom.id : std::string();
    }
    if (const std::vector<uint8_t> boot = disc_folder::Header(image); !boot.empty()) return PlainGameId((const char*)boot.data());
    std::string error;
    if (XboxDisc_Is(image))
    {
        // the release ID of a supported game (its install folder), else the title ID
        XboxTitle t;
        if (!XboxDisc_ReadTitle(image, t, error)) return {};
        const GameRelease* r = Release_FindTitle(CoreOf(t.console), t.titleId);
        return r ? r->gameId : XboxDisc_TitleHex(t.titleId);
    }
    // a GameCube/Wii image: the game ID in its disc header
    OwnedDiscHandle disc{ OpenDisc(image, error) };
    NodDiscHeader h;
    if (!disc || nod_disc_header(disc.get(), &h) != NOD_RESULT_OK) return {};
    return PlainGameId(h.game_id);
}

std::string Install_NeedsKey(const fs::path& image, std::string& id, std::string& title)
{
    id.clear();
    title.clear();
    // each reader says itself when a key is what is missing. (Not an Xbox 360 disc: its program's header, with the
    // title ID, is never encrypted, so its ID is always there, and the key is asked for when it is installed)
    std::string error;
    RomInfo rom;
    PlayerKey which;
    // (the PlayStation 3's, Vita's, Wii U's, 3DS's and PSP's encrypted games: their ID and name can be read without it)
    if (LockedGame_Is(image))
    {
        if (!LockedGame_NeedsKey(image, which) || PlayerKey_Have(which)) return {};
        if (LockedGame_Read(image, 0, rom, error)) id = rom.id, title = rom.title;
        // (the console's name as its row has it: the lists put the game under it. The key's own is a short one, "PS3")
        const RomConsole* row = RomConsole_OfId(id);
        return row ? row->name : PlayerKey_Info(which).console;
    }
    if (Rom_IsFile(image) ? Rom_Look(image, rom, error) : XboxDisc_Is(image) || OpenDisc(image, error)) return {};
    // (with the key there, a game that still asks for one needs another that can't be given)
    if (!PlayerKey_IsMissingError(error, &which) || PlayerKey_Have(which)) return {};
    if (which != PlayerKey::Wii)
        title = rom.title;
    else if (uint8_t h[kWiiHeaderBytes]; GameFile_WiiHeader(image, h))
    {
        id = PlainGameId((const char*)h);
        title = PlainGameTitle((const char*)h, (const char*)h + 0x20, 0x40);
    }
    return PlayerKey_Info(which).console;
}

std::string Install_OpenError(const fs::path& image)
{
    if (LockedGame_Is(image))
    {
        RomInfo rom;
        std::string why;
        return LockedGame_Read(image, 0, rom, why) ? std::string() : why;
    }
    if (Rom_IsFile(image))
    {
        RomInfo rom;
        std::string why;
        return Rom_Look(image, rom, why) ? std::string() : why;
    }
    std::string error;
    if (disc_folder::Folder folder; disc_folder::Is(image)) return disc_folder::Open(image, folder, error) ? std::string() : error;
    OwnedDiscHandle disc = OpenDisc(image, error);
    return disc ? "" : (error.empty() ? "the image could not be opened" : error);
}

std::string Install_GameTitle(const fs::path& image)
{
    if (LockedGame_Is(image))
    {
        RomInfo rom;
        std::string why;
        return LockedGame_Read(image, 0, rom, why) ? rom.title : std::string();
    }
    if (Rom_IsFile(image))
    {
        RomInfo rom;
        std::string why;
        return Rom_Look(image, rom, why) ? rom.title : std::string();
    }
    if (const std::vector<uint8_t> boot = disc_folder::Header(image); !boot.empty()) return PlainGameTitle((const char*)boot.data(), (const char*)&boot[0x20], 0x60);
    if (XboxDisc_Is(image)) return {};
    std::string error;
    OwnedDiscHandle disc = OpenDisc(image, error);
    NodDiscHeader h;
    if (!disc || nod_disc_header(disc.get(), &h) != NOD_RESULT_OK) return {};
    return PlainGameTitle(h.game_id, h.game_title, sizeof(h.game_title));
}

bool Install_ReadDiscFile(const fs::path& image, const std::string& name, std::vector<uint8_t>& out, size_t maxSize)
{
    if (disc_folder::Is(image))
    {
        std::error_code ec;
        const fs::path root = fs::absolute(image, ec).lexically_normal().parent_path().parent_path();
        return FileName_IsPlain(name) && disc_folder::Read(root / "files" / name, maxSize, out) && !out.empty();
    }
    if (XboxDisc_Is(image) || LockedGame_Is(image) || Rom_IsFile(image)) return false;
    std::string error;
    OwnedDiscHandle disc = OpenDisc(image, error);
    if (!disc) return false;
    NodHandle* barePartitionHandle = nullptr;
    if (nod_disc_open_partition_kind(disc.get(), NOD_PARTITION_KIND_DATA, nullptr, &barePartitionHandle) != NOD_RESULT_OK) return false;
    OwnedDiscHandle part(barePartitionHandle);
    std::vector<PartitionNode> fst = ReadFst(part.get());
    // the root folder's files: those before the first folder's end that no folder holds
    uint32_t skipTo = 0;
    for (const PartitionNode& e : fst)
    {
        if (e.index == 0 || e.index < skipTo) continue;   // (the root itself; inside a folder)
        if (e.dir) { skipTo = e.size; continue; }         // a folder: its contents end at index size
        if (e.name != name) continue;
        if (e.size > maxSize) return false;
        NodHandle* bareFileHandle = nullptr;
        if (nod_partition_open_file(part.get(), e.index, &bareFileHandle) != NOD_RESULT_OK) return false;
        OwnedDiscHandle file(bareFileHandle);
        out.resize(e.size);
        return FillFromHandle(file.get(), out.data(), out.size());
    }
    return false;
}

namespace
{
// Whether main.dol is the one that the release's code was recompiled from. Another revision of the disc goes into an install of its own (anyGame):
// dest, variantGameId and revision are set then. rel: null for a game that no recipe knows. false with error: it can't be installed
bool EditionOf(const GameRelease* rel, const std::string& gameId, int rev, const void* dol, size_t dolSize, bool anyGame, fs::path& dest,
               fs::path* installedTo, std::string& variantGameId, int& revision, std::string& error)
{
    const KnownFile* dolEntry = nullptr;
    if (rel)
        for (const KnownFile& k : std::span(rel->files, rel->fileCount))
            if (strcmp(k.path, "sys/main.dol") == 0)
            {
                dolEntry = &k;
                break;
            }
    std::string dolSha1;
    uint8_t digest[20];
    if (DigestMemory(dol, dolSize, digest))
        for (uint8_t b : digest) dolSha1 += std::format("{:02x}", b);
    if (!rel)
        fprintf(stderr, "note: %s is not supported so far; installing it anyway for tools/new_game.py (SHA-1 of main.dol: %s)\n",
                gameId.c_str(), dolSha1.c_str());
    else if (rel->fileCount == 0)
        fprintf(stderr, "note: no file list exists for %s %s yet, so main.dol (SHA-1 %s) goes unchecked\n", rel->gameId,
                rel->name, dolSha1.c_str());
    else if (!dolEntry || dolSha1 != dolEntry->sha1)
    {
        // another revision of the disc: the revision number is byte 7 of the header
        fs::path variant = anyGame ? LocalGames_VariantDir(*rel, rev) : fs::path();
        if (variant.empty())
        {
            error = std::string("wrong edition of the game, possibly another release or revision: its main.dol "
                                  "comes from a different build than the edition this program was compiled for (")
                    + rel->name + ")";
            return false;
        }
        fprintf(stderr, "note: %s revision %d differs from the supported %s release; it gets a separate install in %s\n",
                gameId.c_str(), rev, rel->name, Utf8(variant).c_str());
        dest = variant;
        variantGameId = gameId;
        revision = rev;
        if (installedTo) *installedTo = dest;
    }
    return true;
}

// A GameCube or Wii game that is a folder already (disc_folder.h): the same install as from its image
InstallResult InstallDiscFolder(const fs::path& file, fs::path dest, InstallProgress& progress, std::string& error, bool anyGame, fs::path* installedTo)
{
    disc_folder::Folder game;
    if (!disc_folder::Open(file, game, error)) return InstallResult::OpenFailed;
    const std::string gameId = PlainGameId((const char*)game.boot.data());
    if (gameId.empty())
    {
        error = "the game's header (sys/boot.bin) has no usable game ID";
        return InstallResult::OpenFailed;
    }
    const GameRelease* rel = Release_Find(gameId);
    if (!rel && !anyGame)
    {
        error = "game ID " + gameId + " is not among the games this build supports, which are: " + Game_SupportedList();
        return InstallResult::NotSupported;
    }
    std::string variantGameId;
    int revision = -1;
    if (!EditionOf(rel, gameId, game.boot[7], game.dol.data(), game.dol.size(), anyGame, dest, installedTo, variantGameId, revision, error)) return InstallResult::WrongVersion;
    uint64_t total = 0;
    for (const auto& f : game.files) total += f.size;
    if (!Install_RoomFor(dest, total, error)) return total > kInstallMaxBytes ? InstallResult::OpenFailed : InstallResult::WriteFailed;
    progress.total = total;
    progress.done = 0;
    const fs::path tmp = PartialDir(dest);
    RemoveOnExit cleanup{ tmp };
    std::error_code ec;
    const auto place = [&](const std::string& to) { return tmp / "files" / fs::path(std::u8string(to.begin(), to.end())); };
    for (const char* sub : { "sys", "disc", "files" })
        if (!ec) fs::create_directories(tmp / sub, ec);
    for (const std::string& f : game.folders)
        if (!ec) fs::create_directories(place(f), ec);
    if (ec)
    {
        error = "could not create the folder " + Utf8(tmp) + ": " + ec.message();
        return InstallResult::WriteFailed;
    }
    const std::vector<uint8_t> raw = disc_folder::Start(game, kClearPrefixBytes);
    const auto write = [&](const fs::path& to, const std::vector<uint8_t>& b, size_t from = 0, size_t size = SIZE_MAX) {
        return WriteFile(tmp / to, b.data() + from, std::min(size, b.size() - from));
    };
    bool ok = write("sys/boot.bin", game.boot) && write("sys/bi2.bin", game.bi2) && write("sys/apploader.img", game.apploader) && write("sys/main.dol", game.dol) &&
              write("sys/fst.bin", game.fst) && write("disc/header.bin", raw, 0, 0x100) && write("disc/region.bin", raw, 0x4E000, 0x20) && write("disc/unencrypted.bin", raw);
    for (const char* own : { "ticket.bin", "tmd.bin", "cert.bin", "h3.bin" })   // (a Wii disc's, if whoever unpacked it kept them)
        if (std::vector<uint8_t> b; ok && disc_folder::Read(game.root / own, 4u << 20, b)) ok = write(own, b);
    if (!ok)
    {
        error = "writing into " + Utf8(tmp) + " failed";
        return InstallResult::WriteFailed;
    }
    std::vector<uint8_t> buf(1 << 20);
    for (const auto& f : game.files)
    {
        std::ifstream in(f.from, std::ios::binary);
        std::ofstream out(place(f.to), std::ios::binary | std::ios::trunc);
        for (uint64_t left = f.size; left > 0;)
        {
            const size_t n = (size_t)std::min<uint64_t>(left, buf.size());
            if (!in.read((char*)buf.data(), (std::streamsize)n))
            {
                error = "reading files/" + f.to + " failed";
                return InstallResult::OpenFailed;
            }
            if (!out.write((const char*)buf.data(), (std::streamsize)n)) break;
            left -= n;
            progress.done += n;
            if (progress.cancel) return InstallResult::Canceled;
        }
        out.close();
        if (!out)
        {
            error = "writing files/" + f.to + " failed (the drive may be out of space)";
            return InstallResult::WriteFailed;
        }
    }
    if (!variantGameId.empty() && !LocalGames_MarkVariant(tmp, variantGameId, revision))
    {
        error = "writing " + Utf8(tmp / kReleaseMarker) + " failed";
        return InstallResult::WriteFailed;
    }
    return CommitInstall(tmp, dest, error) ? InstallResult::Ok : InstallResult::WriteFailed;
}
}   // namespace

InstallResult Install_Run(const fs::path& image, const fs::path& destIn, InstallProgress& progress, std::string& error,
                          bool anyGame, fs::path* installedTo)
{
    // 1. where to install (another revision may move it below); Xbox games go their own way
    fs::path dest = destIn;
    if (installedTo) *installedTo = dest;
    if (XboxDisc_Is(image)) return InstallXbox(image, dest, progress, error);
    if (LockedGame_Is(image) || Rom_IsFile(image))
    {
        const InstallResult r = InstallRom(image, dest, progress, error);
        if (installedTo) *installedTo = dest;
        return r;
    }
    if (disc_folder::Is(image)) return InstallDiscFolder(image, dest, progress, error, anyGame, installedTo);

    // 2. the disc and its header: which game is it?
    OwnedDiscHandle disc = OpenDisc(image, error);
    if (!disc) return InstallResult::OpenFailed;
    NodDiscHeader header;
    if (nod_disc_header(disc.get(), &header) != NOD_RESULT_OK)
    {
        error = WhyNotOpened(image);
        return InstallResult::OpenFailed;
    }
    const std::string gameId = PlainGameId(header.game_id);
    if (gameId.empty())
    {
        error = "the disc's header has no usable game ID (a damaged image?)";
        return InstallResult::OpenFailed;
    }
    const GameRelease* rel = Release_Find(gameId);
    if (!rel && !anyGame)
    {
        error = "game ID " + gameId + " is not among the games this build supports, which are: " + Game_SupportedList();
        return InstallResult::NotSupported;
    }

    // 3. the unencrypted start of the raw disc (header, region info), kept as it is
    std::vector<uint8_t> raw(kClearPrefixBytes);
    if (nod_seek(disc.get(), 0, SEEK_SET) != 0 || !FillFromHandle(disc.get(), raw.data(), raw.size()))
    {
        error = "reading the start of the disc failed: " + LastDiscLibraryMessage();
        return InstallResult::OpenFailed;
    }

    // 4. the data partition (the game itself) and its system files
    NodHandle* barePartitionHandle = nullptr;
    if (nod_disc_open_partition_kind(disc.get(), NOD_PARTITION_KIND_DATA, nullptr, &barePartitionHandle) != NOD_RESULT_OK)
    {
        error = "the game partition of the disc could not be opened: " + LastDiscLibraryMessage();
        return InstallResult::OpenFailed;
    }
    OwnedDiscHandle part(barePartitionHandle);
    NodPartitionMeta meta{};
    if (nod_partition_meta(part.get(), &meta) != NOD_RESULT_OK)
    {
        error = "the game partition's system files could not be read: " + LastDiscLibraryMessage();
        return InstallResult::OpenFailed;
    }
    if (!meta.raw_dol.data)
    {
        error = "the game partition's system files could not be read: main.dol is missing";
        return InstallResult::OpenFailed;
    }

    // 5. is main.dol the one the release's code was recompiled from?
    std::string variantGameId;   // set when installing another revision as a game of its own
    int revision = -1;
    if (!EditionOf(rel, gameId, raw[7], meta.raw_dol.data, meta.raw_dol.size, anyGame, dest, installedTo, variantGameId, revision, error)) return InstallResult::WrongVersion;

    // 6. the file table: every name must be a plain file name, and the total size is known
    std::vector<PartitionNode> fst = ReadFst(part.get());
    if (!FstNamesOk(fst, error)) return InstallResult::OpenFailed;
    uint64_t total = 0;
    for (const PartitionNode& e : fst)
        if (!e.dir) total += e.size;
    if (!Install_RoomFor(dest, total, error))
        return total > kInstallMaxBytes ? InstallResult::OpenFailed : InstallResult::WriteFailed;
    progress.total = total;
    progress.done = 0;

    // 7. write into <dest>.partial, which is removed again however this ends
    fs::path tmp = PartialDir(dest);
    RemoveOnExit cleanup{ tmp };
    std::error_code ec;
    for (const char* sub : { "sys", "disc", "files" })
    {
        fs::create_directories(tmp / sub, ec);
        if (ec)
        {
            error = "could not create the folder " + Utf8(tmp) + ": " + ec.message();
            return InstallResult::WriteFailed;
        }
    }

    // 8. the system files nod gives, and the raw disc's unencrypted parts
    bool ok = true;
    auto writeBlob = [&](const fs::path& path, const NodBlob& blob) {
        if (blob.data) ok &= WriteFile(path, blob.data, blob.size);   // (a GameCube disc has no ticket etc.)
    };
    writeBlob(tmp / "sys" / "boot.bin", meta.raw_boot);
    writeBlob(tmp / "sys" / "bi2.bin", meta.raw_bi2);
    writeBlob(tmp / "sys" / "apploader.img", meta.raw_apploader);
    writeBlob(tmp / "sys" / "main.dol", meta.raw_dol);
    writeBlob(tmp / "sys" / "fst.bin", meta.raw_fst);
    writeBlob(tmp / "ticket.bin", meta.raw_ticket);
    writeBlob(tmp / "tmd.bin", meta.raw_tmd);
    writeBlob(tmp / "cert.bin", meta.raw_cert_chain);
    writeBlob(tmp / "h3.bin", meta.raw_h3_table);
    ok &= WriteFile(tmp / "disc" / "header.bin", raw.data(), 0x100);
    ok &= WriteFile(tmp / "disc" / "region.bin", raw.data() + 0x4E000, 0x20);
    ok &= WriteFile(tmp / "disc" / "unencrypted.bin", raw.data(), raw.size());
    std::u8string source = fs::absolute(image, ec).u8string();   // for whole-image patch mods
    ok &= WriteFile(tmp / "disc" / "source_image.txt", source.data(), source.size());
    std::string raHash;
    if (RaHashDisc(disc.get(), BE32(header.wii_magic) == 0x5D1C9EA3, raHash))
        ok &= WriteFile(tmp / "disc" / "ra_hash.txt", raHash.data(), raHash.size());
    if (!ok)
    {
        error = "writing into " + Utf8(tmp) + " failed";
        return InstallResult::WriteFailed;
    }

    // 9. the partition's files, in table order. A folder's children follow it up to the
    // index in its size, so a stack of (end index, folder) gives each entry's folder.
    std::vector<std::pair<uint32_t, fs::path>> dirs = { { UINT32_MAX, tmp / "files" } };
    std::vector<uint8_t> buf(1 << 20);   // copied 1 MiB at a time
    for (const PartitionNode& e : fst)
    {
        if (e.index == 0) continue;   // the root: tmp/files itself
        while (e.index >= dirs.back().first) dirs.pop_back();
        fs::path path = dirs.back().second / fs::path(std::u8string(e.name.begin(), e.name.end()));
        if (e.dir)
        {
            fs::create_directories(path, ec);
            dirs.push_back({ e.size, path });
            continue;
        }
        if (progress.cancel) return InstallResult::Canceled;
        NodHandle* bareFileHandle = nullptr;
        if (nod_partition_open_file(part.get(), e.index, &bareFileHandle) != NOD_RESULT_OK)
        {
            error = "could not open the disc file " + e.name + ": " + LastDiscLibraryMessage();
            return InstallResult::OpenFailed;
        }
        OwnedDiscHandle file(bareFileHandle);
        FILE* out = _wfopen(path.c_str(), L"wb");
        if (!out)
        {
            error = "could not create the file " + Utf8(path);
            return InstallResult::WriteFailed;
        }
        std::string diskFull = "writing " + Utf8(path) + " failed (the drive may be out of space)";
        for (uint64_t left = e.size; left > 0;)
        {
            size_t n = (size_t)std::min<uint64_t>(left, buf.size());
            if (!FillFromHandle(file.get(), buf.data(), n))
            {
                fclose(out);
                error = "reading the disc file " + e.name + " failed: " + LastDiscLibraryMessage();
                return InstallResult::OpenFailed;
            }
            if (fwrite(buf.data(), 1, n, out) != n)
            {
                fclose(out);
                error = diskFull;
                return InstallResult::WriteFailed;
            }
            left -= n;
            progress.done += n;
            if (progress.cancel)
            {
                fclose(out);
                return InstallResult::Canceled;
            }
        }
        if (fclose(out) != 0)
        {
            error = diskFull;
            return InstallResult::WriteFailed;
        }
    }

    // 10. another revision is marked as its own game before it is moved into place
    if (!variantGameId.empty() && !LocalGames_MarkVariant(tmp, variantGameId, revision))
    {
        error = "writing " + Utf8(tmp / kReleaseMarker) + " failed";
        return InstallResult::WriteFailed;
    }

    // 11. replace dest with the finished copy
    fs::create_directories(dest.parent_path(), ec);
    return CommitInstall(tmp, dest, error) ? InstallResult::Ok : InstallResult::WriteFailed;
}

// ---------------------------------------------------------------- patches for the whole image

bool Install_RaHash(const fs::path& image, std::string& hash, std::string& error)
{
    OwnedDiscHandle disc = OpenDisc(image, error);
    if (!disc) return false;
    NodDiscHeader header;
    if (nod_disc_header(disc.get(), &header) != NOD_RESULT_OK)
    {
        error = LastDiscLibraryMessage();
        return false;
    }
    bool wii = BE32(header.wii_magic) == 0x5D1C9EA3;
    if (RaHashDisc(disc.get(), wii, hash)) return true;
    error = "no RetroAchievements hash: reading the disc failed";
    return false;
}

fs::path Install_SourceImage(const fs::path& installDir)
{
    // the path Install_Run (or Install_SetSourceImage) wrote, as UTF-8
    std::ifstream f(installDir / "disc" / "source_image.txt", std::ios::binary);
    std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    if (s.empty()) return {};
    fs::path image(std::u8string(s.begin(), s.end()));
    std::error_code ec;
    return fs::is_regular_file(image, ec) ? image : fs::path();   // (empty when moved or deleted)
}

bool Install_SetSourceImage(const fs::path& installDir, const fs::path& image)
{
    std::error_code ec;
    fs::create_directories(installDir / "disc", ec);
    std::u8string p = fs::absolute(image, ec).u8string();
    return WriteFile(installDir / "disc" / "source_image.txt", p.data(), p.size());
}

uint64_t Install_DiscSize(const fs::path& image)
{
    std::string error;
    const auto disc = OpenDisc(image, error);
    return disc ? nod_disc_size(disc.get()) : 0;   // the plain image's size, whatever the format
}

bool Install_IsPlainIso(const fs::path& image)
{
    std::u8string u = image.extension().u8string();   // (not string(): see IsGameFile, ui/library.cpp)
    std::string ext(u.begin(), u.end());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)tolower(c); });
    std::error_code ec;
    // an NKit or scrubbed .iso is smaller than the disc, so the size tells them apart
    return (ext == ".iso" || ext == ".gcm") && fs::file_size(image, ec) == Install_DiscSize(image) && !ec;
}

bool Install_ReadIsoInto(const fs::path& image, uint8_t* out, uint64_t size, std::string& error, std::atomic<bool>* cancel)
{
    OwnedDiscHandle disc = OpenDisc(image, error);
    if (!disc) return false;
    if (nod_disc_size(disc.get()) != size)
    {
        error = "the disc image is no longer the same size";
        return false;
    }
    if (nod_seek(disc.get(), 0, 0) != 0)
    {
        error = LastDiscLibraryMessage();
        return false;
    }
    for (uint64_t at = 0; at < size;)
    {
        size_t n = (size_t)std::min<uint64_t>(size - at, 8 << 20);
        if (!FillFromHandle(disc.get(), out + at, n))
        {
            error = "reading the disc image failed: " + LastDiscLibraryMessage();
            return false;
        }
        at += n;
        if (cancel && *cancel)
        {
            error = "stopped: cancelled by request";
            return false;
        }
    }
    return true;
}

namespace
{
// set by Install_TestFailNextAlloc (tests only); read by Install_ReadIso before it allocates
std::atomic<bool> s_failNextAlloc{ false };
}   // namespace

void Install_TestFailNextAlloc() { s_failNextAlloc.store(true, std::memory_order_relaxed); }

bool Install_ReadIso(const fs::path& image, std::vector<uint8_t>& out, std::string& error, std::atomic<bool>* cancel,
                     bool* outOfMemory)
{
    if (outOfMemory) *outOfMemory = false;   // every result but the failed allocation below
    uint64_t size = Install_DiscSize(image);
    if (!size)
    {
        error = "the disc image could not be opened";
        return false;
    }
    try
    {
        // the test hook: a cheap load first, so the swap only happens once a test set it
        if (s_failNextAlloc.load(std::memory_order_relaxed) && s_failNextAlloc.exchange(false))
            throw std::bad_alloc();
        out.resize(size);
    }
    catch (const std::bad_alloc&)
    {
        error = std::format("the {} MB disc image does not fit in memory", size >> 20);
        if (outOfMemory) *outOfMemory = true;   // the caller's cue to use less memory
        return false;
    }
    return Install_ReadIsoInto(image, out.data(), size, error, cancel);
}

namespace
{
// an image held in memory (or a mapped file), read by nod (nod_disc_open_stream)
struct MemImage
{
    const uint8_t* data;
    uint64_t size;
};
int64_t MemReadAt(void* user, uint64_t offset, void* out, size_t len)
{
    auto& d = *(const MemImage*)user;
    if (offset >= d.size) return 0;
    size_t n = (size_t)std::min<uint64_t>(len, d.size - offset);
    memcpy(out, d.data + offset, n);
    return (int64_t)n;
}
int64_t MemLen(void* user) { return (int64_t)((const MemImage*)user)->size; }
void MemClose(void*) {}   // the caller owns the memory

// the file at p holds exactly data
bool SameFile(const fs::path& p, const uint8_t* data, uint64_t size)
{
    std::error_code ec;
    if (!fs::is_regular_file(p, ec) || fs::file_size(p, ec) != size) return false;
    std::ifstream f(p, std::ios::binary);
    std::vector<char> b(1 << 20);
    for (uint64_t at = 0; at < size;)
    {
        size_t n = (size_t)std::min<uint64_t>(size - at, b.size());
        f.read(b.data(), (std::streamsize)n);
        if ((size_t)f.gcount() != n || memcmp(b.data(), data + at, n) != 0) return false;
        at += n;
    }
    return true;
}
}   // namespace

bool Install_DiffIso(const uint8_t* iso, uint64_t isoSize, const fs::path& installDir, const fs::path& outDir,
                     std::vector<std::string>& changed, std::string& error, std::atomic<bool>* cancel)
{
    MemImage image{ iso, isoSize };
    NodDiscStream stream{ &image, MemReadAt, MemLen, MemClose };
    NodHandle* h = nullptr;
    WiiKey_Apply();
    if (nod_disc_open_stream(&stream, nullptr, &h) != NOD_RESULT_OK)
    {
        error = "the patched file is not a readable disc image: " + LastDiscLibraryMessage();
        return false;
    }
    OwnedDiscHandle disc(h);
    NodHandle* barePartitionHandle = nullptr;
    if (nod_disc_open_partition_kind(disc.get(), NOD_PARTITION_KIND_DATA, nullptr, &barePartitionHandle) != NOD_RESULT_OK)
    {
        error = "the patched image's game partition could not be opened: " + LastDiscLibraryMessage();
        return false;
    }
    OwnedDiscHandle part(barePartitionHandle);
    NodPartitionMeta meta{};
    if (nod_partition_meta(part.get(), &meta) != NOD_RESULT_OK)
    {
        error = "the patched image's system files could not be read: " + LastDiscLibraryMessage();
        return false;
    }
    // writes one changed file below outDir
    // "a/b" as a path with the system's separators (a \\?\ long path takes no '/')
    auto relPath = [](const std::string& rel) { return fs::path(std::u8string(rel.begin(), rel.end())).make_preferred(); };
    auto emit = [&](const std::string& rel, const uint8_t* data, size_t size) {
        fs::path p = outDir / relPath(rel);
        std::error_code ec;
        fs::create_directories(p.parent_path(), ec);
        if (!WriteFile(p, data, size))
        {
            error = "writing " + Utf8(p) + " failed";
            return false;
        }
        changed.push_back(rel);
        return true;
    };
    if (meta.raw_dol.data && !SameFile(installDir / "sys" / "main.dol", meta.raw_dol.data, meta.raw_dol.size) &&
        !emit("sys/main.dol", meta.raw_dol.data, meta.raw_dol.size))
        return false;

    // the data partition's files, compared with the install's (the same walk as Install_Run)
    std::vector<PartitionNode> fst = ReadFst(part.get());
    if (!FstNamesOk(fst, error)) return false;
    std::vector<std::pair<uint32_t, std::string>> dirs = { { UINT32_MAX, "" } };
    std::vector<uint8_t> buf;   // reused for every file
    for (const PartitionNode& e : fst)
    {
        if (e.index == 0) continue;   // the root folder
        while (e.index >= dirs.back().first) dirs.pop_back();
        std::string rel = dirs.back().second.empty() ? e.name : dirs.back().second + "/" + e.name;
        if (e.dir)
        {
            dirs.push_back({ e.size, rel });
            continue;
        }
        if (cancel && *cancel)
        {
            error = "stopped: cancelled by request";
            return false;
        }
        NodHandle* bareFileHandle = nullptr;
        if (nod_partition_open_file(part.get(), e.index, &bareFileHandle) != NOD_RESULT_OK)
        {
            error = "reading " + rel + " from the patched image failed: " + LastDiscLibraryMessage();
            return false;
        }
        OwnedDiscHandle file(bareFileHandle);
        buf.resize(e.size);
        if (e.size && !FillFromHandle(file.get(), buf.data(), e.size))
        {
            error = "reading " + rel + " from the patched image failed: " + LastDiscLibraryMessage();
            return false;
        }
        fs::path installed = installDir / "files" / relPath(rel);
        if (!SameFile(installed, buf.data(), buf.size()) && !emit("files/" + rel, buf.data(), buf.size())) return false;
    }
    return true;
}
