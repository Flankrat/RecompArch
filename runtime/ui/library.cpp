// SPDX-License-Identifier: GPL-3.0-or-later
// The hub's game folders, scanned in the background (library.h).
#include "library.h"
#include "../install/install.h"
#include "../install/folder_games.h"
#include "../install/locked_games.h"
#include "../install/rom_games.h"
#include "game_art.h"
#include "../crash_report.h"
#include "../log.h"
#include "../platform/platform.h"
#include "../platform/save_file.h"
#include "../platform/utf8_path.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;

// this process, and whether another one still runs (platform/<os>/host_info.cpp)
uint32_t Platform_ProcessId();
bool Platform_ProcessAlive(uint32_t pid);

namespace
{
std::mutex s_mutex;
std::thread s_thread;
std::atomic<bool> s_running{ false }, s_stop{ false };
std::vector<LibraryImage> s_result;   // the last finished scan (s_mutex)
bool s_changed = false;               // ... not handed out by Library_Poll yet

fs::path ListFile() { return Platform_UserDir() / "library.txt"; }
fs::path CacheFile() { return Platform_UserDir() / "library_cache.txt"; }
// The file being looked at right now: its name is written here before it is opened and taken out after, by each
// running hub in a note of its own (the process ID in the name). A note whose hub is gone says that the hub ended in the
// middle of that file: perhaps because of it (a crash the program can't catch, such as a library aborting on a damaged
// image), perhaps not (closed from the task manager, a power cut). A scan at every start would crash at every start, but
// one such end is no proof: the file is skipped from the second time in a row on (NoteEndedScans).
const std::string kProbe = "library_reading.";
fs::path ProbeFile() { return Platform_UserDir() / (kProbe + std::to_string(Platform_ProcessId()) + ".txt"); }
// the cache's mark for a file that is skipped (its "game ID" column)
constexpr const char* kCrashed = "!crashed";
// ... and for one in which the hub ended once (its "title" column, with no ID: older versions leave out such a line)
constexpr const char* kEndedOnce = "!once";
std::vector<fs::path> s_crashed;   // files skipped for that, for the hub to tell the player (s_mutex)

std::vector<fs::path> s_unknown;   // files that aren't a game we know (s_mutex)
std::vector<fs::path> s_locked;    // files that couldn't be opened (s_mutex)

// paths are kept as UTF-8 in the text files
std::string ToUtf8(const fs::path& p) { return PathToUtf8(p); }
// (the folder list may have been edited by hand and saved in another encoding)
fs::path FromUtf8(const std::string& s) { return PathFromForeign(s); }
// What the cache knows a file by: the same for every way to write its folder in the list, else each image would be opened once more,
// also one marked as crashing. "C:/Games", "C:\Games", "C:\\Games", "\\?\C:\Games" and "c:\GAMES" are one folder on Windows; elsewhere
// only doubled separators don't count (Games and GAMES are two folders there). ".." stays: behind a link it leads somewhere else.
// Only for looking up: on Windows it is in capitals, so the entry has the path itself.
std::string CacheKey(fs::path p)
{
    fs::path::string_type all = p.make_preferred().native(), key;
#ifdef _WIN32
    if (all.rfind(L"\\\\?\\UNC\\", 0) == 0) all.replace(0, 7, L"\\");   // (\\?\UNC\server\share is \\server\share)
    else if (all.rfind(L"\\\\?\\", 0) == 0) all.erase(0, 4);
#endif
    constexpr auto separator = fs::path::preferred_separator;
    for (size_t i = 0; i < all.size(); i++)
    {
#ifdef _WIN32
        const bool begins = i == 1;   // (\\server: the two at the start belong there)
#else
        const bool begins = false;
#endif
        if (all[i] != separator || key.empty() || key.back() != separator || begins) key += all[i];
    }
#ifdef _WIN32
    // (in capitals, as Windows compares names; the same length)
    std::wstring capitals(key.size(), L'\0');
    if (!key.empty() && LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, key.data(), (int)key.size(), capitals.data(), (int)capitals.size(),
                                      nullptr, nullptr, 0) == (int)key.size())
        key = capitals;
#endif
    return ToUtf8(fs::path(key));
}

// What a file was found to be, by CacheKey, with the size and time it had then, and its path
struct CacheEntry { uint64_t size; int64_t time; std::string id, title, path; };

std::map<std::string, CacheEntry> LoadCache()
{
    std::map<std::string, CacheEntry> cache;
    std::ifstream f(CacheFile(), std::ios::binary);
    std::string line;
    // one line per file: path \t size \t time \t id \t title
    while (std::getline(f, line))
    {
        std::vector<std::string> col;
        std::stringstream ss(line);
        for (std::string c; std::getline(ss, c, '\t');) col.push_back(c);
        // (no ID: the file couldn't be read then, which says nothing about now. Older versions wrote such
        // lines, and a Wii game looked at before its key file was there stayed "Not recognized")
        if (col.size() < 4 || (col[3].empty() && (col.size() < 5 || col[4] != kEndedOnce))) continue;
        CacheEntry& e = cache[CacheKey(FromUtf8(col[0]))];
        if (e.id == kCrashed) continue;   // (older versions wrote a file once for each way to write its folder: the mark counts)
        e = { std::strtoull(col[1].c_str(), nullptr, 10), std::strtoll(col[2].c_str(), nullptr, 10), col[3], col.size() > 4 ? col[4] : "", col[0] };
    }
    return cache;
}

void SaveCache(const std::map<std::string, CacheEntry>& cache)
{
    std::ostringstream text;
    for (auto& [key, e] : cache) text << e.path << '\t' << e.size << '\t' << e.time << '\t' << e.id << '\t' << e.title << '\n';
    // (whole or not at all: a line cut in the middle would give its game half an ID at the next start. When
    // it can't be written, the files are only opened again)
    const std::string s = std::move(text).str();
    std::string error;
    if (!SaveFile_Replace(CacheFile(), s.data(), s.size(), &error, { .wait_ms = 100 })) LOG_DEBUG("library: what the scan learnt is not kept: {}", error);
}

// The notes of hubs that ended in the middle of a file (ProbeFile). The first time the file is only marked in the cache and
// looked at again. If the hub ends in it once more, with nothing in between that read it to its end, it is marked so that it
// is never opened again while it stays the same file, that is logged, and a crash report is made, which the hub offers to
// send like any other (the crash itself left none).
void NoteEndedScans(std::map<std::string, CacheEntry>& cache)
{
    std::error_code ec;
    std::map<std::string, std::string> files;   // paths by key (two hubs that a power cut ended in the same file are one end, not two)
    std::vector<fs::path> notes;
    for (fs::directory_iterator it(Platform_UserDir(), ec), end; !ec && it != end; it.increment(ec))
    {
        const std::string name = ToUtf8(it->path().filename());
        if (name.rfind(kProbe, 0) != 0) continue;
        // (the older versions' library_reading.txt has no number. This process' own number: an earlier one had it too)
        const uint32_t pid = (uint32_t)std::strtoul(name.c_str() + kProbe.size(), nullptr, 10);
        if (pid && pid != Platform_ProcessId() && Platform_ProcessAlive(pid)) continue;   // another hub, still running
        notes.push_back(it->path());
    }
    for (const fs::path& note : notes)
    {
        std::string path;
        {
            std::ifstream f(note, std::ios::binary);
            std::getline(f, path);
        }
        fs::remove(note, ec);
        if (!path.empty()) files[CacheKey(FromUtf8(path))] = path;
    }
    bool changed = false;
    for (const auto& [key, path] : files)
    {
        const fs::path file = FromUtf8(path);
        if (!fs::is_regular_file(file, ec)) continue;   // (gone, or a note that a power cut left in pieces)
        const uint64_t size = fs::file_size(file, ec);
        if (ec) continue;
        const int64_t time = (int64_t)fs::last_write_time(file, ec).time_since_epoch().count();
        if (ec) continue;
        const auto it = cache.find(key);
        const bool same = it != cache.end() && it->second.size == size && it->second.time == time;
        if (same && it->second.id == kCrashed) continue;
        changed = true;
        if (!same || it->second.title != kEndedOnce || !it->second.id.empty())
        {
            cache[key] = { size, time, "", kEndedOnce, path };
            LOG_INFO("library: the program ended while {} was being read; it is looked at once more", path);
            continue;
        }
        cache[key] = { size, time, kCrashed, "", path };
        LOG_WARN("library: the program ended twice while {} was being read; it is skipped from now on", path);
        // (the file's name only: the folders it is in can name the player)
        CrashReport_Write("crash", "reading a disc image in the game folders ended the program twice (" +
                                       ToUtf8(file.filename()) + ", " + std::to_string(size) + " bytes)");
    }
    if (changed) SaveCache(cache);
}

// The file that is being looked at, by name in ProbeFile while that runs (see there). One open file for the whole search: a folder
// can hold very many. Emptied after each, gone at the end.
class Probe
{
public:
    ~Probe()
    {
        if (!f_.is_open()) return;
        f_.close();
        std::error_code ec;
        fs::remove(ProbeFile(), ec);
    }
    void Set(const std::string& path)
    {
        if (!f_.is_open()) f_.open(ProbeFile(), std::ios::binary | std::ios::trunc);
        f_.seekp(0);
        f_ << path << '\n' << std::flush;   // (only the first line counts: what is left of a longer name stays behind it)
    }
private:
    std::ofstream f_;
};

void Scan(std::vector<fs::path> folders, bool subfolders)
{
    std::map<std::string, CacheEntry> cache = LoadCache(), seen;
    NoteEndedScans(cache);
    std::vector<LibraryImage> found;
    std::vector<fs::path> crashed, unknown, locked;
    auto saved = std::chrono::steady_clock::now();
    std::error_code ec;
    Probe probe;
    std::string endedOnce;   // the file being looked at, when the program has ended in it before (its name in the cache)
    auto visit = [&](const fs::directory_entry& de) {
        if (!de.is_regular_file(ec)) return;
        // Asking whether it is a game already reads it: a file that is skipped isn't asked, and the others are noted first
        const std::string key = CacheKey(de.path()), path = ToUtf8(de.path());
        auto it = cache.find(key);
        if (it != cache.end() && it->second.id == kCrashed && it->second.size == de.file_size(ec) &&
            it->second.time == (int64_t)de.last_write_time(ec).time_since_epoch().count())
        {
            seen[key] = it->second;
            crashed.push_back(de.path());
            return;
        }
        if (it != cache.end() && it->second.id.empty()) endedOnce = key;
        probe.Set(path);
        if (!FolderGame_IsGameFile(de.path()))
        {
            // (a game of a console RecompArch can't play yet: nothing here opens it, but the list of found games names it)
            if (!Rom_Unsupported(de.path()).console.empty()) unknown.push_back(de.path());
            return;
        }
        uint64_t size = de.file_size(ec);
        int64_t time = (int64_t)de.last_write_time(ec).time_since_epoch().count();
        CacheEntry e;
        std::string needsKey;
        // Two answers of an earlier search don't count. "Not a game":
        // this version may play more consoles than that one did. And a disc's list of tracks (.cue, .gdi): what it says depends
        // on the files beside it, which its own size and time don't show
        std::string ending = ToUtf8(de.path().extension());
        std::transform(ending.begin(), ending.end(), ending.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        // The ID of a game that is a folder counts all its files, too: with one more it is another game, as the installer says
        const bool again = it != cache.end() && (it->second.id.empty() || ending == ".cue" || ending == ".gdi" ||
                                                 (Rom_IsId(it->second.id) && !FolderGame_Root(de.path()).empty()));
        if (it != cache.end() && !again && it->second.size == size && it->second.time == time)
            e = it->second;
        else
        {
            // not seen before (or changed): open it for its game ID and header name
            e = { size, time, Install_GameId(de.path(), nullptr, &s_stop), "", path };
            if (s_stop) return;   // (stopped, perhaps in the middle of this file: nothing is learnt about it)
            if (!e.id.empty()) e.title = Install_GameTitle(de.path());
            else needsKey = Install_NeedsKey(de.path(), e.id, e.title);
            // (an encrypted game of a console whose files can be named without the key: locked_games.h)
            if (std::string id, title; needsKey.empty() && LockedGame_Is(de.path())) needsKey = Install_NeedsKey(de.path(), id, title);
            // (tabs and line breaks can't go in the cache's lines)
            std::replace_if(e.title.begin(), e.title.end(), [](char c) { return c == '\t' || c == '\n' || c == '\r'; }, ' ');
            if (!e.id.empty() && needsKey.empty()) GameArt_FromImage(e.id, de.path());   // its banner for the list (GameCube; once)
            // what was learnt so far is kept: a crash on a later file loses a second of it at most (each
            // writing waits for the drive, too long for every one of a thousand new games). Of a file that
            // couldn't be read nothing was learnt: it is looked at again at the next scan, and the
            // cache isn't written for it (a folder can hold thousands)
            if (!e.id.empty() && needsKey.empty())
            {
                cache[key] = e;
                if (const auto now = std::chrono::steady_clock::now(); now - saved >= std::chrono::seconds(1))
                {
                    SaveCache(cache);
                    saved = std::chrono::steady_clock::now();
                }
            }
        }
        if (!needsKey.empty())
        {
            found.push_back({ de.path(), e.id, e.title, needsKey });
            return;
        }
        if (!e.id.empty()) seen[key] = e;
        if (e.id.empty())
        {
            if (std::ifstream(de.path(), std::ios::binary))
            {
                unknown.push_back(de.path());
                return;
            }
            locked.push_back(de.path());
            return;
        }
        found.push_back({ de.path(), e.id, e.title });
    };
    // one file that can't be read (a name the system can't convert, a damaged image) is
    // skipped and logged, never the end of the scan
    auto visitSafely = [&](const fs::directory_entry& de) {
        try
        {
            visit(de);
        }
        catch (const std::exception& x)
        {
            LOG_WARN("library: skipped a file that couldn't be read ({})", x.what());
        }
        // (read to its end this time: that the program once ended in it says nothing any more)
        if (!endedOnce.empty() && !s_stop)
        {
            if (auto it = cache.find(endedOnce); it != cache.end() && it->second.id.empty()) cache.erase(it);
            SaveCache(cache);
        }
        endedOnce.clear();
        probe.Set("");
    };
    for (const fs::path& dir : folders)
    {
        if (s_stop) return;
        if (subfolders)
        {
            for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; it != end;
                 it.increment(ec))
            {
                if (s_stop) return;
                // (what an install that was cut off has left isn't a game, though half of one lies in it)
                if (std::error_code no; it->is_directory(no) && FolderGame_IsLeftover(it->path())) it.disable_recursion_pending();
                visitSafely(*it);
            }
        }
        else
            for (const fs::directory_entry& de : fs::directory_iterator(dir, ec))
            {
                if (s_stop) return;
                visitSafely(de);
            }
    }
    // a game that is a folder of files is one game, whatever else lies in there: a second program, a copy of another version, files that look
    // like another console's
    try
    {
        FolderGames games;
        for (const LibraryImage& f : found) games.Add(f.path);
        std::erase_if(found, [&](const LibraryImage& f) { return games.Holds(f.path); });
        // (a track called .iso is asked about like any image: beside the list that names it, it isn't an unknown game)
        std::vector<fs::path> lists = unknown;
        for (const LibraryImage& f : found) lists.push_back(f.path);
        const std::set<fs::path> tracks = FolderGame_Tracks(lists, unknown, &s_stop);
        for (std::vector<fs::path>* list : { &unknown, &locked }) std::erase_if(*list, [&](const fs::path& f) { return games.Holds(f) || tracks.count(f); });
    }
    catch (const std::exception& x) { LOG_WARN("library: folder games couldn't be told apart ({})", x.what()); }
    SaveCache(seen);
    LOG_INFO("library: {} game files in {} folders", found.size(), folders.size());
    std::lock_guard lk(s_mutex);
    s_result = std::move(found);
    s_crashed = std::move(crashed);
    s_unknown = std::move(unknown);
    s_locked = std::move(locked);
    s_changed = true;
}
}   // namespace

std::vector<fs::path> Library_Folders()
{
    // one folder per line (UTF-8), besides the "subfolders=" setting line
    std::vector<fs::path> folders;
    std::ifstream f(ListFile(), std::ios::binary);
    std::string line;
    while (std::getline(f, line))
    {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line.rfind("subfolders=", 0) == 0) continue;
        folders.push_back(FromUtf8(line));
    }
    return folders;
}

bool Library_Subfolders()
{
    std::ifstream f(ListFile(), std::ios::binary);
    std::string line;
    while (std::getline(f, line))
        if (line.rfind("subfolders=", 0) == 0) return line.find("true") != std::string::npos;
    return true;   // default: search the folders' subfolders too
}

void Library_SetFolders(const std::vector<fs::path>& folders, bool subfolders)
{
    std::string s = std::string("subfolders=") + (subfolders ? "true" : "false") + '\n';
    for (const fs::path& p : folders) s += ToUtf8(p) + '\n';
    // Whole or not at all: if the program dies or the disk is full, the old list stays. Windows refuses while
    // another program has the file open, which is over in a moment: it is tried again for 0.1 s
    // (not for the second a save gets: the window stands still meanwhile)
    std::string error;
    if (!SaveFile_Replace(ListFile(), s.data(), s.size(), &error, { .wait_ms = 100 }))
        LOG_WARN("library: the list of game folders is not saved: {}", error);
}

void Library_StartScan()
{
    Library_Stop();
    std::vector<fs::path> folders = Library_Folders();
    bool subfolders = Library_Subfolders();
    s_stop = false;
    s_running = true;
    s_thread = std::thread([folders, subfolders] {
        Scan(folders, subfolders);
        s_running = false;
    });
}

bool Library_Scanning() { return s_running; }

std::vector<fs::path> Library_Crashed()
{
    std::lock_guard lk(s_mutex);
    return s_crashed;
}

std::vector<fs::path> Library_Unknown()
{
    std::lock_guard lk(s_mutex);
    return s_unknown;
}

std::vector<fs::path> Library_Locked()
{
    std::lock_guard lk(s_mutex);
    return s_locked;
}

bool Library_Poll(std::vector<LibraryImage>& out)
{
    std::lock_guard lk(s_mutex);
    if (!s_changed) return false;
    s_changed = false;
    out = s_result;
    return true;
}

void Library_Stop()
{
    s_stop = true;
    if (s_thread.joinable()) s_thread.join();
    s_running = false;
}
