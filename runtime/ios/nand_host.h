// SPDX-License-Identifier: GPL-2.0-or-later
// The Wii's NAND as a plain folder on the PC: what /dev/fs (fs_proxy.cpp, Dolphin's proxy)
// reads and writes. A NAND path is the same path below the NAND root, its bytes taken as UTF-8;
// names are kept as they are (no escaping) and there is no metadata file, so a player's NAND
// folder from any earlier version opens unchanged and nothing is written next to the game's
// files. Every entry has the same owner, group and permissions (read and write for all).
//
// Files are read whole into memory when opened; a changed file is written back when it is
// closed, through <name>.tmp and a rename, so a save cut off halfway never leaves a short file.
// Before the first change to a title's save folder (/title/<hi>/<lo>/data) in a session, the
// folder is backed up (save_backup.h).
#pragma once

#include "fs_filesystem.h"

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace IOS::HLE::FS
{
class NandHostFileSystem final : public FileSystem
{
public:
    // root: the NAND folder, as UTF-8 text
    explicit NandHostFileSystem(const std::string& root);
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

    // Where a NAND path is on the PC (the path must be valid: IsValidNandPath)
    std::filesystem::path HostPath(const std::string& nandPath) const;
    // A NAND path the game may use: absolute, UTF-8, every part a plain name ("/" is the root)
    static bool IsValidNandPath(const std::string& path, bool allowRoot);

    // what every entry reports (SetMetadata stores nothing)
    static constexpr Uid kOwner = 0x1000;
    static constexpr Gid kGroup = 0x3031;

private:
    struct OpenFileState
    {
        std::string nandPath;
        std::filesystem::path host;
        std::vector<u8> data;   // the whole file, this handle's own copy
        u32 pos = 0;
        Mode mode = Mode::None;
        bool changed = false;
    };

    // the save folder a path is in or below (/title/<8 hex>/<8 hex>/data), else empty
    static std::string SaveFolderOf(const std::string& nandPath);
    // (SaveBackup_Before for the save folder of a path about to change)
    void BeforeChange(const std::string& nandPath) const;
    bool WriteBack(OpenFileState& f) const;

    std::filesystem::path m_root;
    std::map<Fd, OpenFileState> m_files;
    Fd m_nextFd = 1;
};
}   // namespace IOS::HLE::FS
