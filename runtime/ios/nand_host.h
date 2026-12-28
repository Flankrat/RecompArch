// SPDX-License-Identifier: GPL-3.0-or-later
// The Wii's NAND as a plain folder on the PC: what /dev/fs (fs_proxy.cpp, Dolphin's proxy)
// reads and writes. A NAND path is the same path below the NAND root, its bytes taken as UTF-8;
// names are kept as they are (no escaping) and there is no metadata file, so a player's NAND
// folder from any earlier version opens unchanged and nothing is written next to the game's
// files. Every entry has the same owner, group and permissions (read and write for all).
//
// Files are read whole into memory when opened; all handles on a file share its contents, as on
// the console and in Dolphin (The Beatles: Rock Band saves through two at once).
//
// Whatever moment the program ends at, a file on the PC is the old one or the new one, whole. The
// game sees its own changes at once, but the PC's folder gets them only when they are complete:
//  - a changed file when the game closes it (written beside the old one and put in its place,
//    platform/save_file.h), and one the game keeps open and goes on writing to every few seconds
//    (Settle);
//  - a deleted file stays on the PC until the game has made it anew and closed it, or has left the
//    NAND alone for five seconds and isn't in the middle of another new file. Many games save by
//    deleting their file and writing it again. When the program ends before that, the file stays;
//  - a file the game has made anew over an older one stays off the PC until the game closes it, or
//    has kept it open for half a minute and it is no shorter. When the program ends before that, the
//    older one stays;
//  - a renamed file is renamed on the PC as well, so that takes no space on a full disk.
// A file that can't be written (a full disk, another program has it open) is kept here, the game
// reads it back from here, and it is tried again; the player is told. One that was only kept from
// its place also lies beside it on the PC until the next start (Recover).
// /tmp is the exception: nothing there outlives the game, so it changes on the PC directly.
//
// Before the first change to a title's save folder (/title/<hi>/<lo>/data) in a session, the
// folder is backed up (save_backup.h).
#pragma once

#include "fs_filesystem.h"

#include <atomic>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace IOS::HLE::FS
{
class NandHostFileSystem final : public FileSystem
{
public:
    // root: the NAND folder, as UTF-8 text. clockMs: the game's time in milliseconds, which stands
    // still while the game is paused (without one, time never passes)
    explicit NandHostFileSystem(const std::string& root, u64 (*clockMs)() = nullptr);
    ~NandHostFileSystem() override;

    ResultCode Format(Uid uid) override;

    Result<FileHandle> OpenFile(Uid uid, Gid gid, const std::string& path, Mode mode) override;
    ResultCode Close(Fd fd) override;
    Result<u32> ReadBytesFromFile(Fd fd, u8* ptr, u32 size) override;
    Result<u32> WriteBytesToFile(Fd fd, const u8* ptr, u32 size) override;
    Result<u32> SeekFile(Fd fd, u32 offset, SeekMode mode) override;
    Result<FileStatus> GetFileStatus(Fd fd) override;

    ResultCode CreateFile(Uid caller_uid, Gid caller_gid, const std::string& path, FileAttribute attribute,
                          Modes modes) override;
    ResultCode CreateDirectory(Uid caller_uid, Gid caller_gid, const std::string& path, FileAttribute attribute,
                               Modes modes) override;
    ResultCode Delete(Uid caller_uid, Gid caller_gid, const std::string& path) override;
    ResultCode Rename(Uid caller_uid, Gid caller_gid, const std::string& old_path, const std::string& new_path) override;
    Result<std::vector<std::string>> ReadDirectory(Uid caller_uid, Gid caller_gid, const std::string& path) override;
    Result<Metadata> GetMetadata(Uid caller_uid, Gid caller_gid, const std::string& path) override;
    ResultCode SetMetadata(Uid caller_uid, const std::string& path, Uid uid, Gid gid, FileAttribute attribute,
                           Modes modes) override;
    Result<NandStats> GetNandStats() override;
    Result<DirectoryStats> GetDirectoryStats(const std::string& path) override;
    Result<ExtendedDirectoryStats> GetExtendedDirectoryStats(const std::string& path) override;

    // ---- when changes reach the PC's folder
    // Writes what has become complete meanwhile. Called all the time on the game's thread, like
    // everything above; costs nothing while nothing is outstanding.
    void Settle();
    // Everything the game has completed, now (game's thread): the game itself ends or restarts.
    void WriteAll();
    // For the thread that ends the program: from now on Settle doesn't wait longer than it must, and
    // Unfinished tells whether the game is in the middle of something that isn't on the PC yet.
    // (The program may end once it is false; ending it earlier leaves the old files.)
    void BeginEnding() { m_ending = true; }
    bool Unfinished() const { return m_unfinished; }

    // Where a NAND path is on the PC (the path must be valid: IsValidNandPath)
    std::filesystem::path HostPath(const std::string& nandPath) const;
    // A NAND path the game may use: absolute, UTF-8, every part a plain name ("/" is the root)
    static bool IsValidNandPath(const std::string& path, bool allowRoot);

    // what every entry reports (SetMetadata stores nothing)
    static constexpr Uid kOwner = 0x1000;
    static constexpr Gid kGroup = 0x3031;

private:
    // the contents of an open file, shared by its handles
    struct Content
    {
        std::string nandPath;
        std::vector<u8> data;
        int handles = 0;
        bool changed = false;     // the PC's file doesn't have these contents
        u64 changedAt = 0;        // the first change since it was last written
        bool writtenOpen = false; // written at least once while the game kept it open
        bool lastWritten = false; // ... and once more because the program ends
        u64 begunAt = 0;          // a new file that was put on the PC before the game had closed it: when
        bool replaced = false;    // another file has its name now: what is still written goes nowhere
    };
    struct Handle
    {
        std::shared_ptr<Content> file;
        u32 pos = 0;
        Mode mode = Mode::None;
        bool wrote = false;
    };
    // An entry the game sees differently from the PC's folder: deleted there but not here yet, or a
    // file with contents (`data`) that the PC hasn't
    struct Pending
    {
        std::string nandPath;
        bool exists = false;
        std::vector<u8> data;
        u64 since = 0;
        u64 retryWait = 0;        // writing it failed: the next try's wait (0: it hasn't failed)
        u64 retryAt = 0;
        bool triedAtEnd = false;
        bool over = false;        // made anew by the game while an older file is still on the PC,
        u64 overSize = 0;         // which has this size
        // Renamed to this name (a Key), which couldn't be written yet: the PC's file under the old
        // name may be the only one with these contents, so it stays until that is done
        std::string after;
    };
    enum class Kind
    {
        None,
        File,
        Folder
    };

    // the save folder a path is in or below (/title/<8 hex>/<8 hex>/data), else empty
    static std::string SaveFolderOf(const std::string& nandPath);
    // (SaveBackup_Before for the save folder of a path about to change)
    void BeforeChange(const std::string& nandPath) const;
    // what the last session couldn't put in its place (platform/save_file.h SaveFile_RecoverFolder)
    void Recover(const std::string& folder);

    u64 Now() const { return m_clockMs ? m_clockMs() : 0; }
    void Touched();                                    // the game changed something just now
    Kind KindOf(const std::string& nandPath) const;    // as the game sees it
    u64 SizeOf(const std::string& nandPath) const;     // of a file the game sees
    std::vector<std::string> NamesIn(const std::string& nandPath) const;
    void CountTree(const std::string& nandPath, u64& clusters, u64& inodes) const;
    bool InUse(const std::string& nandPath) const;     // it, or a file below it, is open
    // it and everything below it. forget: also what was kept beside a file that isn't on the PC
    void MarkDeleted(const std::string& nandPath, bool forget = true);
    // the entry that has to be written before the PC's file at `key` may be changed (Pending::after)
    const Pending* WaitsFor(const std::string& key) const;
    // what is open at this name or below it keeps its contents, but isn't that file any more
    void Detach(const std::string& nandPath);
    bool WriteFile(const std::string& nandPath, const std::vector<u8>& data);
    bool WriteOpenFile(Content& f);
    bool Commit(const std::string& key);               // one pending entry onto the PC
    bool CommitBelow(const std::string& nandPath);     // it and everything below it, now
    void UpdateState();
    void TellPlayer();

    std::filesystem::path m_root;
    u64 (*m_clockMs)();
    std::map<Fd, Handle> m_handles;
    std::map<std::string, std::shared_ptr<Content>> m_open;   // by Key
    std::map<std::string, Pending> m_pending;                 // by Key
    Fd m_nextFd = 1;
    u64 m_lastChange = 0;
    u64 m_endingSince = 0;
    bool m_busy = false;           // Settle has something to look at
    bool m_told = false;           // the player knows that a file can't be written
    std::atomic<bool> m_unfinished{ false }, m_ending{ false };
};
}   // namespace IOS::HLE::FS
