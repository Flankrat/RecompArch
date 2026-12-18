// SPDX-License-Identifier: GPL-2.0-or-later
// The NAND as a plain folder on the PC (nand_host.h).
#include "nand_host.h"

#include "../install/file_names.h"
#include "../save_backup.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <functional>
#include <system_error>

namespace fs = std::filesystem;

namespace IOS::HLE::FS
{
namespace
{
// whether the bytes are well-formed UTF-8 (no overlong forms, no surrogates, at most U+10FFFF)
bool IsUtf8(const std::string& s)
{
    size_t i = 0;
    while (i < s.size())
    {
        const unsigned char c = (unsigned char)s[i];
        if (c < 0x80)
        {
            i++;
            continue;
        }
        size_t n;
        uint32_t cp;
        if ((c & 0xE0) == 0xC0) n = 1, cp = c & 0x1F;
        else if ((c & 0xF0) == 0xE0) n = 2, cp = c & 0x0F;
        else if ((c & 0xF8) == 0xF0) n = 3, cp = c & 0x07;
        else return false;
        if (i + n >= s.size()) return false;   // (cut off)
        for (size_t k = 1; k <= n; k++)
        {
            const unsigned char d = (unsigned char)s[i + k];
            if ((d & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (d & 0x3F);
        }
        static const uint32_t kMin[4] = {0, 0x80, 0x800, 0x10000};
        if (cp < kMin[n] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += n + 1;
    }
    return true;
}

// the parts of a valid NAND path ("/a/b" -> a, b)
std::vector<std::string> Parts(const std::string& path)
{
    std::vector<std::string> out;
    size_t start = 1;
    while (start <= path.size())
    {
        const size_t end = path.find('/', start);
        out.push_back(path.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return out;
}

fs::path FromUtf8(const std::string& s)
{
    return fs::path(std::u8string(s.begin(), s.end()));
}

std::string ToUtf8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

bool IsDir(const fs::path& p)
{
    std::error_code ec;
    return fs::is_directory(p, ec);
}

bool IsFile(const fs::path& p)
{
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

bool Exists(const fs::path& p)
{
    std::error_code ec;
    return fs::exists(p, ec);
}

constexpr u64 kCluster = 0x4000;   // NAND clusters are 16 KiB

// clusters and inodes used by a directory and everything below it
void CountTree(const fs::path& dir, u64& clusters, u64& inodes)
{
    inodes++;   // the directory itself
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
    {
        std::error_code e2;
        if (it->is_directory(e2))
        {
            CountTree(it->path(), clusters, inodes);
        }
        else
        {
            inodes++;
            const u64 size = it->file_size(e2);
            if (!e2) clusters += (size + kCluster - 1) / kCluster;
        }
    }
}
}   // namespace

NandHostFileSystem::NandHostFileSystem(const std::string& root) : m_root(FromUtf8(root)) {}

NandHostFileSystem::~NandHostFileSystem()
{
    // (a file still open at the end is written back, as if the game had closed it)
    for (auto& [fd, f] : m_files)
        if (f.changed) WriteBack(f);
}

bool NandHostFileSystem::IsValidNandPath(const std::string& path, bool allowRoot)
{
    if (path.empty() || path[0] != '/') return false;
    if (path == "/") return allowRoot;
    if (!IsUtf8(path)) return false;
    for (const std::string& part : Parts(path))
        if (!FileName_IsPlain(part)) return false;
    return true;
}

fs::path NandHostFileSystem::HostPath(const std::string& nandPath) const
{
    if (nandPath == "/") return m_root;
    return m_root / FromUtf8(nandPath.substr(1));
}

std::string NandHostFileSystem::SaveFolderOf(const std::string& nandPath)
{
    // /title/<8 hex>/<8 hex>/data
    static constexpr size_t kLen = 6 + 1 + 8 + 1 + 8 + 5;
    if (nandPath.size() < kLen || nandPath.compare(0, 7, "/title/") != 0) return {};
    auto hex8 = [&](size_t at) {
        for (size_t i = 0; i < 8; i++)
            if (!isxdigit((unsigned char)nandPath[at + i])) return false;
        return true;
    };
    if (!hex8(7) || nandPath[15] != '/' || !hex8(16) || nandPath.compare(24, 5, "/data") != 0) return {};
    if (nandPath.size() > kLen && nandPath[kLen] != '/') return {};
    return nandPath.substr(0, kLen);
}

void NandHostFileSystem::BeforeChange(const std::string& nandPath) const
{
    const std::string folder = SaveFolderOf(nandPath);
    if (!folder.empty()) SaveBackup_Before(HostPath(folder));
}

ResultCode NandHostFileSystem::Format(Uid)
{
    // (never done: the NAND folder holds the player's saves)
    LOG_WARN("NAND: the game asked to format the NAND; refused");
    return ResultCode::AccessDenied;
}

Result<FileHandle> NandHostFileSystem::OpenFile(Uid, Gid, const std::string& path, Mode mode)
{
    if (!IsValidNandPath(path, false)) return Common::Unexpected{ResultCode::Invalid};
    const fs::path host = HostPath(path);
    if (!IsFile(host)) return Common::Unexpected{ResultCode::NotFound};

    OpenFileState f;
    f.nandPath = path;
    f.host = host;
    f.mode = mode;
    std::ifstream in(host, std::ios::binary);
    if (!in) return Common::Unexpected{ResultCode::NotFound};
    f.data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());

    const Fd fd = m_nextFd++;
    m_files[fd] = std::move(f);
    return FileHandle(this, fd);
}

bool NandHostFileSystem::WriteBack(OpenFileState& f) const
{
    BeforeChange(f.nandPath);
    fs::path tmp = f.host;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out.write((const char*)f.data.data(), (std::streamsize)f.data.size());
        out.close();
        if (!out)
        {
            LOG_WARN("NAND: could not write {} (the file keeps its old contents)", f.nandPath);
            std::error_code ec;
            fs::remove(tmp, ec);
            return false;
        }
    }
    std::error_code ec;
    fs::rename(tmp, f.host, ec);
    if (ec)
    {
        LOG_WARN("NAND: could not replace {} with its new contents ({}); the old contents stay", f.nandPath,
                 ec.message());
        fs::remove(tmp, ec);
        return false;
    }
    f.changed = false;
    return true;
}

ResultCode NandHostFileSystem::Close(Fd fd)
{
    const auto it = m_files.find(fd);
    if (it == m_files.end()) return ResultCode::Invalid;
    if (it->second.changed) WriteBack(it->second);
    m_files.erase(it);
    return ResultCode::Success;
}

Result<u32> NandHostFileSystem::ReadBytesFromFile(Fd fd, u8* ptr, u32 size)
{
    const auto it = m_files.find(fd);
    if (it == m_files.end()) return Common::Unexpected{ResultCode::Invalid};
    OpenFileState& f = it->second;
    if ((static_cast<u8>(f.mode) & 1) == 0) return Common::Unexpected{ResultCode::AccessDenied};
    const u32 left = f.pos < f.data.size() ? (u32)(f.data.size() - f.pos) : 0;
    const u32 n = std::min(size, left);
    if (n && ptr) std::memcpy(ptr, f.data.data() + f.pos, n);
    f.pos += n;
    return n;
}

Result<u32> NandHostFileSystem::WriteBytesToFile(Fd fd, const u8* ptr, u32 size)
{
    const auto it = m_files.find(fd);
    if (it == m_files.end()) return Common::Unexpected{ResultCode::Invalid};
    OpenFileState& f = it->second;
    if ((static_cast<u8>(f.mode) & 2) == 0) return Common::Unexpected{ResultCode::AccessDenied};
    if (size == 0) return 0u;
    if ((u64)f.pos + size > 0xFFFFFFFFull) return Common::Unexpected{ResultCode::Invalid};
    if (f.pos + size > f.data.size()) f.data.resize(f.pos + size);   // grows the file
    if (ptr) std::memcpy(f.data.data() + f.pos, ptr, size);
    else std::memset(f.data.data() + f.pos, 0, size);
    f.pos += size;
    f.changed = true;
    return size;
}

Result<u32> NandHostFileSystem::SeekFile(Fd fd, u32 offset, SeekMode mode)
{
    const auto it = m_files.find(fd);
    if (it == m_files.end()) return Common::Unexpected{ResultCode::Invalid};
    OpenFileState& f = it->second;
    // (the offset is signed for "current" and "end")
    int64_t base;
    switch (mode)
    {
    case SeekMode::Set: base = 0; break;
    case SeekMode::Current: base = f.pos; break;
    case SeekMode::End: base = (int64_t)f.data.size(); break;
    default: return Common::Unexpected{ResultCode::Invalid};
    }
    const int64_t target = mode == SeekMode::Set ? (int64_t)offset : base + (int32_t)offset;
    if (target < 0 || target > (int64_t)f.data.size()) return Common::Unexpected{ResultCode::Invalid};
    f.pos = (u32)target;
    return f.pos;
}

Result<FileStatus> NandHostFileSystem::GetFileStatus(Fd fd)
{
    const auto it = m_files.find(fd);
    if (it == m_files.end()) return Common::Unexpected{ResultCode::Invalid};
    return FileStatus{it->second.pos, (u32)it->second.data.size()};
}

ResultCode NandHostFileSystem::CreateFile(Uid, Gid, const std::string& path, FileAttribute, Modes)
{
    if (!IsValidNandPath(path, false)) return ResultCode::Invalid;
    const fs::path host = HostPath(path);
    if (Exists(host)) return ResultCode::AlreadyExists;
    if (!IsDir(host.parent_path())) return ResultCode::NotFound;
    BeforeChange(path);
    std::ofstream out(host, std::ios::binary);
    if (!out)
    {
        LOG_WARN("NAND: could not create the file {}", path);
        return ResultCode::UnknownError;
    }
    LOG_INFO("NAND: new file {}", path);
    return ResultCode::Success;
}

ResultCode NandHostFileSystem::CreateDirectory(Uid, Gid, const std::string& path, FileAttribute, Modes)
{
    if (!IsValidNandPath(path, false)) return ResultCode::Invalid;
    const fs::path host = HostPath(path);
    if (Exists(host)) return ResultCode::AlreadyExists;
    if (!IsDir(host.parent_path())) return ResultCode::NotFound;
    BeforeChange(path);
    std::error_code ec;
    if (!fs::create_directory(host, ec))
    {
        LOG_WARN("NAND: could not create the folder {}", path);
        return ResultCode::UnknownError;
    }
    LOG_INFO("NAND: new folder {}", path);
    return ResultCode::Success;
}

// (the game may only delete or rename paths two levels deep or more: not "/" nor "/title", "/tmp",
// "/sys", ...; IOS itself (uid 0) may, as FS does when it starts and clears /tmp)
static bool Changeable(const std::string& path, Uid caller)
{
    return caller == 0 || std::count(path.begin(), path.end(), '/') >= 2;
}

ResultCode NandHostFileSystem::Delete(Uid caller_uid, Gid, const std::string& path)
{
    if (!IsValidNandPath(path, false) || !Changeable(path, caller_uid)) return ResultCode::Invalid;
    const fs::path host = HostPath(path);
    if (!Exists(host)) return ResultCode::NotFound;
    BeforeChange(path);
    std::error_code ec;
    fs::remove_all(host, ec);
    if (ec)
    {
        LOG_WARN("NAND: could not delete {} ({})", path, ec.message());
        return ResultCode::UnknownError;
    }
    return ResultCode::Success;
}

ResultCode NandHostFileSystem::Rename(Uid caller_uid, Gid, const std::string& old_path, const std::string& new_path)
{
    if (!IsValidNandPath(old_path, false) || !IsValidNandPath(new_path, false) || !Changeable(old_path, caller_uid) ||
        !Changeable(new_path, caller_uid))
    {
        return ResultCode::Invalid;
    }
    const fs::path from = HostPath(old_path), to = HostPath(new_path);
    if (!Exists(from)) return ResultCode::NotFound;
    if (old_path == new_path) return ResultCode::Success;
    // (games write to /tmp and rename into their save folder: both names count)
    BeforeChange(old_path);
    BeforeChange(new_path);
    std::error_code ec;
    // The new name's old entry goes first, unless both names reach the same entry: on a host
    // that ignores letter case (Windows, macOS) a rename that only changes case sees its own
    // source at the new name, and clearing that would lose the file
    if (Exists(to) && !fs::equivalent(from, to, ec)) fs::remove_all(to, ec);
    ec.clear();
    fs::rename(from, to, ec);
    if (ec)
    {
        LOG_WARN("NAND: could not rename {} to {} ({})", old_path, new_path, ec.message());
        return ResultCode::Invalid;
    }
    return ResultCode::Success;
}

Result<std::vector<std::string>> NandHostFileSystem::ReadDirectory(Uid, Gid, const std::string& path)
{
    if (!IsValidNandPath(path, true)) return Common::Unexpected{ResultCode::Invalid};
    const fs::path host = HostPath(path);
    if (!Exists(host)) return Common::Unexpected{ResultCode::NotFound};
    // (a file is "invalid", not "not found": Need for Speed: Nitro tells files from nothing by
    // this, and calls its save corrupted otherwise)
    if (!IsDir(host)) return Common::Unexpected{ResultCode::Invalid};
    std::vector<std::string> names;
    std::error_code ec;
    for (fs::directory_iterator it(host, ec), end; !ec && it != end; it.increment(ec))
        names.push_back(ToUtf8(it->path().filename()));
    // Dolphin's order for entries it has no metadata for (HostBackend/FS.cpp ReadDirectory):
    // descending byte order, so the listing is the same whatever the host's file system is
    std::sort(names.begin(), names.end(), std::greater<>());
    return names;
}

Result<Metadata> NandHostFileSystem::GetMetadata(Uid, Gid, const std::string& path)
{
    if (!IsValidNandPath(path, true)) return Common::Unexpected{ResultCode::Invalid};
    const fs::path host = HostPath(path);
    if (!Exists(host)) return Common::Unexpected{ResultCode::NotFound};
    Metadata m{};
    m.uid = kOwner;
    m.gid = kGroup;
    m.attribute = 0;
    m.modes = {Mode::ReadWrite, Mode::ReadWrite, Mode::ReadWrite};
    m.is_file = IsFile(host);
    if (m.is_file)
    {
        std::error_code ec;
        const u64 size = fs::file_size(host, ec);
        m.size = ec ? 0 : (u32)std::min<u64>(size, 0xFFFFFFFFull);
    }
    m.fst_index = 0;
    return m;
}

ResultCode NandHostFileSystem::SetMetadata(Uid, const std::string& path, Uid, Gid, FileAttribute, Modes)
{
    // (owners and permissions are the same for everything: nothing to store)
    if (!IsValidNandPath(path, true)) return ResultCode::Invalid;
    return ResultCode::Success;
}

Result<NandStats> NandHostFileSystem::GetNandStats()
{
    // a NAND with room to spare, as a console's typically reports
    NandStats s{};
    s.cluster_size = 0x4000;
    s.free_clusters = 0x5DEC;
    s.used_clusters = 0x1DD4;
    s.bad_clusters = 0x10;
    s.reserved_clusters = 0x10;
    s.free_inodes = 0x146B;
    s.used_inodes = 0x394;
    return s;
}

Result<ExtendedDirectoryStats> NandHostFileSystem::GetExtendedDirectoryStats(const std::string& path)
{
    if (!IsValidNandPath(path, true)) return Common::Unexpected{ResultCode::Invalid};
    const fs::path host = HostPath(path);
    // (a folder that doesn't exist uses nothing: the SDK's NANDCheck adds up system folders a
    // console always has)
    if (!Exists(host)) return ExtendedDirectoryStats{0, 0};
    if (!IsDir(host)) return Common::Unexpected{ResultCode::Invalid};
    ExtendedDirectoryStats s{0, 0};
    CountTree(host, s.used_clusters, s.used_inodes);
    return s;
}

Result<DirectoryStats> NandHostFileSystem::GetDirectoryStats(const std::string& path)
{
    const Result<ExtendedDirectoryStats> e = GetExtendedDirectoryStats(path);
    if (!e) return Common::Unexpected{e.error()};
    return DirectoryStats{(u32)std::min<u64>(e->used_clusters, 0xFFFFFFFFull),
                          (u32)std::min<u64>(e->used_inodes, 0xFFFFFFFFull)};
}
}   // namespace IOS::HLE::FS
