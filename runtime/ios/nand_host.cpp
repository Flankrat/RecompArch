// SPDX-License-Identifier: GPL-3.0-or-later
// The NAND as a plain folder on the PC (nand_host.h).
#include "nand_host.h"

#include "../install/file_names.h"
#include "../notices.h"
#include "../platform/save_file.h"
#include "../platform/utf8_path.h"
#include "../save_backup.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <format>
#include <fstream>
#include <functional>
#include <system_error>

namespace fs = std::filesystem;

namespace IOS::HLE::FS
{
namespace
{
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

// ---- the waits, in milliseconds of the game's time
constexpr u64 kRest = 300;            // no change for this long: the game isn't in the middle of a step
constexpr u64 kEmptyRest = 1000;      // ... and won't write the file it has just made
constexpr u64 kDeletedRest = 5000;    // ... nor make a deleted file anew any more
constexpr u64 kDeletedLongest = 10000;
constexpr u64 kOpenEvery = 3000;      // a file kept open: written this often, at a rest
constexpr u64 kOpenLongest = 5000;    // ... or this often without one
constexpr u64 kAnewLongest = 30000;   // a file begun anew over an older one and not closed: the older one stays this long
constexpr u64 kEndingLongest = 1000;  // ... and once more this long after the program began to end
constexpr u64 kRetryFirst = 1000, kRetryLongest = 60000;
constexpr int kBusyWait = 100;        // of the PC's time: how long a write waits for another program that has the file

// One text for each entry of the PC's folder: the same for names that differ only in letter case
// where the PC doesn't tell those apart
std::string Key(std::string path)
{
#if defined(_WIN32) || defined(__APPLE__)
    for (char& c : path)
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
#endif
    return path;
}

// both by Key
bool IsBelow(const std::string& key, const std::string& folder)
{
    return key.size() > folder.size() + 1 && key.compare(0, folder.size(), folder) == 0 && key[folder.size()] == '/';
}

std::string ParentOf(const std::string& path)
{
    const size_t slash = path.rfind('/');
    return slash == 0 ? "/" : path.substr(0, slash);
}

std::string Child(const std::string& folder, const std::string& name)
{
    return folder == "/" ? "/" + name : folder + "/" + name;
}

// (nothing in /tmp outlives the game: FS clears it when it starts)
bool IsTemporary(const std::string& path) { return path == "/tmp" || path.compare(0, 5, "/tmp/") == 0; }
}   // namespace

NandHostFileSystem::NandHostFileSystem(const std::string& root, u64 (*clockMs)()) : m_root(FromUtf8(root)), m_clockMs(clockMs)
{
    for (const char* folder : { "/title", "/shared2" }) Recover(folder);
    TellPlayer();
}

void NandHostFileSystem::Recover(const std::string& folder)
{
    std::vector<std::string> folders;
    bool kept = false;
    std::error_code ec, e;
    for (fs::directory_iterator it(HostPath(folder), ec), end; !ec && it != end; it.increment(ec))
    {
        const std::string name = ToUtf8(it->path().filename());
        if (SaveFile_IsHelper(it->path())) kept = true;
        else if (it->is_directory(e)) folders.push_back(Child(folder, name));
    }
    if (kept)
    {
        BeforeChange(folder);
        for (const SaveFileFound& s : SaveFile_RecoverFolder(HostPath(folder)))
        {
            const std::string path = Child(folder, ToUtf8(s.save.filename()));
            LOG_WARN("NAND: {} couldn't be put in its place last time: {} ({})", path,
                     s.state == SaveFileFound::Restored  ? "it is there now"
                     : s.state == SaveFileFound::Waiting ? "it still can't, and is read from beside it"
                                                         : "the file was changed since, so it isn't used",
                     ToUtf8(s.file.filename()));
            if (s.state == SaveFileFound::NotUsed)
            {
                Notice_Post(NoticeKind::Warning, "Newer save kept",
                            std::format("{} couldn't be put in its place last time because another program had it open, and it was changed "
                                        "since. What the game had saved is now {}", path, ToUtf8(s.file)));
                continue;
            }
            Notice_Post(NoticeKind::Warning, "Save recovered",
                        "Another program had a save open when the game last wrote it. The newer save is used now.");
            Pending p{ path, true, {}, Now(), kRetryFirst, Now() + kRetryFirst };
            if (s.state != SaveFileFound::Waiting || !SaveFile_Read(s.file, p.data)) continue;
            m_pending[Key(path)] = std::move(p);
            m_busy = true;
        }
        // a folder that Rename put aside: it has its name again now if nothing else has that, else it
        // is done with
        std::vector<fs::path> aside;
        for (fs::directory_iterator it(HostPath(folder), ec), end; !ec && it != end; it.increment(ec))
            if (it->is_directory(e) && SaveFile_IsHelper(it->path())) aside.push_back(it->path());
        for (const fs::path& p : aside)
        {
            const std::string name = ToUtf8(p.filename());
            if (IsDir(HostPath(Child(folder, name.substr(0, name.rfind(".old-save-")))))) fs::remove_all(p, e);
            else LOG_WARN("NAND: {} couldn't get its old name back; tried again at the next start", ToUtf8(p));
        }
    }
    for (const std::string& f : folders) Recover(f);
}

NandHostFileSystem::~NandHostFileSystem() { WriteAll(); }

bool NandHostFileSystem::IsValidNandPath(const std::string& path, bool allowRoot)
{
    if (path.empty() || path[0] != '/') return false;
    if (path == "/") return allowRoot;
    if (!Utf8_IsValid(path)) return false;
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

// ---------------------------------------------------------------- what the game sees
NandHostFileSystem::Kind NandHostFileSystem::KindOf(const std::string& nandPath) const
{
    if (const auto it = m_pending.find(Key(nandPath)); it != m_pending.end()) return it->second.exists ? Kind::File : Kind::None;
    const fs::path host = HostPath(nandPath);
    return IsFile(host) ? Kind::File : IsDir(host) ? Kind::Folder : Kind::None;
}

u64 NandHostFileSystem::SizeOf(const std::string& nandPath) const
{
    if (const auto it = m_open.find(Key(nandPath)); it != m_open.end()) return it->second->data.size();
    if (const auto it = m_pending.find(Key(nandPath)); it != m_pending.end()) return it->second.data.size();
    std::error_code ec;
    const u64 size = fs::file_size(HostPath(nandPath), ec);
    return ec ? 0 : size;
}

std::vector<std::string> NandHostFileSystem::NamesIn(const std::string& nandPath) const
{
    std::vector<std::string> names;
    std::error_code ec;
    for (fs::directory_iterator it(HostPath(nandPath), ec), end; !ec && it != end; it.increment(ec))
    {
        std::string name = ToUtf8(it->path().filename());
        if (SaveFile_IsHelper(it->path())) continue;   // (ours, not the game's)
        if (!m_pending.contains(Key(Child(nandPath, name)))) names.push_back(std::move(name));
    }
    for (const auto& [key, p] : m_pending)
        if (p.exists && Key(ParentOf(p.nandPath)) == Key(nandPath)) names.push_back(p.nandPath.substr(p.nandPath.rfind('/') + 1));
    return names;
}

// clusters and inodes used by a directory and everything below it
void NandHostFileSystem::CountTree(const std::string& nandPath, u64& clusters, u64& inodes) const
{
    inodes++;   // the directory itself
    for (const std::string& name : NamesIn(nandPath))
    {
        const std::string path = Child(nandPath, name);
        if (KindOf(path) == Kind::Folder)
        {
            CountTree(path, clusters, inodes);
            continue;
        }
        inodes++;
        clusters += (SizeOf(path) + kCluster - 1) / kCluster;
    }
}

bool NandHostFileSystem::InUse(const std::string& nandPath) const
{
    const std::string key = Key(nandPath);
    return std::any_of(m_open.begin(), m_open.end(), [&](const auto& f) { return f.first == key || IsBelow(f.first, key); });
}

// ---------------------------------------------------------------- changes reach the PC's folder
void NandHostFileSystem::Touched()
{
    m_lastChange = Now();
    m_busy = m_unfinished = true;
}

// the old file stays until the new one is whole (platform/save_file.h)
bool NandHostFileSystem::WriteFile(const std::string& nandPath, const std::vector<u8>& data)
{
    BeforeChange(nandPath);
    std::string why = "a folder has its name";
    if (const Pending* first = WaitsFor(Key(nandPath))) why = "what was renamed to " + first->nandPath + " has to be written first";
    else if (!IsDir(HostPath(nandPath)) &&
        SaveFile_Replace(HostPath(nandPath), data, &why, { .keep = !IsTemporary(nandPath), .wait_ms = kBusyWait })) return true;
    LOG_WARN("NAND: could not write {} ({}); the file on the PC keeps its old contents", nandPath, why);
    return false;
}

bool NandHostFileSystem::WriteOpenFile(Content& f)
{
    const std::string key = Key(f.nandPath);
    f.changed = false;
    if (WriteFile(f.nandPath, f.data))
    {
        m_pending.erase(key);
        return true;
    }
    // kept here, tried again (Commit), and read from here if the game opens it again
    Pending& p = m_pending[key];
    const u64 wait = p.retryWait ? std::min(p.retryWait * 2, kRetryLongest) : kRetryFirst;
    p = { f.nandPath, true, f.data, Now(), wait, Now() + wait, m_ending, false, 0, p.after };
    TellPlayer();
    return false;
}

bool NandHostFileSystem::Commit(const std::string& key)
{
    const auto it = m_pending.find(key);
    if (it == m_pending.end()) return true;
    const SaveWriting writing;   // (platform/save_gate.h)
    Pending& p = it->second;
    bool ok = false;
    if (p.exists) ok = WriteFile(p.nandPath, p.data);
    else
    {
        // (it, or a file in it, is still needed)
        for (const auto& [k, other] : m_pending)
            if ((k == key || IsBelow(k, key)) && WaitsFor(k)) return false;
        BeforeChange(p.nandPath);
        SaveFile_Forget(HostPath(p.nandPath));   // (what was kept for it doesn't come back)
        std::error_code ec;
        fs::remove_all(HostPath(p.nandPath), ec);
        ok = !ec;
        if (ec) LOG_WARN("NAND: could not delete {} ({})", p.nandPath, ec.message());
    }
    if (ok)
    {
        m_pending.erase(it);
        TellPlayer();
        return true;
    }
    p.retryWait = p.retryWait ? std::min(p.retryWait * 2, kRetryLongest) : kRetryFirst;
    p.retryAt = Now() + p.retryWait;
    p.triedAtEnd = m_ending;
    TellPlayer();
    return false;
}

bool NandHostFileSystem::CommitBelow(const std::string& nandPath)
{
    const std::string key = Key(nandPath);
    std::vector<std::string> keys;
    for (const auto& [k, p] : m_pending)
        if (k == key || IsBelow(k, key)) keys.push_back(k);
    bool ok = true;
    for (auto k = keys.rbegin(); k != keys.rend(); ++k) ok = Commit(*k) && ok;   // (what is in a folder before the folder)
    return ok;
}

const NandHostFileSystem::Pending* NandHostFileSystem::WaitsFor(const std::string& key) const
{
    auto p = m_pending.find(key);
    for (size_t n = 0; n < m_pending.size() && p != m_pending.end() && !p->second.after.empty(); n++)
    {
        p = m_pending.find(p->second.after);
        if (p != m_pending.end() && p->second.exists) return p->second.retryWait && p->first != key ? &p->second : nullptr;
    }
    return nullptr;
}

// A save that isn't on the PC: the player is told once, and again when it is. Only when it failed a
// second time (or there is no second time): a virus scanner has a file for a moment only
void NandHostFileSystem::TellPlayer()
{
    const auto find = [&](u64 longerThan) {
        return std::find_if(m_pending.begin(), m_pending.end(),
                            [&](const auto& p) { return p.second.exists && p.second.retryWait > longerThan; });
    };
    const auto failed = find(m_told || m_ending ? 0 : kRetryFirst);
    if ((failed != m_pending.end()) == m_told) return;
    m_told = !m_told;
    if (m_told)
        Notice_Post(NoticeKind::Warning, "Save not written",
                    std::format("The game's file {} couldn't be written to {}. Is the disk full, or the folder locked? The older "
                                "file is kept as it was; RecompArch keeps trying while the game runs. Don't quit the game before "
                                "this is solved, or the new save is lost.",
                                failed->second.nandPath, ToUtf8(m_root)));
    else Notice_Post(NoticeKind::Info, "Save written", "The game's files are written to the disk now.");
}

void NandHostFileSystem::Settle()
{
    if (!m_busy) return;
    const SaveWriting writing;   // (all that is due now, not only each file: platform/save_gate.h)
    const u64 now = Now(), rest = now - m_lastChange;
    if (m_ending && !m_endingSince) m_endingSince = now + 1;   // (+ 1: 0 stands for "not ending")
    const bool endingLong = m_endingSince && now + 1 - m_endingSince >= kEndingLongest;

    for (auto& [key, f] : m_open)
    {
        if (!f->changed) continue;
        const u64 since = now - f->changedAt;
        // begun from nothing and not closed: half a save, for all we know. The end of the program is
        // no reason to write it, and an older one stays for long
        const auto made = m_pending.find(key);
        const bool anew = made != m_pending.end() && !made->second.retryWait;
        if (anew && (m_ending || (made->second.over && (since < kAnewLongest || f->data.size() < made->second.overSize)))) continue;
        const bool lastTime = m_ending && f->writtenOpen && !f->lastWritten && endingLong;
        // (the first time at the end only after a longer rest: the game may be loading the next part)
        const bool ended = m_ending && rest >= (f->writtenOpen ? kRest : kEmptyRest);
        if (ended || (since >= kOpenEvery && rest >= kRest) || since >= kOpenLongest || lastTime)
        {
            WriteOpenFile(*f);
            if (anew) f->begunAt = now;
            f->writtenOpen = true;
            f->lastWritten = endingLong;
        }
    }
    // (in the middle of a new file, or one isn't on the PC: a deleted one may be what it replaces)
    const bool saving = std::any_of(m_pending.begin(), m_pending.end(), [&](const auto& p) {
        return p.second.exists && (p.second.retryWait || now - p.second.since < kAnewLongest);
    }) || std::any_of(m_open.begin(), m_open.end(), [&](const auto& f) {
        return f.second->begunAt && now - f.second->begunAt < kAnewLongest;
    });
    std::vector<std::string> due;
    for (const auto& [key, p] : m_pending)
    {
        if (p.retryWait)
        {
            if (!p.exists && m_ending) continue;   // (see below)
            if (now >= p.retryAt || (m_ending && !p.triedAtEnd)) due.push_back(key);
            continue;
        }
        // (a file that is open is written when it is closed, or above)
        if (p.exists && m_open.contains(key)) continue;
        // the end of the program is no reason to delete anything, nor to make an empty file: the game
        // may have been about to write it
        if (m_ending || (!p.exists && (saving || WaitsFor(key)))) continue;
        if (p.over && p.overSize) continue;   // (empty is shorter)
        if (rest >= (p.exists ? kEmptyRest : kDeletedRest) || now - p.since >= kDeletedLongest)
        {
            due.push_back(key);
            if (p.exists) m_lastChange = now;   // (its place is taken, but not by what the game meant to write)
        }
    }
    for (auto k = due.rbegin(); k != due.rend(); ++k) Commit(*k);
    UpdateState();
}

void NandHostFileSystem::UpdateState()
{
    // (what can't be written doesn't hold up the end of the program, once it was tried there)
    bool unfinished = Now() - m_lastChange < kRest;
    for (const auto& [key, p] : m_pending)
        if (p.exists || !m_ending) unfinished |= !p.retryWait || (m_ending && !p.triedAtEnd);
    for (const auto& [key, f] : m_open) unfinished |= f->changed && !f->lastWritten;
    const bool changed = std::any_of(m_open.begin(), m_open.end(), [](const auto& f) { return f.second->changed; });
    m_busy = unfinished || changed || !m_pending.empty();
    m_unfinished = unfinished;
}

void NandHostFileSystem::WriteAll()
{
    const SaveWriting writing;   // (all files, not only each)
    // (what is only begun doesn't replace an older file: see Settle)
    const auto begun = [&](const std::string& key) {
        const auto p = m_pending.find(key);
        return p != m_pending.end() && p->second.over;
    };
    for (auto& [key, f] : m_open)
        if (f->changed && !begun(key)) WriteOpenFile(*f);
    std::vector<std::string> keys;
    for (const bool files : { true, false })   // (deletions may wait for a file: Pending::after)
    {
        // (a file that isn't on the PC may replace a deleted one; and see Settle for the end)
        if (!files && (m_ending || std::any_of(m_pending.begin(), m_pending.end(), [](const auto& p) { return p.second.exists; }))) break;
        keys.clear();
        for (const auto& [key, p] : m_pending)
            if (p.exists == files && !p.over) keys.push_back(key);
        for (auto k = keys.rbegin(); k != keys.rend(); ++k) Commit(*k);
    }
    UpdateState();
}

// ---------------------------------------------------------------- files
Result<FileHandle> NandHostFileSystem::OpenFile(Uid, Gid, const std::string& path, Mode mode)
{
    if (!IsValidNandPath(path, false)) return Common::Unexpected{ResultCode::Invalid};
    if (KindOf(path) != Kind::File) return Common::Unexpected{ResultCode::NotFound};

    const std::string key = Key(path);
    std::shared_ptr<Content> file;
    if (const auto it = m_open.find(key); it != m_open.end()) file = it->second;
    else
    {
        file = std::make_shared<Content>();
        file->nandPath = path;
        if (const auto p = m_pending.find(key); p != m_pending.end()) file->data = p->second.data;
        else
        {
            bool there = false;
            if (!SaveFile_Read(HostPath(path), file->data, &there))
            {
                if (!there) return Common::Unexpected{ResultCode::NotFound};
                // (not "not found": the game would make a new one over it)
                LOG_WARN("NAND: could not read {} (does another program have it open?)", path);
                return Common::Unexpected{ResultCode::AccessDenied};
            }
        }
        m_open[key] = file;
    }
    file->handles++;
    const Fd fd = m_nextFd++;
    m_handles[fd] = { file, 0, mode };
    return FileHandle(this, fd);
}

ResultCode NandHostFileSystem::Close(Fd fd)
{
    const auto it = m_handles.find(fd);
    if (it == m_handles.end()) return ResultCode::Invalid;
    const std::shared_ptr<Content> f = it->second.file;
    const bool wrote = it->second.wrote;
    m_handles.erase(it);
    f->handles--;
    if (f->replaced) return ResultCode::Success;
    if (f->changed && (wrote || !f->handles)) WriteOpenFile(*f);
    if (wrote) f->begunAt = 0;
    if (!f->handles) m_open.erase(Key(f->nandPath));
    if (wrote) Touched();
    return ResultCode::Success;
}

Result<u32> NandHostFileSystem::ReadBytesFromFile(Fd fd, u8* ptr, u32 size)
{
    const auto it = m_handles.find(fd);
    if (it == m_handles.end()) return Common::Unexpected{ResultCode::Invalid};
    Handle& h = it->second;
    const std::vector<u8>& data = h.file->data;
    if ((static_cast<u8>(h.mode) & 1) == 0) return Common::Unexpected{ResultCode::AccessDenied};
    const u32 left = h.pos < data.size() ? (u32)(data.size() - h.pos) : 0;
    const u32 n = std::min(size, left);
    if (n && ptr) std::memcpy(ptr, data.data() + h.pos, n);
    h.pos += n;
    return n;
}

Result<u32> NandHostFileSystem::WriteBytesToFile(Fd fd, const u8* ptr, u32 size)
{
    const auto it = m_handles.find(fd);
    if (it == m_handles.end()) return Common::Unexpected{ResultCode::Invalid};
    Handle& h = it->second;
    Content& f = *h.file;
    if ((static_cast<u8>(h.mode) & 2) == 0) return Common::Unexpected{ResultCode::AccessDenied};
    if (size == 0) return 0u;
    if ((u64)h.pos + size > 0xFFFFFFFFull) return Common::Unexpected{ResultCode::Invalid};
    if (h.pos + size > f.data.size()) f.data.resize(h.pos + size);   // grows the file
    if (ptr) std::memcpy(f.data.data() + h.pos, ptr, size);
    else std::memset(f.data.data() + h.pos, 0, size);
    h.pos += size;
    h.wrote = true;
    if (!f.changed) f.changedAt = Now();
    f.changed = true;
    Touched();
    return size;
}

Result<u32> NandHostFileSystem::SeekFile(Fd fd, u32 offset, SeekMode mode)
{
    const auto it = m_handles.find(fd);
    if (it == m_handles.end()) return Common::Unexpected{ResultCode::Invalid};
    Handle& h = it->second;
    const std::vector<u8>& data = h.file->data;
    // (the offset is signed for "current" and "end")
    int64_t base;
    switch (mode)
    {
    case SeekMode::Set: base = 0; break;
    case SeekMode::Current: base = h.pos; break;
    case SeekMode::End: base = (int64_t)data.size(); break;
    default: return Common::Unexpected{ResultCode::Invalid};
    }
    const int64_t target = mode == SeekMode::Set ? (int64_t)offset : base + (int32_t)offset;
    if (target < 0 || target > (int64_t)data.size()) return Common::Unexpected{ResultCode::Invalid};
    h.pos = (u32)target;
    return h.pos;
}

Result<FileStatus> NandHostFileSystem::GetFileStatus(Fd fd)
{
    const auto it = m_handles.find(fd);
    if (it == m_handles.end()) return Common::Unexpected{ResultCode::Invalid};
    return FileStatus{it->second.pos, (u32)it->second.file->data.size()};
}

ResultCode NandHostFileSystem::CreateFile(Uid, Gid, const std::string& path, FileAttribute, Modes)
{
    if (!IsValidNandPath(path, false)) return ResultCode::Invalid;
    if (KindOf(path) != Kind::None) return ResultCode::AlreadyExists;
    if (KindOf(ParentOf(path)) != Kind::Folder) return ResultCode::NotFound;
    BeforeChange(path);
    // (a folder of that name that the game has deleted has to go first)
    if (IsDir(HostPath(path)) && !CommitBelow(path)) return ResultCode::UnknownError;
    if (IsTemporary(path))
    {
        std::ofstream out(HostPath(path), std::ios::binary);
        if (!out)
        {
            LOG_WARN("NAND: could not create the file {}", path);
            return ResultCode::UnknownError;
        }
    }
    else
    {
        // it reaches the PC with its contents, or empty after a while; until then an older file
        // that the game has deleted stays there
        Pending& p = m_pending[Key(path)];
        std::error_code ec;
        const bool over = IsFile(HostPath(path));
        p = { path, true, {}, Now(), 0, 0, false, over, over ? (u64)fs::file_size(HostPath(path), ec) : 0, p.after };
    }
    Touched();   // (in /tmp too: many games save there first)
    LOG_INFO("NAND: new file {}", path);
    return ResultCode::Success;
}

ResultCode NandHostFileSystem::CreateDirectory(Uid, Gid, const std::string& path, FileAttribute, Modes)
{
    if (!IsValidNandPath(path, false)) return ResultCode::Invalid;
    if (KindOf(path) != Kind::None) return ResultCode::AlreadyExists;
    if (KindOf(ParentOf(path)) != Kind::Folder) return ResultCode::NotFound;
    BeforeChange(path);
    const fs::path host = HostPath(path);
    if (IsDir(host)) m_pending.erase(Key(path));   // (deleted by the game, still here: what was in it stays deleted)
    else
    {
        std::error_code ec;
        if (!CommitBelow(path) || !fs::create_directory(host, ec))
        {
            LOG_WARN("NAND: could not create the folder {}", path);
            return ResultCode::UnknownError;
        }
    }
    Touched();
    LOG_INFO("NAND: new folder {}", path);
    return ResultCode::Success;
}

// (the game may only delete or rename paths two levels deep or more: not "/" nor "/title", "/tmp",
// "/sys", ...; IOS itself (uid 0) may, as FS does when it starts and clears /tmp)
static bool Changeable(const std::string& path, Uid caller)
{
    return caller == 0 || std::count(path.begin(), path.end(), '/') >= 2;
}

void NandHostFileSystem::MarkDeleted(const std::string& nandPath, bool forget)
{
    if (KindOf(nandPath) == Kind::Folder)
        for (const std::string& name : NamesIn(nandPath)) MarkDeleted(Child(nandPath, name), forget);
    if (Exists(HostPath(nandPath)))
    {
        Pending& p = m_pending[Key(nandPath)];
        p = { nandPath, false, {}, Now(), 0, 0, false, false, 0, p.after };
        return;
    }
    // made and deleted before it ever reached the PC
    if (m_pending.erase(Key(nandPath)) && forget) SaveFile_Forget(HostPath(nandPath));
}

void NandHostFileSystem::Detach(const std::string& nandPath)
{
    const std::string key = Key(nandPath);
    std::erase_if(m_open, [&](const auto& f) {
        if (f.first != key && !IsBelow(f.first, key)) return false;
        LOG_WARN("NAND: {} is replaced while the game still has it open", f.second->nandPath);
        f.second->replaced = true;
        return true;
    });
}

ResultCode NandHostFileSystem::Delete(Uid caller_uid, Gid, const std::string& path)
{
    if (!IsValidNandPath(path, false) || !Changeable(path, caller_uid)) return ResultCode::Invalid;
    if (KindOf(path) == Kind::None) return ResultCode::NotFound;
    if (InUse(path)) return ResultCode::InUse;   // (as IOS and Dolphin: not while it is open)
    BeforeChange(path);
    Touched();
    if (IsTemporary(path))
    {
        std::error_code ec;
        fs::remove_all(HostPath(path), ec);
        std::erase_if(m_pending, [&](const auto& p) { return p.first == Key(path) || IsBelow(p.first, Key(path)); });
        TellPlayer();
        if (!ec) return ResultCode::Success;
        LOG_WARN("NAND: could not delete {} ({})", path, ec.message());
        return ResultCode::UnknownError;
    }
    MarkDeleted(path);
    TellPlayer();
    return ResultCode::Success;
}

ResultCode NandHostFileSystem::Rename(Uid caller_uid, Gid, const std::string& old_path, const std::string& new_path)
{
    if (!IsValidNandPath(old_path, false) || !IsValidNandPath(new_path, false) || !Changeable(old_path, caller_uid) ||
        !Changeable(new_path, caller_uid))
    {
        return ResultCode::Invalid;
    }
    const Kind kind = KindOf(old_path);
    if (kind == Kind::None) return ResultCode::NotFound;
    if (old_path == new_path) return ResultCode::Success;
    if (InUse(old_path)) return ResultCode::InUse;   // (as Dolphin: the new name may be open)
    if (KindOf(ParentOf(new_path)) != Kind::Folder) return ResultCode::NotFound;
    // (games write to /tmp and rename into their save folder: both names count)
    BeforeChange(old_path);
    BeforeChange(new_path);
    const fs::path from = HostPath(old_path), to = HostPath(new_path);
    const std::string oldKey = Key(old_path), newKey = Key(new_path);
    Touched();

    // a file: it replaces what is at the new name in one step. If it is whole on the PC it only gets
    // the new name there, which needs no space
    if (kind == Kind::File && oldKey != newKey && !IsDir(to))
    {
        const auto it = m_pending.find(oldKey);
        std::string why;
        if (it == m_pending.end() && !WaitsFor(newKey) && SaveFile_TakePlace(from, to, &why, kBusyWait))
        {
            Detach(new_path);
            m_pending.erase(newKey);
            TellPlayer();
            return ResultCode::Success;
        }
        // else its contents are written there, kept and tried again if they can't. The old name goes
        // only after that
        Content f;
        f.nandPath = new_path;
        if (it != m_pending.end()) f.data = it->second.data;
        else if (!SaveFile_Read(from, f.data)) return ResultCode::AccessDenied;
        Detach(new_path);
        const bool written = WriteOpenFile(f);
        MarkDeleted(old_path, written);
        if (IsTemporary(old_path)) Commit(oldKey);   // (nothing there outlives the game)
        else if (const auto old = m_pending.find(oldKey); !written && old != m_pending.end()) old->second.after = newKey;
        return ResultCode::Success;
    }
    // everything else on the PC's folder itself
    if (!CommitBelow(old_path)) return ResultCode::UnknownError;
    std::error_code ec;
    // On a host that ignores letter case (Windows, macOS) a rename that only changes case sees its
    // own source at the new name
    const SaveWriting writing;   // (between the two renames no folder has the new name: platform/save_gate.h)
    const bool replaces = Exists(to) && !fs::equivalent(from, to, ec);
    fs::path aside;
    if (replaces && !(kind == Kind::File && IsFile(to)))
    {
        // a folder can't be replaced in one step: the old one is put aside, not deleted, until the
        // new one has its name
        // (a name of ours that Recover knows, should the program end just now)
        for (int n = 1; aside.empty() || Exists(aside); n++) aside = FromUtf8(ToUtf8(to) + ".old-save-" + std::to_string(n));
        fs::rename(to, aside, ec);
    }
    ec.clear();
    fs::rename(from, to, ec);
    if (ec)
    {
        LOG_WARN("NAND: could not rename {} to {} ({})", old_path, new_path, ec.message());
        if (!aside.empty()) fs::rename(aside, to, ec);
        return ResultCode::Invalid;
    }
    if (!aside.empty()) fs::remove_all(aside, ec);
    if (oldKey != newKey) Detach(new_path);
    // (deleted or new entries the game had at the new name are gone with it)
    std::erase_if(m_pending, [&](const auto& p) { return p.first == newKey || IsBelow(p.first, newKey); });
    TellPlayer();
    return ResultCode::Success;
}

Result<std::vector<std::string>> NandHostFileSystem::ReadDirectory(Uid, Gid, const std::string& path)
{
    if (!IsValidNandPath(path, true)) return Common::Unexpected{ResultCode::Invalid};
    const Kind kind = KindOf(path);
    if (kind == Kind::None) return Common::Unexpected{ResultCode::NotFound};
    // (a file is "invalid", not "not found": Need for Speed: Nitro tells files from nothing by
    // this, and calls its save corrupted otherwise)
    if (kind == Kind::File) return Common::Unexpected{ResultCode::Invalid};
    std::vector<std::string> names = NamesIn(path);
    // Dolphin's order for entries it has no metadata for (HostBackend/FS.cpp ReadDirectory):
    // descending byte order, so the listing is the same whatever the host's file system is
    std::sort(names.begin(), names.end(), std::greater<>());
    return names;
}

Result<Metadata> NandHostFileSystem::GetMetadata(Uid, Gid, const std::string& path)
{
    if (!IsValidNandPath(path, true)) return Common::Unexpected{ResultCode::Invalid};
    const Kind kind = KindOf(path);
    if (kind == Kind::None) return Common::Unexpected{ResultCode::NotFound};
    Metadata m{};
    m.uid = kOwner;
    m.gid = kGroup;
    m.attribute = 0;
    m.modes = {Mode::ReadWrite, Mode::ReadWrite, Mode::ReadWrite};
    m.is_file = kind == Kind::File;
    if (m.is_file) m.size = (u32)std::min<u64>(SizeOf(path), 0xFFFFFFFFull);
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
    // (a folder that doesn't exist uses nothing: the SDK's NANDCheck adds up system folders a
    // console always has)
    const Kind kind = KindOf(path);
    if (kind == Kind::None) return ExtendedDirectoryStats{0, 0};
    if (kind == Kind::File) return Common::Unexpected{ResultCode::Invalid};
    ExtendedDirectoryStats s{0, 0};
    CountTree(path, s.used_clusters, s.used_inodes);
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
