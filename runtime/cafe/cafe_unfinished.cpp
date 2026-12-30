// SPDX-License-Identifier: GPL-3.0-or-later
#include "cafe_unfinished.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <map>
#include <mutex>
#include <utility>

#include "../platform/save_file.h"

#include "../log.h"

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace cafe::unfinished
{
namespace
{
constexpr std::chrono::milliseconds kQuiet{ 10000 };
constexpr size_t kMostRemoved = 64;      // removed files kept at once: a game that removes ever new names can't fill the disk
constexpr int kWait = 100;                // milliseconds: to take a file's place while another program holds it (it is tried again each second)
constexpr int kWaitAtEnd = 400;          // for all files together at the end: Stop has to be through soon
constexpr std::chrono::seconds kTrouble{ 3 };            // that long a virus scanner may take without a word to the player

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
    bool placedOpen = false;             // it took its place already, but the game went on with it
    Clock::time_point placed{};          // when it last took its place, or tried to, or was begun
    Clock::time_point failing{};         // since when it can't take its place; 0: it can
    Clock::rep removedAt = 0;            // (oldest first, when there are too many)
};
using Files = std::map<fs::path, Entry, FoldLess>;

std::vector<fs::path> s_folders;
Files s_files;                           // being written, or removed; folders only as removed
std::atomic<Clock::duration::rep> s_lastChange{ 0 };
std::atomic<bool> s_stopping{ false };
std::mutex s_clock;                      // for the next two
Clock::time_point s_heldSince{};         // 0: not paused
Clock::duration s_paused{};              // so long in all
std::string s_trouble;
bool s_troubleTold = false;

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
std::string NameOf(const fs::path& file) { const std::u8string name = file.filename().u8string(); return { name.begin(), name.end() }; }
bool IsThere(const fs::path& file) { std::error_code e; return fs::exists(file, e); }
std::error_code Copy(const fs::path& from, const fs::path& to)
{
    std::error_code e, ignored;
    fs::create_directories(to.parent_path(), e);
    if (!e && fs::file_size(from, ignored) > LargestFile() && !ignored) e = std::make_error_code(std::errc::no_space_on_device);
    if (!e) fs::copy_file(from, to, fs::copy_options::overwrite_existing, e);
    if (e) fs::remove(to, ignored);
    return e;
}
// Its new content, whole, takes the file's place. keep: `work` stays. "": it did, else why not (`work` is still there then)
std::string Place(const Entry& entry, bool keep, int wait)
{
    fs::path whole = entry.work;
    if (keep)
    {
        whole = Root() / "part";
        if (const std::error_code e = Copy(entry.work, whole)) return e.message();
    }
    std::string why;
    if (SaveFile_TakePlace(whole, entry.file, &why, wait)) why.clear();
    else if (why.empty()) why = "unknown";
    std::error_code ignored;
    if (keep) fs::remove(whole, ignored);
    return why;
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
    if (!fs::is_directory(entry.hidden, e)) SaveFile_Forget(entry.hidden);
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

#ifdef CAFE_CHECKS
// (tests: no save can take another's place while that file is there; it can still be kept beside it)
bool Held(const fs::path&, const fs::path& to)
{
    const char* file = std::getenv("RECOMP_TEST_HELD");
    return file && !SaveFile_IsHelper(to) && IsThere(file);
}
#endif
bool FinishIn(const fs::path& file, bool stillOpen, int wait);
}

Clock::time_point Now()
{
    std::lock_guard lock(s_clock);
    return (s_heldSince != Clock::time_point{} ? s_heldSince : Clock::now()) - s_paused;
}

std::string Begin(const std::vector<fs::path>& folders)
{
    s_folders.clear();
    for (const fs::path& folder : folders)
        if (!folder.empty()) s_folders.push_back(folder.has_filename() ? folder : folder.parent_path());
    s_files.clear();
    s_lastChange = 0;
    s_stopping = false;
    {
        std::lock_guard lock(s_clock);
        s_heldSince = {};
        s_paused = {};
    }
    s_trouble.clear();
    s_troubleTold = false;
#ifdef CAFE_CHECKS
    if (std::getenv("RECOMP_TEST_HELD")) g_saveFileFailRename = Held;
#endif
    if (!s_folders.empty()) RemoveAll(Root());
    // new saves that couldn't take the old ones' places at the end of an earlier run
    std::string tell;
    for (const fs::path& top : s_folders)
    {
        std::vector<fs::path> all{ top };
        std::error_code e;
        for (fs::recursive_directory_iterator it(top, fs::directory_options::skip_permission_denied, e), end; !e && it != end; it.increment(e))
            if (it->is_directory(e)) all.push_back(it->path());
        for (const fs::path& folder : all)
            for (const SaveFileFound& found : SaveFile_RecoverFolder(folder, {}, kWait))
            {
                const std::string name = NameOf(found.save);
                if (found.state == SaveFileFound::Restored) LOG_INFO("{}: the new save of the last run has taken its place now", name);
                else if (found.state == SaveFileFound::Waiting) tell += name + ": another program still has the save open, so the game starts with the one before. Close that program and start the game again. ";
                else tell += name + ": it was replaced since, so the one that was kept is not used. It is there still: " + NameOf(found.file) + ". ";
            }
    }
    return tell;
}
bool IsOurs(const fs::path& file) { return SaveFile_IsHelper(file); }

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
bool Finish(const fs::path& file, bool stillOpen) { return FinishIn(file, stillOpen, s_stopping ? 0 : kWait); }
namespace
{
bool FinishIn(const fs::path& file, bool stillOpen, int wait)
{
    Entry* entry = Find(file);
    if (!entry || entry->work.empty()) return true;
    entry->placed = Now();
    if (const std::string why = Place(*entry, stillOpen, wait); !why.empty())
    {
        LOG_WARN("A new save can't take the old one's place yet: {}", why);
        if (entry->failing == Clock::time_point{}) entry->failing = Now();
        else if (!s_troubleTold && Now() - entry->failing >= kTrouble)
        {
            s_troubleTold = true;
            s_trouble = NameOf(entry->file) + ": " + why + ". It is tried again as long as the game runs.";
        }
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
    entry->failing = {};
    entry->placedOpen = true;
    if (!stillOpen) s_files.erase(file);
    return true;
}
}
std::string Trouble() { return std::exchange(s_trouble, {}); }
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
    const SaveWriting writing;   // (the file's new contents, then its new name)
    std::error_code e;
    if (!fs::is_directory(to.parent_path(), e) || IsGone(to.parent_path())) return std::make_error_code(std::errc::no_such_file_or_directory);
    // (a folder never takes a file's place, nor a file a folder's: Windows would delete the file)
    const bool folder = fs::is_directory(from, e);
    if (IsBeingMade(to) && folder) return std::make_error_code(std::errc::file_exists);
    if (IsThere(to) && Fold(from) != Fold(to) && folder != fs::is_directory(to, e))
    {
        if (!IsGone(to)) return std::make_error_code(std::errc::file_exists);
        DeleteHiddenWithin(to);                  // (the game removed that one before)
        if (IsThere(to)) return std::make_error_code(std::errc::permission_denied);
    }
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
    if (std::string why; !SaveFile_Rename(from, to, &why, kWait))
    {
        LOG_WARN("A save can't be renamed: {}", why);
        return std::make_error_code(std::errc::permission_denied);
    }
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
    if (s_files.empty() || s_stopping) return;       // (End does the rest, all together)
    std::vector<fs::path> again;
    for (const auto& [key, entry] : s_files)
        if (entry.whole && Now() - entry.placed >= std::chrono::seconds(1)) again.push_back(entry.file);
    int wait = kWait;
    for (const fs::path& file : again)
        if (!FinishIn(file, false, wait)) wait = 0;      // (many held at once don't hold up the game's files for long)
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

Ended End(bool cutOff, std::string& why)
{
    if (s_folders.empty()) return Ended::Whole;
    const SaveWriting writing;   // (all files of a save, not only each: platform/save_gate.h)
    if (cutOff) Settle();
    std::error_code e;
    Ended how = Ended::Whole;
    std::vector<fs::path> written;
    for (const auto& [key, entry] : s_files)
        if (!entry.work.empty() && (entry.whole || !cutOff)) written.push_back(entry.file);
        else if (!entry.work.empty()) how = std::max(how, entry.placedOpen ? Ended::EarlierKept : IsThere(entry.file) || !entry.hidden.empty() ? Ended::OldOnesKept : Ended::NewOnesGone);
        else if (cutOff) how = std::max(how, Ended::OldOnesKept);
    const auto until = Clock::now() + std::chrono::milliseconds(kWaitAtEnd);
    const auto left = [&] { return (int)std::max<long long>(0, std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now()).count()); };
    for (const fs::path& file : written)
    {
        FinishIn(file, false, left());
        const Entry* entry = Find(file);
        if (!entry) continue;
        // (whole, but the old one can't be replaced: kept beside it for the next start)
        SaveFileOptions options;
        options.keep = true;
        options.wait_ms = left();
        if (std::string one; !SaveFile_Commit(entry->work, file, &one, options))      // (it says whether the new one is kept)
        {
            why += NameOf(file) + ": " + one + ". ";
            how = Ended::NotSaved;
        }
    }
    if (!cutOff)
        for (const fs::path& folder : s_folders) DeleteHiddenWithin(folder);
    s_files.clear();
    RemoveAll(Root());
    return how;
}

std::FILE* OpenFile(const fs::path& path, const char* mode) { return SaveFile_Open(path, mode); }
uint64_t LargestFile()
{
#ifdef CAFE_CHECKS
    if (const char* full = std::getenv("RECOMP_TEST_DISK_FULL")) return std::strtoull(full, nullptr, 0);
#endif
    return UINT64_MAX;
}

void Changed() { s_lastChange = Now().time_since_epoch().count(); }
Clock::time_point LastChange() { return Clock::time_point(Clock::duration(s_lastChange.load())); }

void Stopping() { s_stopping = true; }
bool IsStopping() { return s_stopping; }
void Paused(bool held)
{
    std::lock_guard lock(s_clock);
    const bool already = s_heldSince != Clock::time_point{};
    if (held == already) return;
    if (held) s_heldSince = Clock::now();
    else
    {
        s_paused += Clock::now() - s_heldSince;
        s_heldSince = {};
    }
}
}
