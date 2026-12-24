// SPDX-License-Identifier: GPL-3.0-or-later
// Putting a whole save file in the place of the old one, so that a crash, a full disk, a power cut or another program that has
// the save open never costs both. For every console; only this header, no .cpp file (it includes windows.h on Windows).
//
//   SaveFile_Replace(path, bytes, &why)     the whole save is in memory: written to a new file beside the old one, flushed to the
//                                           disk, renamed over the old one
//   SaveFile_Commit(written, path, &why)    the console wrote the new file itself, beside the old one, and has closed it
//   SaveFile_Open(path, "rb")               a FILE* that is in nobody's way: the save can be replaced while it is open.
//                                           Every handle on a save must be opened like this, readers too (see below)
//   SaveFile_Flush(file)                    what was written through a FILE* is on the disk itself afterwards
//   SaveFile_Read(path, bytes, &there)      a whole file, opened the same way. False with there = true: there is a save, but it can't
//                                           be read now. Never go on as if there were none: the game would write a new one over it
//
// When another program holds the save, the rename is tried again for about a second (a virus scanner or a backup looks at a file
// for a moment). If it still fails, `why` is a sentence for the player and the old save is as it was. What becomes of the new one:
//   by default it is removed, and the caller still has it in memory and tries again later;
//   with SaveFileOptions::keep it stays beside the save as <path>.unsaved-<which save it was to replace>. A console that asks for
//   that calls SaveFile_Recover(path) (or _RecoverFolder) at its next start, before it reads the save, and SaveFile_Forget(path)
//   when the game deletes the save.
// Other files that can lie beside a save: <path>.<letters and digits>.tmp (being written; one that a program left when it was ended
// is removed by a later write, after ten minutes), .unsaved-..., .not-used-N (SaveFile_Recover) and .old-save-N (below). A console
// that shows the game a folder of files leaves out those for which SaveFile_IsHelper is true.
//
// Why the flush: a rename can reach the disk before the data does (ext4 and NTFS allow that order). After a power cut the save is
// there then, and empty.
// Why the close matters: a file stream keeps the last bytes in its buffer and hands them over when it is closed. On a full disk (or
// a network drive, or a quota) it is that last step that fails, and a stream that is only destroyed swallows the error.
// Why SaveFile_Open: on Windows a file that is open can be replaced only if every handle on it allows deleting (FILE_SHARE_DELETE;
// fopen and streams don't) AND the rename has POSIX semantics (MoveFileExW, which std::filesystem::rename calls, has not). Either
// alone fails. The open handle then goes on reading the old file, as on Linux.
// Drives without that rename (FAT, exFAT, many network drives, Windows before 1607): there an open file can't be replaced, only
// renamed. With `keep` the old save is moved aside to <path>.old-save-N for that moment, and SaveFile_Recover brings it back if the
// program was ended just then. Without `keep` nobody would bring it back, so the save is refused while the program has it open.
#pragma once

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

struct SaveFileOptions
{
    bool keep = false;    // the new save stays beside the old one when it can't take its place (SaveFile_Recover)
    int wait_ms = 1000;   // how long the rename is tried again while another program has the save open
};

// Test aids (tools/save_file_test, tools/gci_test); nothing else sets them. True for a .tmp file: its close counts as failed, as if
// the last bytes had not fit on the disk. True for a rename: it fails as if another program held the target.
inline bool (*g_saveFileFailClose)(const std::filesystem::path& tmp) = nullptr;
inline bool (*g_saveFileFailRename)(const std::filesystem::path& from, const std::filesystem::path& to) = nullptr;
// Not 0: the rename with POSIX semantics answers this Windows error, as on a drive that doesn't know it
inline int g_saveFileNoPosixRename = 0;

namespace save_file_detail
{
namespace fs = std::filesystem;

inline fs::path With(const fs::path& p, const std::string& ending)
{
    fs::path out = p;
    out += ending;
    return out;
}

// Windows takes paths of 260 letters and more only in full and with \\?\ in front (some room is left for the endings)
inline fs::path Long(const fs::path& p)
{
#ifdef _WIN32
    std::error_code ec;
    if (p.native().rfind(L"\\\\?\\", 0) == 0 || p.empty()) return p;
    const fs::path full = fs::absolute(p, ec).lexically_normal().make_preferred();
    if (ec || full.native().size() < 170) return p;
    return full.native().rfind(L"\\\\", 0) == 0 ? L"\\\\?\\UNC" + full.native().substr(1) : L"\\\\?\\" + full.native();
#else
    return p;
#endif
}

// A save that is a link to somewhere else stays one: the file it points to is replaced. (If that is on a drive that isn't there now,
// the save is refused: a file in the link's place would hide the old save)
inline fs::path Real(const fs::path& name)
{
    fs::path p = Long(name);
    std::error_code ec;
    for (int i = 0; i < 40 && fs::is_symlink(fs::symlink_status(p, ec)); i++)
    {
        const fs::path to = fs::read_symlink(p, ec);
        if (ec) return p;
        p = p.parent_path() / to;   // (a full path replaces the folder)
    }
    return p;
}

// Only a file or a link is removed: a folder of that name is somebody else's (fs::remove would delete it when it is empty)
inline void RemoveFile(const fs::path& p)
{
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(p, ec);
    if (fs::is_regular_file(st) || fs::is_symlink(st)) fs::remove(p, ec);
}

#ifdef _WIN32
inline std::error_code LastError() { return { (int)GetLastError(), std::system_category() }; }
// somebody else has the file open, or it is just going away: worth another try
inline bool Busy(const std::error_code& ec)
{
    switch (ec.value())
    {
    case ERROR_SHARING_VIOLATION: case ERROR_LOCK_VIOLATION: case ERROR_ACCESS_DENIED: case ERROR_USER_MAPPED_FILE:
    case ERROR_DELETE_PENDING: return true;
    }
    return false;
}
// (a write-protected file gives "access denied" too, and will tomorrow)
inline bool WriteProtected(const fs::path& p)
{
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY);
}
inline HANDLE OpenHandle(const fs::path& p, DWORD access, DWORD how, DWORD flags = FILE_ATTRIBUTE_NORMAL)
{
    return CreateFileW(p.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, how, flags, nullptr);
}
// (some network and made-up drives can't flush: they have nothing more to give)
inline bool FlushHandle(HANDLE h)
{
    if (FlushFileBuffers(h)) return true;
    const DWORD e = GetLastError();
    return e == ERROR_INVALID_FUNCTION || e == ERROR_NOT_SUPPORTED;
}
#else
inline std::error_code LastError() { return { errno, std::generic_category() }; }
inline bool Busy(const std::error_code& ec) { return ec.value() == EBUSY || ec.value() == EINTR || ec.value() == ETXTBSY; }
inline bool WriteProtected(const fs::path&) { return false; }   // (doesn't matter there: a rename needs the folder's permission)
inline bool FlushHandle(int fd)
{
    while (fsync(fd))
        if (errno != EINTR) return errno == EINVAL || errno == ENOTSUP;   // (a file system that can't has nothing more to give)
    return true;
}
#endif

inline const char* const kUnsaved = ".unsaved-";
inline const char* const kOldSave = ".old-save-";
inline const char* const kNotUsed = ".not-used-";
// The first name of this kind that is free
inline fs::path Free(const fs::path& p, const char* ending)
{
    std::error_code ec;
    for (int n = 1;; n++)
        if (const fs::path q = With(p, ending + std::to_string(n)); !fs::exists(fs::symlink_status(q, ec))) return q;
}
// The files beside this save whose names go on like this
inline std::vector<fs::path> Beside(const fs::path& p, const std::string& ending)
{
    std::vector<fs::path> out;
    std::error_code ec;
    const fs::path::string_type start = With(p.filename(), ending).native();
    for (fs::directory_iterator it(p.has_parent_path() ? p.parent_path() : fs::path("."), ec), end; !ec && it != end; it.increment(ec))
        if (it->path().filename().native().compare(0, start.size(), start) == 0) out.push_back(it->path());
    return out;
}

#ifdef _WIN32
// The rename with POSIX semantics
inline std::error_code RenamePosix(const fs::path& from, const fs::path& full)
{
    if (g_saveFileNoPosixRename) return { g_saveFileNoPosixRename, std::system_category() };
    const HANDLE h = OpenHandle(from, DELETE | SYNCHRONIZE, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS);
    if (h == INVALID_HANDLE_VALUE) return LastError();
    // FILE_RENAME_INFO as Windows 10 1607 has it. Written out: headers set to an older Windows don't have the flags
    struct Info
    {
        DWORD flags;
        HANDLE root;
        DWORD bytes;
        WCHAR name[1];
    };
    constexpr DWORD kReplaceIfExists = 1, kPosixSemantics = 2;
    constexpr int kFileRenameInfoEx = 22;
    const std::wstring& name = full.native();
    std::vector<uint64_t> room((offsetof(Info, name) + (name.size() + 1) * sizeof(WCHAR)) / sizeof(uint64_t) + 1);
    Info* info = reinterpret_cast<Info*>(room.data());
    info->flags = kReplaceIfExists | kPosixSemantics;
    info->bytes = (DWORD)(name.size() * sizeof(WCHAR));
    std::memcpy(info->name, name.c_str(), info->bytes);
    const BOOL done = SetFileInformationByHandle(h, (FILE_INFO_BY_HANDLE_CLASS)kFileRenameInfoEx, info, (DWORD)(room.size() * sizeof(uint64_t)));
    const std::error_code ec = done ? std::error_code() : LastError();
    CloseHandle(h);
    return ec;
}
#endif

// One rename that replaces `to` in one step. aside: see the top (drives where an open file can't be replaced)
inline std::error_code RenameOnce(const fs::path& from, const fs::path& to, bool aside)
{
#ifdef _WIN32
    if (g_saveFileFailRename && g_saveFileFailRename(from, to)) return { ERROR_SHARING_VIOLATION, std::system_category() };
    std::error_code ec;
    const fs::path full = Long(fs::absolute(to, ec));
    if (ec) return ec;
    const std::error_code posix = RenamePosix(from, full);
    if (!posix) return posix;
    // a drive that doesn't know this call, or an older Windows. They answer all sorts of errors, "access denied" too
    if (MoveFileExW(from.c_str(), full.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return {};
    ec = LastError();
    if (!aside || posix.value() == ERROR_SHARING_VIOLATION || !Busy(ec) || WriteProtected(to)) return ec;
    const fs::path old = Free(full, kOldSave);
    if (!MoveFileExW(full.c_str(), old.c_str(), MOVEFILE_WRITE_THROUGH)) return ec;
    if (MoveFileExW(from.c_str(), full.c_str(), MOVEFILE_WRITE_THROUGH))
    {
        RemoveFile(old);
        return {};
    }
    ec = LastError();
    for (int i = 0; i < 100 && !MoveFileExW(old.c_str(), full.c_str(), MOVEFILE_WRITE_THROUGH); i++) Sleep(10);
    return ec;
#else
    (void)aside;
    if (g_saveFileFailRename && g_saveFileFailRename(from, to)) return { EBUSY, std::generic_category() };
    return ::rename(from.c_str(), to.c_str()) ? LastError() : std::error_code();
#endif
}

// The same, tried again while somebody else has one of the files open
inline std::error_code Rename(const fs::path& from, const fs::path& to, int wait_ms, bool aside = false)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    for (int pause = 5;; pause = pause < 40 ? pause * 2 : 40)
    {
        const std::error_code ec = RenameOnce(from, to, aside);
        if (!ec || !Busy(ec) || WriteProtected(to) || std::chrono::steady_clock::now() >= until) return ec;
        std::this_thread::sleep_for(std::chrono::milliseconds(pause));
    }
}

// The folder's list of names is on the disk too (NTFS keeps a log of renames itself)
inline void FlushFolder(const fs::path& folder)
{
#ifndef _WIN32
    const int fd = ::open(folder.empty() ? "." : folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return;
    fsync(fd);
    ::close(fd);
#else
    (void)folder;
#endif
}

// Which save lies under this name now: "new" (none), or its size and time. "": can't be told
inline std::string Which(const fs::path& p)
{
    std::error_code ec;
    const fs::file_status st = fs::status(p, ec);
    if (st.type() == fs::file_type::not_found) return "new";
    if (!fs::is_regular_file(st)) return "";
    const uintmax_t size = fs::file_size(p, ec);
    if (ec) return "";
    const auto time = fs::last_write_time(p, ec);
    if (ec) return "";
    char text[64];
    std::snprintf(text, sizeof text, "%llx-%llx", (unsigned long long)size, (unsigned long long)time.time_since_epoch().count());
    return text;
}

// What an earlier write moved aside: comes back if there is no save now (the program was ended just then), else it is done with
inline void BringBack(const fs::path& to)
{
    std::vector<fs::path> old = Beside(to, kOldSave);
    std::error_code ec;
    if (old.empty()) return;
    std::sort(old.begin(), old.end(), [](const fs::path& a, const fs::path& b) {
        std::error_code e;
        return fs::last_write_time(a, e) > fs::last_write_time(b, e);
    });
    for (const fs::path& p : old)
    {
        const fs::file_status st = fs::symlink_status(to, ec);
        if (st.type() == fs::file_type::not_found) Rename(p, to, 1000);
        else if (fs::exists(st)) RemoveFile(p);
    }
}

// A new file beside the save for one write alone: no other write, of this program or another, has the same one, and no link that
// lies there is followed
inline std::FILE* CreateBeside(const fs::path& to, fs::path& tmp)
{
    static std::atomic<unsigned> s_count{ 0 };
#ifdef _WIN32
    const unsigned long id = GetCurrentProcessId();
#else
    const unsigned long id = (unsigned long)getpid();
#endif
    for (int i = 0; i < 1000; i++)   // (a taken name: an ended program had the same number)
    {
        char ending[48];
        std::snprintf(ending, sizeof ending, ".%lx-%x.tmp", id, s_count++);
        tmp = With(to, ending);
#ifdef _WIN32
        const HANDLE h = OpenHandle(tmp, GENERIC_WRITE, CREATE_NEW);
        if (h == INVALID_HANDLE_VALUE)
        {
            const DWORD e = GetLastError();
            if (e == ERROR_FILE_EXISTS || e == ERROR_ALREADY_EXISTS || (e == ERROR_ACCESS_DENIED && GetFileAttributesW(tmp.c_str()) != INVALID_FILE_ATTRIBUTES)) continue;
            break;
        }
        const int fd = _open_osfhandle((intptr_t)h, _O_BINARY);
        std::FILE* f = fd < 0 ? nullptr : _fdopen(fd, "wb");
        if (!f) fd < 0 ? (void)CloseHandle(h) : (void)_close(fd);
#else
        const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
        if (fd < 0)
        {
            if (errno == EEXIST) continue;
            break;
        }
        struct stat old;   // a save that only its owner may read stays so
        if (!::stat(to.c_str(), &old) && S_ISREG(old.st_mode)) (void)!::fchmod(fd, old.st_mode & 0777);
        std::FILE* f = ::fdopen(fd, "wb");
        if (!f) ::close(fd);
#endif
        if (!f) RemoveFile(tmp), tmp.clear();
        return f;
    }
    tmp.clear();
    return nullptr;
}

// Is this what follows the save's name in a file of CreateBeside's? (.tmp alone: what earlier versions wrote)
template <class String>
bool IsTmp(const String& s)
{
    const std::string end = ".tmp";
    if (s.size() < end.size() || !std::equal(end.begin(), end.end(), s.end() - (std::ptrdiff_t)end.size())) return false;
    if (s.size() == end.size()) return true;
    bool line = false;
    for (size_t i = 1; i + end.size() < s.size(); i++)
        if (s[i] == '-' && !line && i > 1) line = true;
        else if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return false;
    return line && s[0] == '.';
}

// Removes what ended programs left of their writes. Another program may be writing just now: only files that are ten minutes older
// than `now`, a file that was made a moment ago (the drive's clock may not be this computer's)
inline void RemoveLeftOvers(const fs::path& to, const fs::path& now)
{
    std::error_code ec, e;
    const auto time = fs::last_write_time(now, ec);
    if (ec) return;
    const size_t name = to.filename().native().size();
    for (const fs::path& p : Beside(to, "."))
        if (IsTmp(p.filename().native().substr(name)) && fs::is_regular_file(fs::symlink_status(p, e)) &&
            fs::last_write_time(p, e) < time - std::chrono::minutes(10) && !e) RemoveFile(p);
}

// Flushes a file that is closed already. Tried again while somebody (a virus scanner) reads it and lets nobody write
inline std::error_code FlushClosed(const fs::path& p, int wait_ms)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    for (;;)
    {
#ifdef _WIN32
        const HANDLE h = OpenHandle(p, GENERIC_WRITE, OPEN_EXISTING);
        std::error_code ec = h == INVALID_HANDLE_VALUE ? LastError() : std::error_code();
        if (!ec)
        {
            if (!FlushHandle(h)) ec = LastError();
            CloseHandle(h);
            return ec;
        }
#else
        const int fd = ::open(p.c_str(), O_WRONLY | O_CLOEXEC);
        std::error_code ec = fd < 0 ? LastError() : std::error_code();
        if (!ec)
        {
            if (!FlushHandle(fd)) ec = LastError();
            if (::close(fd) && !ec) ec = LastError();
            return ec;
        }
#endif
        if (!Busy(ec) || WriteProtected(p) || std::chrono::steady_clock::now() >= until) return ec;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

// A second whole copy of `from` under the name `to`, for a file that somebody has open so that it can't be renamed
inline bool CopyTo(const fs::path& from, const fs::path& to)
{
    fs::path tmp;
    std::FILE* out = CreateBeside(to, tmp);
    if (!out) return false;
    std::FILE* in = nullptr;
#ifdef _WIN32
    if (const HANDLE h = OpenHandle(from, GENERIC_READ, OPEN_EXISTING); h != INVALID_HANDLE_VALUE)
    {
        const int fd = _open_osfhandle((intptr_t)h, _O_BINARY | _O_RDONLY);
        in = fd < 0 ? nullptr : _fdopen(fd, "rb");
    }
#else
    in = std::fopen(from.c_str(), "rb");
#endif
    bool good = in != nullptr;
    std::vector<uint8_t> part(1 << 16);
    for (size_t n; good && (n = std::fread(part.data(), 1, part.size(), in)) > 0;) good = std::fwrite(part.data(), 1, n, out) == n;
    good = good && !std::ferror(in) && !std::fflush(out);
#ifdef _WIN32
    good = good && FlushHandle((HANDLE)_get_osfhandle(_fileno(out)));
#else
    good = good && FlushHandle(fileno(out));
#endif
    if (in) std::fclose(in);
    good = !std::fclose(out) && good && !Rename(tmp, to, 200);
    if (!good) RemoveFile(tmp);
    return good;
}

// `written` is whole, flushed and closed: puts it in the save's place, or keeps or removes it
inline bool Put(const fs::path& written, const fs::path& to, std::string* error, const SaveFileOptions& options, std::error_code ec = {})
{
    const std::string which = Which(to);
    if (!ec) ec = Rename(written, to, options.wait_ms, options.keep);
    if (!ec)
    {
        FlushFolder(to.parent_path());
        if (!which.empty()) RemoveFile(With(to, kUnsaved + which));   // (an earlier one that was kept: this one is newer)
        return true;
    }
    std::string why = WriteProtected(to) ? "the old save is write-protected"
                      : Busy(ec)         ? "another program has the save open, so the new one could not take its place"
                                         : "the new save could not take the old one's place (" + ec.message() + ")";
    // Under a name of its own a kept file is always whole: a .tmp file may have been cut off. (Not when the save's name is taken by
    // something that isn't a file)
    if (options.keep && !which.empty())
        if (const fs::path kept = With(to, kUnsaved + which); !Rename(written, kept, 200) || CopyTo(written, kept))
        {
            FlushFolder(to.parent_path());
            why += "; it is kept beside it and used at the next start";
        }
    RemoveFile(written);
    if (error) *error = why;
    return false;
}
}   // namespace save_file_detail

// Is this file one that this header put beside a save (see the top)? For consoles that show the game a folder of files
inline bool SaveFile_IsHelper(const std::filesystem::path& path)
{
    using namespace save_file_detail;
    const fs::path::string_type name = path.filename().native();
    for (const char* mark : { kUnsaved, kOldSave, kNotUsed })
        if (const size_t at = name.rfind(fs::path(mark).native()); at != fs::path::string_type::npos && at > 0) return true;
    for (size_t at = name.find('.', 1); at != fs::path::string_type::npos; at = name.find('.', at + 1))
        if (name.size() - at > 4 && IsTmp(name.substr(at))) return true;
    return false;
}

// fopen for a save: "rb", "wb", "r+b", "w+b", "ab" or "a+b". nullptr: errno says why
inline std::FILE* SaveFile_Open(const std::filesystem::path& path, const char* mode)
{
#ifdef _WIN32
    const bool plus = std::strchr(mode, '+') != nullptr;
    const char kind = mode[0];
    const DWORD access = kind == 'r' && !plus ? GENERIC_READ : plus ? GENERIC_READ | GENERIC_WRITE : GENERIC_WRITE;
    const HANDLE h = save_file_detail::OpenHandle(save_file_detail::Long(path), access, kind == 'r' ? OPEN_EXISTING : kind == 'w' ? CREATE_ALWAYS : OPEN_ALWAYS);
    if (h == INVALID_HANDLE_VALUE)
    {
        const DWORD e = GetLastError();
        errno = e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? ENOENT : e == ERROR_DISK_FULL ? ENOSPC : EACCES;
        return nullptr;
    }
    const int fd = _open_osfhandle((intptr_t)h, _O_BINARY | (kind == 'a' ? _O_APPEND : 0) | (kind == 'r' && !plus ? _O_RDONLY : 0));
    if (fd < 0)
    {
        CloseHandle(h);
        return nullptr;
    }
    std::FILE* f = _fdopen(fd, mode);
    if (!f) _close(fd);
    return f;
#else
    return std::fopen(path.c_str(), mode);
#endif
}

// Everything written through this FILE* so far is on the disk itself. False: a write failed, or the disk is full
inline bool SaveFile_Flush(std::FILE* f)
{
    if (std::fflush(f) || std::ferror(f)) return false;
#ifdef _WIN32
    return save_file_detail::FlushHandle((HANDLE)_get_osfhandle(_fileno(f)));
#else
    return save_file_detail::FlushHandle(fileno(f));
#endif
}

// The whole file, tried again for up to a second while another program lets nobody read it. False (and bytes is empty): there is none,
// or, with *there = true, there is something but it can't be read
inline bool SaveFile_Read(const std::filesystem::path& path, std::vector<uint8_t>& bytes, bool* there = nullptr)
{
    using namespace save_file_detail;
    const fs::path p = Long(path);
    std::error_code ec;
    bytes.clear();
    const fs::file_status st = fs::status(p, ec);
    if (there) *there = st.type() != fs::file_type::not_found;
    if (!fs::is_regular_file(st) && st.type() != fs::file_type::unknown) return false;   // (a folder opens like a file on Linux)
    std::FILE* f = SaveFile_Open(p, "rb");
#ifdef _WIN32
    for (int i = 0; !f && errno == EACCES && i < 50; i++) Sleep(20), f = SaveFile_Open(p, "rb");
#endif
    if (!f) return false;
    // (the size of what is open: the name may lead to a newer save by now)
    bool whole = !std::fseek(f, 0, SEEK_END);
    const long size = whole ? std::ftell(f) : -1;
    whole = size >= 0 && !std::fseek(f, 0, SEEK_SET);
    if (whole) bytes.resize((size_t)size);
    whole = whole && (!size || std::fread(bytes.data(), 1, bytes.size(), f) == bytes.size()) && !std::ferror(f);
    std::fclose(f);
    if (!whole) bytes.clear();
    return whole;
}

// Puts a file that the caller wrote beside the save (in the same folder) and has closed in the save's place: flushed to the disk,
// then renamed over it. True: `written` is the save now. False: the old save is as it was, `written` is gone (or kept, see
// SaveFileOptions) and error says why
inline bool SaveFile_Commit(const std::filesystem::path& written, const std::filesystem::path& path, std::string* error = nullptr,
                            const SaveFileOptions& options = {})
{
    using namespace save_file_detail;
    const fs::path from = Long(written);
    const std::error_code ec = FlushClosed(from, options.wait_ms);
    if (ec && !Busy(ec))
    {
        if (error) *error = "the save could not be written to the disk itself (" + ec.message() + ")";
        RemoveFile(from);
        return false;
    }
    return Put(from, Real(path), error, options, ec);
}

// The whole save: written to a new file beside the old one, then put in its place as SaveFile_Commit does
inline bool SaveFile_Replace(const std::filesystem::path& path, const void* bytes, size_t size, std::string* error = nullptr,
                             const SaveFileOptions& options = {})
{
    using namespace save_file_detail;
    const fs::path to = Real(path);
    fs::path tmp;
    std::FILE* f = CreateBeside(to, tmp);
    const auto fail = [&](const char* why) {
        if (error) *error = why;
        if (!tmp.empty()) RemoveFile(tmp);
        return false;
    };
    if (!f) return fail("the temporary file could not be created");
    RemoveLeftOvers(to, tmp);
    const bool written = !size || std::fwrite(bytes, 1, size, f) == size;
    const bool flushed = written && SaveFile_Flush(f);
    const bool closed = std::fclose(f) == 0;
    if (!written) return fail("the save could not be written (is the disk full?)");
    if (!flushed || !closed || (g_saveFileFailClose && g_saveFileFailClose(tmp)))
        return fail("the end of the save could not be written (is the disk full?)");
    std::error_code ec;
    const uintmax_t there = fs::file_size(tmp, ec);
    if (ec || there != size) return fail("the written file is shorter than the save");
    return Put(tmp, to, error, options);
}
inline bool SaveFile_Replace(const std::filesystem::path& path, const std::vector<uint8_t>& bytes, std::string* error = nullptr,
                             const SaveFileOptions& options = {})
{
    return SaveFile_Replace(path, bytes.data(), bytes.size(), error, options);
}

// What SaveFile_Recover found
struct SaveFileFound
{
    enum State
    {
        Restored,   // the kept save is the save now
        Waiting,    // the save still can't be replaced: `file` holds the newer one. Read that; the next write puts it right
        NotUsed,    // somebody replaced or removed the save since: that counts. The kept one is `file` now and not looked at again
    } state;
    std::filesystem::path save, file;
};

// At a start, before saves are read: puts what SaveFileOptions::keep left in this folder in its place, if the save is still the one
// it was to replace. only: that save alone (empty: all of them). Tell the player what was found
inline std::vector<SaveFileFound> SaveFile_RecoverFolder(const std::filesystem::path& folder, const std::filesystem::path& only = {},
                                                         int wait_ms = 1000)
{
    using namespace save_file_detail;
    std::vector<SaveFileFound> out;
    std::vector<fs::path> kept, aside;
    std::error_code ec;
    for (fs::directory_iterator it(folder.empty() ? fs::path(".") : Long(folder), ec), end; !ec && it != end; it.increment(ec))
    {
        const fs::path::string_type name = it->path().filename().native();
        if (name.find(fs::path(kUnsaved).native()) != fs::path::string_type::npos) kept.push_back(it->path());
        const size_t at = name.rfind(fs::path(kOldSave).native());
        if (at != fs::path::string_type::npos && at > 0) aside.push_back(it->path().parent_path() / fs::path(name.substr(0, at)));
    }
    for (const fs::path& save : aside)
        if (only.empty() || save.filename() == only.filename()) BringBack(save);
    for (const fs::path& file : kept)
    {
        const fs::path::string_type name = file.filename().native(), mark = fs::path(kUnsaved).native();
        const size_t at = name.rfind(mark);
        const fs::path save = file.parent_path() / fs::path(name.substr(0, at));
        if ((!only.empty() && save.filename() != only.filename()) || !fs::is_regular_file(file, ec)) continue;
        if (fs::path(name.substr(at + mark.size())) == fs::path(Which(save)))
        {
            const bool done = !Rename(file, save, wait_ms);
            if (done) FlushFolder(folder);
            out.push_back({ done ? SaveFileFound::Restored : SaveFileFound::Waiting, save, file });
            continue;
        }
        const fs::path name2 = Free(save, kNotUsed);
        if (!Rename(file, name2, 200)) out.push_back({ SaveFileFound::NotUsed, save, name2 });
    }
    return out;
}
inline std::vector<SaveFileFound> SaveFile_Recover(const std::filesystem::path& path, int wait_ms = 1000)
{
    const std::filesystem::path real = save_file_detail::Real(path);
    return SaveFile_RecoverFolder(real.parent_path(), real, wait_ms);
}

// The game deleted this save: nothing kept for it may come back. Call it before the save itself is removed
inline void SaveFile_Forget(const std::filesystem::path& path)
{
    using namespace save_file_detail;
    const fs::path to = Real(path);
    for (const std::string& which : { Which(to), std::string("new") })
        if (!which.empty()) RemoveFile(With(to, kUnsaved + which));
    for (const fs::path& p : Beside(to, kOldSave)) RemoveFile(p);
}
