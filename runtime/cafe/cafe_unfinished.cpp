// SPDX-License-Identifier: GPL-3.0-or-later
#include "cafe_unfinished.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string_view>
#include <thread>

#ifdef _WIN32
#include <windows.h>

#include <fcntl.h>
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include "../log.h"

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace cafe::unfinished
{
namespace
{
constexpr std::chrono::milliseconds kQuiet{ 10000 };
constexpr size_t kMostRemoved = 64;      // removed files kept at once: a game that removes ever new names can't fill the disk
[[maybe_unused]] constexpr int kTries = 15;               // to take a file's place while another program holds it: 20 ms apart

// The console's names are the same in any case (cafe_files.cpp's Locate): "SAVE.sav" and "save.sav" are one file,
// also where the PC tells them apart. So the list goes by names in small letters.
fs::path::string_type Fold(const fs::path& path)
{
    fs::path::string_type text = path.lexically_normal().native();
    for (auto& c : text)
        if (c >= 'A' && c <= 'Z') c = (fs::path::value_type)(c + ('a' - 'A'));
    return text;
}
struct FoldLess
{
    bool operator()(const fs::path& a, const fs::path& b) const { return Fold(a) < Fold(b); }
};
struct Entry
{
    fs::path file;                       // as the game last spelt it
    fs::path work;                       // its new content, not finished yet; empty: it isn't being written
    fs::path hidden;                     // the game removed it: as it is spelt on the PC, where it still is
    bool whole = false;                  // the new content is, but it could not take its place yet
    Clock::time_point placed{};          // when it last took its place, or was begun
    Clock::rep removedAt = 0;            // (oldest first, when there are too many)
};
using Files = std::map<fs::path, Entry, FoldLess>;

std::vector<fs::path> s_folders;
Files s_files;                           // being written, or removed; folders only as removed
std::atomic<Clock::duration::rep> s_lastChange{ 0 };
std::atomic<Clock::duration::rep> s_heldSince{ 0 };     // 0: not paused

constexpr const char* kBeside = ".unfinished~";       // (only where the folder of saves is on another disk than the one beside it)
fs::path Root() { return s_folders.front().parent_path() / "unfinished"; }
bool IsWithin(const fs::path& file, const fs::path& folder)
{
    const fs::path::string_type name = Fold(file), top = Fold(folder);
    return name == top || (name.size() > top.size() && name.compare(0, top.size(), top) == 0 && name[top.size()] == fs::path::preferred_separator);
}
// The same path within `top`, which keeps the folders apart; empty: the file is in none of them
fs::path Mirrored(const fs::path& file, const fs::path& top)
{
    for (const fs::path& folder : s_folders)
    {
        const fs::path inside = file.lexically_relative(folder);
        if (!inside.empty() && *inside.begin() != ".." && *inside.begin() != ".") return top / folder.filename() / inside;
    }
    return {};
}
bool IsThere(const fs::path& file) { std::error_code e; return fs::exists(file, e); }
// The time that counts: it stands still while the game is paused
Clock::time_point Now()
{
    const Clock::rep since = s_heldSince.load();
    return since ? Clock::time_point(Clock::duration(since)) : Clock::now();
}

// Its content is on the disk, not only on its way there
bool Sync(const fs::path& file)
{
#ifdef _WIN32
    const HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const bool good = FlushFileBuffers(h);
    CloseHandle(h);
    return good;
#else
    const int f = open(file.c_str(), O_RDONLY);
    if (f < 0) return false;
    const bool good = !fsync(f) || errno == EINVAL;      // (EINVAL: a file system that can't)
    close(f);
    return good;
#endif
}
// In one step, also while the old one is open (OpenFile lets that be)
std::error_code TakePlace(const fs::path& from, const fs::path& to)
{
#ifdef _WIN32
    std::error_code e;
    for (int tries = 0; tries < kTries; tries++)
    {
        const HANDLE h = CreateFileW(from.c_str(), DELETE | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS /* folders too */, nullptr);
        if (h == INVALID_HANDLE_VALUE) e = std::error_code((int)GetLastError(), std::system_category());
        else
        {
            const std::wstring name = fs::absolute(to).native();
            std::vector<char> room(sizeof(FILE_RENAME_INFO) + name.size() * sizeof(wchar_t));
            auto* info = (FILE_RENAME_INFO*)room.data();
            info->Flags = 0x1 | 0x2;     // FILE_RENAME_FLAG_REPLACE_IF_EXISTS, _POSIX_SEMANTICS (Windows 10 1709 and later)
            info->FileNameLength = (DWORD)(name.size() * sizeof(wchar_t));
            memcpy(info->FileName, name.data(), info->FileNameLength);
            const bool good = SetFileInformationByHandle(h, (FILE_INFO_BY_HANDLE_CLASS)22 /* FileRenameInfoEx */, info, (DWORD)room.size());
            CloseHandle(h);
            // (a file system that doesn't know that way: exFAT, a network drive)
            if (good || MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return {};
            e = std::error_code((int)GetLastError(), std::system_category());
        }
        if (e.value() != ERROR_ACCESS_DENIED && e.value() != ERROR_SHARING_VIOLATION) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));      // (a virus scanner or a backup lets go soon)
    }
    return e;
#else
    std::error_code e;
    fs::rename(from, to, e);
    if (!e)
        if (const int folder = open(to.parent_path().c_str(), O_RDONLY | O_DIRECTORY); folder >= 0)
        {
            fsync(folder);
            close(folder);
        }
    return e;
#endif
}
std::error_code Copy(const fs::path& from, const fs::path& to)
{
    std::error_code e, ignored;
    fs::create_directories(to.parent_path(), e);
    if (!e && fs::file_size(from, ignored) > LargestFile() && !ignored) e = std::make_error_code(std::errc::no_space_on_device);
    if (!e) fs::copy_file(from, to, fs::copy_options::overwrite_existing, e);
    if (e) fs::remove(to, ignored);
    return e;
}
// Its new content, whole, takes the file's place. keep: `work` stays
std::error_code Place(const Entry& entry, bool keep)
{
    std::error_code e, ignored;
    fs::path whole = entry.work;
    if (keep)
    {
        whole = Root() / "part";
        if ((e = Copy(entry.work, whole))) return e;
    }
    if (!Sync(whole)) e = std::make_error_code(std::errc::io_error);
    if (!e) e = TakePlace(whole, entry.file);
    if (e == std::errc::cross_device_link)       // (the folder of saves leads to another disk: a file beside the save first)
    {
        fs::path beside = entry.file;
        beside += kBeside;
        e = Copy(whole, beside);
        if (!e && !Sync(beside)) e = std::make_error_code(std::errc::io_error);
        if (!e) e = TakePlace(beside, entry.file);
        if (e) fs::remove(beside, ignored);
        else if (!keep) fs::remove(whole, ignored);
    }
    if (keep) fs::remove(whole, ignored);
    return e;
}
Entry* Find(const fs::path& file)
{
    const auto it = s_files.find(file);
    return it == s_files.end() ? nullptr : &it->second;
}
// Deletes what the game removed; a folder only when nothing is in it any more
void DeleteHidden(Entry& entry)
{
    std::error_code e;
    fs::remove(entry.hidden, e);
    if (e && IsThere(entry.hidden)) LOG_WARN("A removed file can't be deleted yet: {}", e.message());
    else entry.hidden.clear();
}
void DeleteHiddenWithin(const fs::path& folder)
{
    // (from the deepest up: a folder comes before what is in it)
    for (auto it = s_files.rbegin(); it != s_files.rend(); ++it)
        if (!it->second.hidden.empty() && IsWithin(it->first, folder)) DeleteHidden(it->second);
    std::erase_if(s_files, [](const auto& one) { return one.second.hidden.empty() && one.second.work.empty(); });
}
void Limit()
{
    for (;;)
    {
        Entry* oldest = nullptr;
        size_t removed = 0;
        for (auto& [key, entry] : s_files)
            if (!entry.hidden.empty() && entry.work.empty())
            {
                removed++;
                if (!oldest || entry.removedAt < oldest->removedAt) oldest = &entry;
            }
        if (removed <= kMostRemoved) return;
        const fs::path file = oldest->file;
        DeleteHiddenWithin(file);
        if (Find(file)) return;          // (it can't be deleted now)
    }
}
void RemoveAll(const fs::path& top)
{
    std::error_code e;
    fs::remove_all(top, e);
    if (e) LOG_WARN("Unfinished saves can't be removed yet: {}", e.message());
}
}

void Begin(const std::vector<fs::path>& folders)
{
    s_folders.clear();
    for (const fs::path& folder : folders)
        if (!folder.empty()) s_folders.push_back(folder.has_filename() ? folder : folder.parent_path());
    s_files.clear();
    s_lastChange = 0;
    s_heldSince = 0;
    if (!s_folders.empty()) RemoveAll(Root());
    for (const fs::path& folder : s_folders)
    {
        std::vector<fs::path> left;
        std::error_code e;
        for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, e), end; !e && it != end; it.increment(e))
            if (it->path().extension() == kBeside) left.push_back(it->path());
        for (const fs::path& file : left) fs::remove(file, e);
    }
}

bool IsGone(const fs::path& path)
{
    if (s_files.empty()) return false;
    for (fs::path one = path; ; one = one.parent_path())
    {
        if (const Entry* entry = Find(one); entry && !entry->hidden.empty() && entry->work.empty()) return true;
        if (one == one.parent_path() || std::any_of(s_folders.begin(), s_folders.end(), [&](const fs::path& top) { return Fold(top) == Fold(one); })) return false;
    }
}
bool IsBeingMade(const fs::path& file) { const Entry* entry = Find(file); return entry && !entry->work.empty(); }
fs::path Content(const fs::path& file) { const Entry* entry = Find(file); return entry && !entry->work.empty() ? entry->work : file; }
void AddNew(const fs::path& folder, std::vector<fs::path>& files)
{
    for (const auto& [key, entry] : s_files)
        if (!entry.work.empty() && Fold(entry.file.parent_path()) == Fold(folder) && !IsThere(entry.file)) files.push_back(entry.file);
}

std::error_code Write(const fs::path& file, bool anew)
{
    Entry* entry = Find(file);
    if (entry && !entry->work.empty())
    {
        entry->whole = false;
        return {};
    }
    const fs::path work = Mirrored(file, Root());
    if (work.empty()) return std::make_error_code(std::errc::permission_denied);
    std::error_code e;
    if (anew)
    {
        // (its folder has to be there: that the game makes itself)
        if (!fs::is_directory(file.parent_path(), e)) return std::make_error_code(std::errc::no_such_file_or_directory);
        fs::create_directories(work.parent_path(), e);
        if (!e)
        {
            if (std::FILE* f = OpenFile(work, "w+b")) fclose(f);
            else e = std::make_error_code(std::errc::no_space_on_device);
        }
    }
    else e = Copy(file, work);
    if (e)
    {
        LOG_WARN("There is no place for a new save beside the old one, so the game may not write it: {}", e.message());
        return e;
    }
    if (!entry) entry = &(s_files[file] = Entry{});
    entry->file = file;
    entry->work = work;
    entry->whole = false;
    entry->placed = Now();
    return {};
}
bool Finish(const fs::path& file, bool stillOpen)
{
    Entry* entry = Find(file);
    if (!entry || entry->work.empty()) return true;
    entry->placed = Now();
    if (const std::error_code e = Place(*entry, stillOpen))
    {
        LOG_WARN("A new save can't take the old one's place yet: {}", e.message());
        entry->whole = !stillOpen;       // (Settle tries again; one that is still open comes back here anyway)
        return false;
    }
    // (removed under another spelling: the PC may still have that one)
    if (!entry->hidden.empty() && entry->hidden.native() != entry->file.native())
    {
        std::error_code e;
        if (!fs::equivalent(entry->hidden, entry->file, e)) fs::remove(entry->hidden, e);
    }
    entry->hidden.clear();
    if (!stillOpen) s_files.erase(file);
    return true;
}
void Drop(const fs::path& file)
{
    Entry* entry = Find(file);
    if (!entry || entry->work.empty()) return;
    std::error_code e;
    fs::remove(entry->work, e);
    entry->work.clear();
    entry->hidden.clear();               // (removed only to be written anew, which failed: the old one is there again)
    s_files.erase(file);
}
bool Due(const fs::path& file, std::chrono::milliseconds each)
{
    const Entry* entry = Find(file);
    return entry && !entry->work.empty() && Now() - entry->placed >= each;
}

std::error_code Remove(const fs::path& path)
{
    std::error_code e;
    if (fs::is_directory(path, e))
    {
        bool hides = false;
        for (const auto& one : fs::directory_iterator(path, e))
        {
            if (!IsGone(one.path())) return std::make_error_code(std::errc::directory_not_empty);
            hides = true;
        }
        std::vector<fs::path> inside;
        AddNew(path, inside);
        if (!inside.empty()) return std::make_error_code(std::errc::directory_not_empty);
        if (!hides)
        {
            fs::remove(path, e);
            return e;
        }
    }
    if (e) return e;
    if (const fs::path within = Mirrored(path, Root()); within.empty())
    {
        fs::remove(path, e);
        return e;
    }
    Entry& entry = s_files[path];
    if (!entry.work.empty()) { fs::remove(entry.work, e); entry.work.clear(); }        // (whole, but it couldn't take its place)
    if (!IsThere(path)) { s_files.erase(path); return {}; }
    entry.file = entry.hidden = path;
    entry.removedAt = Clock::now().time_since_epoch().count();
    Limit();
    return {};
}
std::error_code Rename(const fs::path& from, const fs::path& to)
{
    std::error_code e;
    if (const Entry* entry = Find(from); entry && !entry->work.empty())
    {
        Finish(from, false);
        if (Find(from)) return std::make_error_code(std::errc::permission_denied);
    }
    if (Fold(from) != Fold(to))
    {
        if (fs::is_directory(to, e))
        {
            // (put in the place of one the game removed: what that still holds goes now. One with something in it stays)
            if (IsGone(to)) DeleteHiddenWithin(to);
        }
        else if (Entry* old = Find(to))
        {
            if (!old->work.empty()) fs::remove(old->work, e);
            if (!old->hidden.empty() && old->hidden.native() != to.native() && !fs::equivalent(old->hidden, to, e)) fs::remove(old->hidden, e);
            s_files.erase(to);
        }
    }
    e = TakePlace(from, to);
    if (e) return e;
    // what is hidden within a renamed folder goes along
    std::vector<Entry> moved;
    for (const auto& [key, entry] : s_files)
        if (IsWithin(key, from)) moved.push_back(entry);
    for (Entry& entry : moved)
    {
        s_files.erase(entry.file);
        const fs::path inside = entry.file.lexically_relative(from);
        if (!entry.hidden.empty()) entry.hidden = to / entry.hidden.lexically_relative(from);
        entry.file = to / inside;
        s_files[entry.file] = entry;
    }
    return {};
}
void MadeFolder(const fs::path& folder)
{
    if (Entry* entry = Find(folder)) { entry->hidden.clear(); s_files.erase(folder); }
}

void Settle()
{
    if (s_files.empty()) return;
    std::vector<fs::path> again;
    for (const auto& [key, entry] : s_files)
        if (entry.whole && Now() - entry.placed >= std::chrono::seconds(1)) again.push_back(entry.file);
    for (const fs::path& file : again) Finish(file, false);
    std::chrono::milliseconds quiet = kQuiet;
#ifdef CAFE_CHECKS
    if (const char* given = std::getenv("RECOMP_TEST_QUIET")) quiet = std::chrono::milliseconds(std::atoi(given));
#endif
    if (Now() - LastChange() < quiet) return;
    // Each removed file by itself: it is kept while a file in the same folder is still being written (the game
    // isn't done saving there, however long it takes); a log left open in another folder keeps nothing.
    std::vector<fs::path::string_type> busy;
    for (const auto& [key, entry] : s_files)
        if (!entry.work.empty()) busy.push_back(Fold(entry.file.parent_path()));
    std::vector<fs::path> gone;
    for (const auto& [key, entry] : s_files)
        if (!entry.hidden.empty() && entry.work.empty() && std::find(busy.begin(), busy.end(), Fold(entry.file.parent_path())) == busy.end()) gone.push_back(entry.file);
    for (auto it = gone.rbegin(); it != gone.rend(); ++it)
        if (Entry* entry = Find(*it))
        {
            DeleteHidden(*entry);
            if (entry->hidden.empty()) s_files.erase(*it);
        }
}

bool Within(const fs::path& file, const fs::path& folder) { return IsWithin(file, folder); }
fs::path NotSavedFolder() { return s_folders.empty() ? fs::path() : s_folders.front().parent_path() / "not saved"; }

Ended End(bool cutOff)
{
    if (s_folders.empty()) return Ended::Whole;
    if (cutOff) Settle();
    std::error_code e;
    Ended how = Ended::Whole;
    std::vector<fs::path> written;
    for (const auto& [key, entry] : s_files)
        if (!entry.work.empty() && (entry.whole || !cutOff)) written.push_back(entry.file);
        else if (!entry.work.empty()) how = std::max(how, IsThere(entry.file) || !entry.hidden.empty() ? Ended::OldOnesKept : Ended::NewOnesGone);
        else if (cutOff) how = std::max(how, Ended::OldOnesKept);
    for (const fs::path& file : written)
    {
        Finish(file, false);
        const Entry* entry = Find(file);
        if (!entry) continue;
        // (whole, but the old one can't be replaced: the player gets to keep both)
        const fs::path kept = Mirrored(file, NotSavedFolder());
        if (!Copy(entry->work, kept)) how = Ended::NotSaved;
    }
    if (!cutOff)
        for (const fs::path& folder : s_folders) DeleteHiddenWithin(folder);
    s_files.clear();
    RemoveAll(Root());
    return how;
}

std::FILE* OpenFile(const fs::path& path, const char* mode)
{
#ifdef _WIN32
    const bool writes = mode[0] == 'w' || std::string_view(mode).find('+') != std::string_view::npos;
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | (writes ? GENERIC_WRITE : 0), FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 mode[0] == 'w' ? CREATE_ALWAYS : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
    {
        errno = GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND ? ENOENT : GetLastError() == ERROR_TOO_MANY_OPEN_FILES ? EMFILE : EACCES;
        return nullptr;
    }
    const int number = _open_osfhandle((intptr_t)h, writes ? _O_RDWR | _O_BINARY : _O_RDONLY | _O_BINARY);
    if (number < 0) { CloseHandle(h); errno = EMFILE; return nullptr; }
    std::FILE* file = _fdopen(number, writes ? "r+b" : "rb");
    if (!file) { _close(number); errno = EMFILE; }
    return file;
#else
    return fopen(path.c_str(), mode);
#endif
}
uint64_t LargestFile()
{
#ifdef CAFE_CHECKS
    if (const char* full = std::getenv("RECOMP_TEST_DISK_FULL")) return std::strtoull(full, nullptr, 0);
#endif
    return UINT64_MAX;
}

void Changed() { s_lastChange = Clock::now().time_since_epoch().count(); }
Clock::time_point LastChange() { return Clock::time_point(Clock::duration(s_lastChange.load())); }

void Paused(bool held)
{
    const Clock::rep now = Clock::now().time_since_epoch().count();
    if (held)
    {
        Clock::rep none = 0;
        s_heldSince.compare_exchange_strong(none, now);
    }
    else if (const Clock::rep since = s_heldSince.exchange(0)) s_lastChange.fetch_add(now - since);     // (no time has passed for the game)
}
}
