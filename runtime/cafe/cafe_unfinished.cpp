// SPDX-License-Identifier: GPL-3.0-or-later
#include "cafe_unfinished.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <fstream>
#include <map>

#include "../log.h"

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace cafe::unfinished
{
namespace
{
constexpr std::chrono::milliseconds kQuiet{ 10000 };
constexpr size_t kMostRemoved = 64;      // removed files kept aside at once: a game that removes ever new names can't fill the disk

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
    fs::path copy;                       // what it was before; empty: it is new
    bool restore = false;                // what is there is broken (putting back failed): the copy comes back unless the game makes it whole
    Clock::rep removedAt = 0;            // (oldest first, when there are too many)
};
using Files = std::map<fs::path, Entry, FoldLess>;

std::vector<fs::path> s_folders;
// A file with a copy that isn't there itself was removed.
Files s_files;
// Copies of saves that are whole, but that could not be removed (another program holds them): each has a mark,
// so that the next start doesn't put it back over the new save. Tried again before every request.
std::vector<fs::path> s_stale;
std::atomic<Clock::duration::rep> s_lastChange{ 0 };
std::atomic<Clock::duration::rep> s_heldSince{ 0 };     // 0: not paused

fs::path CopiesOf(const fs::path& folder) { return folder.parent_path() / "unfinished" / folder.filename(); }
fs::path Root() { return CopiesOf(s_folders.front()).parent_path(); }
// Where the mark of a stale copy lies: the same path, in a folder of marks
fs::path MarkOf(const fs::path& copy) { return Root() / "done~" / copy.lexically_relative(Root()); }
bool IsWithin(const fs::path& file, const fs::path& folder)
{
    const fs::path::string_type name = Fold(file), top = Fold(folder);
    return name == top || (name.size() > top.size() && name.compare(0, top.size(), top) == 0 && name[top.size()] == fs::path::preferred_separator);
}

// Where the copy of a file belongs: the same path within its folder's copies, so that it can be put back
// without a list. Empty: the file is in none of the folders.
fs::path CopyOf(const fs::path& file)
{
    for (const fs::path& folder : s_folders)
    {
        const fs::path inside = file.lexically_relative(folder);
        if (!inside.empty() && *inside.begin() != ".." && *inside.begin() != ".") return CopiesOf(folder) / inside;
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
bool IsStale(const fs::path& copy)
{
    return std::any_of(s_stale.begin(), s_stale.end(), [&](const fs::path& stale) { return Fold(stale) == Fold(copy); });
}
// A copy that is wanted again: no mark, not stale
void Unstale(const fs::path& copy)
{
    std::erase_if(s_stale, [&](const fs::path& stale) { return Fold(stale) == Fold(copy); });
    std::error_code ignored;
    fs::remove(MarkOf(copy), ignored);
}
// The save is whole: its copy goes. If it can't, it is marked, and tried again later.
void DropCopy(const fs::path& copy)
{
    std::error_code e;
    fs::remove(copy, e);
    if (!IsThere(copy)) { Unstale(copy); return; }
    LOG_WARN("The copy of a finished save could not be removed yet ({}): RecompArch tries again", e.message());
    const fs::path mark = MarkOf(copy);
    fs::create_directories(mark.parent_path(), e);
    std::ofstream{ mark };
    if (!IsThere(mark)) LOG_ERROR("A copy of a finished save could not be marked as such: the next start may put the older save back");
    if (!IsStale(copy)) s_stale.push_back(copy);
}
void RetryStale()
{
    std::erase_if(s_stale, [](const fs::path& copy) {
        std::error_code e;
        fs::remove(copy, e);
        if (IsThere(copy)) return false;
        fs::remove(MarkOf(copy), e);
        return true;
    });
}
// In two steps, so that a copy that is there is always a whole one
std::error_code MakeCopy(const fs::path& file, const fs::path& copy)
{
    const fs::path part = Root() / "part";
    std::error_code e, ignored;
    fs::create_directories(copy.parent_path(), e);
    if (!e && fs::file_size(file, ignored) > LargestFile() && !ignored) e = std::make_error_code(std::errc::no_space_on_device);
    if (!e) fs::copy_file(file, part, fs::copy_options::overwrite_existing, e);
    if (!e) fs::rename(part, copy, e);
    if (e)
    {
        LOG_WARN("A save could not be copied, so the game may not change it: {}", e.message());
        fs::remove(part, ignored);
    }
    else Unstale(copy);
    return e;
}
bool PutBack(const fs::path& copy, const fs::path& file)
{
    std::error_code e;
    fs::create_directories(file.parent_path(), e);
    fs::rename(copy, file, e);        // (takes the place of what is there)
    if (e == std::errc::cross_device_link)        // (the folder of saves leads to another disk)
    {
        fs::copy_file(copy, file, fs::copy_options::overwrite_existing, e);
        std::error_code ignored;
        if (!e) fs::remove(copy, ignored);
    }
    if (e) LOG_ERROR("A save that was not finished could not be put back: {}", e.message());
    return !e;
}
void RemoveEmptyFolders(const fs::path& top)
{
    std::error_code e;
    std::vector<fs::path> inside;
    for (const auto& entry : fs::recursive_directory_iterator(top, e))
        if (entry.is_directory(e)) inside.push_back(entry.path());
    for (auto k = inside.rbegin(); k != inside.rend(); ++k) fs::remove(*k, e);
    fs::remove(top, e);
}
void RemoveFolders()
{
    if (s_folders.empty()) return;
    // (only empty ones: a copy that could not be put back or removed stays)
    for (const fs::path& folder : s_folders) RemoveEmptyFolders(CopiesOf(folder));
    RemoveEmptyFolders(Root() / "done~");
    std::error_code e;
    fs::remove(Root(), e);
}
bool IsRemoved(const Entry& entry) { return !entry.copy.empty() && !entry.restore && !IsThere(entry.file); }
// Too many removed files kept aside: the oldest are gone for good
void Limit()
{
    for (;;)
    {
        auto oldest = s_files.end();
        size_t removed = 0;
        for (auto it = s_files.begin(); it != s_files.end(); ++it)
            if (IsRemoved(it->second))
            {
                removed++;
                if (oldest == s_files.end() || it->second.removedAt < oldest->second.removedAt) oldest = it;
            }
        if (removed <= kMostRemoved) return;
        DropCopy(oldest->second.copy);
        s_files.erase(oldest);
    }
}
}

void Begin(const std::vector<fs::path>& folders)
{
    s_folders.clear();
    for (const fs::path& folder : folders)
        if (!folder.empty()) s_folders.push_back(folder.has_filename() ? folder : folder.parent_path());
    s_files.clear();
    s_stale.clear();
    s_lastChange = 0;
    s_heldSince = 0;
    if (s_folders.empty()) return;
    std::error_code e;
    for (const fs::path& folder : s_folders)
    {
        std::vector<fs::path> copies;
        for (const auto& entry : fs::recursive_directory_iterator(CopiesOf(folder), e))
            if (entry.is_regular_file(e)) copies.push_back(entry.path());
        for (const fs::path& copy : copies)
        {
            const fs::path file = folder / copy.lexically_relative(CopiesOf(folder));
            if (IsThere(MarkOf(copy)))        // (the save after it was whole: this one only couldn't be removed then)
            {
                DropCopy(copy);
                continue;
            }
            if (PutBack(copy, file)) LOG_WARN("The game was ended while it was saving: the save before that is back");
            // (else what is there must never be copied over the good copy: it comes back at the end, or at the next start)
            else s_files[file] = Entry{ file, copy, true };
        }
    }
    // (marks whose copy is gone)
    std::vector<fs::path> marks;
    for (const auto& entry : fs::recursive_directory_iterator(Root() / "done~", e))
        if (entry.is_regular_file(e)) marks.push_back(entry.path());
    for (const fs::path& mark : marks)
        if (!IsThere(Root() / mark.lexically_relative(Root() / "done~"))) fs::remove(mark, e);
    fs::remove(Root() / "part", e);
    RemoveFolders();
}

std::error_code Changes(const fs::path& file)
{
    if (const auto it = s_files.find(file); it != s_files.end())
    {
        it->second.file = file;
        return {};
    }
    std::error_code e;
    if (!fs::exists(file, e))
    {
        if (!e) s_files.emplace(file, Entry{ file });       // (an error: nobody knows whether there is one)
        return e;
    }
    const fs::path copy = CopyOf(file);
    if (copy.empty()) return {};
    e = MakeCopy(file, copy);
    if (!e) s_files[file] = Entry{ file, copy };
    return e;
}

std::error_code Remove(const fs::path& file)
{
    std::error_code e;
    const auto it = s_files.find(file);
    const fs::path copy = CopyOf(file);
    if (it != s_files.end() || copy.empty() || fs::is_directory(file, e))
    {
        fs::remove(file, e);
        if (e || it == s_files.end()) return e;
        if (it->second.copy.empty()) s_files.erase(it);     // (new, and gone again)
        else
        {
            // (what was there before stays aside, as if the game had removed that)
            it->second.file = file;
            it->second.restore = false;
            it->second.removedAt = Clock::now().time_since_epoch().count();
            Limit();
        }
        return e;
    }
    fs::create_directories(copy.parent_path(), e);
    if (!e) fs::rename(file, copy, e);
    if (e == std::errc::cross_device_link)
    {
        e = MakeCopy(file, copy);
        if (!e) fs::remove(file, e);
        std::error_code ignored;
        if (e) fs::remove(copy, ignored);
    }
    if (!e)
    {
        Unstale(copy);
        s_files[file] = Entry{ file, copy, false, Clock::now().time_since_epoch().count() };
        Limit();
    }
    return e;
}

void Settle()
{
    RetryStale();
    std::chrono::milliseconds quiet = kQuiet;
#ifdef CAFE_CHECKS
    if (const char* given = std::getenv("RECOMP_TEST_QUIET")) quiet = std::chrono::milliseconds(std::atoi(given));
#endif
    if (s_files.empty() || Now() - LastChange() < quiet) return;
    // Each removed file by itself: it is kept while a file in the same folder is still being written (the game
    // isn't done saving there, however long it takes); a log left open in another folder keeps nothing.
    std::vector<fs::path::string_type> busy;
    for (const auto& [key, entry] : s_files)
        if (IsThere(entry.file)) busy.push_back(Fold(entry.file.parent_path()));
    for (auto it = s_files.begin(); it != s_files.end();)
    {
        const Entry& entry = it->second;
        const bool gone = !entry.restore && !IsThere(entry.file);
        if (gone && std::find(busy.begin(), busy.end(), Fold(entry.file.parent_path())) == busy.end())
        {
            if (!entry.copy.empty()) DropCopy(entry.copy);
            it = s_files.erase(it);
        }
        else ++it;
    }
}

void Done(const fs::path& file)
{
    const auto it = s_files.find(file);
    if (it == s_files.end()) return;
    if (!it->second.copy.empty() && !IsThere(file)) return;       // (removed; the new one could not even be begun)
    if (!it->second.copy.empty()) DropCopy(it->second.copy);
    s_files.erase(it);
}

void Renamed(const fs::path& from, const fs::path& to)
{
    Done(from);
    // (a folder put in the place of another: what was removed from the old one is replaced by what is there now)
    std::vector<fs::path> within;
    for (const auto& [key, entry] : s_files)
        if (IsWithin(entry.file, to)) within.push_back(entry.file);
    for (const fs::path& file : within) Done(file);
}

bool Within(const fs::path& file, const fs::path& folder) { return IsWithin(file, folder); }

void Undo(const fs::path& file)
{
    const auto it = s_files.find(file);
    if (it == s_files.end()) return;
    // (a new one stays as it is; an old one that can't be put back now comes back later, and isn't copied over meanwhile)
    if (it->second.copy.empty() || PutBack(it->second.copy, it->second.file)) s_files.erase(it);
    else it->second.restore = true;
}

Ended End(bool cutOff)
{
    if (cutOff) Settle();
    std::error_code e;
    Ended how = Ended::Whole;
    for (const auto& [key, entry] : s_files)
    {
        if (!cutOff && !entry.restore) { if (!entry.copy.empty()) DropCopy(entry.copy); }
        else if (entry.copy.empty()) { fs::remove(entry.file, e); how = std::max(how, Ended::NewOnesGone); }
        else if (PutBack(entry.copy, entry.file)) { if (cutOff) how = std::max(how, Ended::OldOnesBack); }
        else how = std::max(how, Ended::OldOnesMissing);
    }
    s_files.clear();
    RetryStale();
    RemoveFolders();
    return how;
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
