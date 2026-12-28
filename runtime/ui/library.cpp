// SPDX-License-Identifier: GPL-3.0-or-later
// The hub's game folders, scanned in the background (library.h).
#include "library.h"
#include "../install/install.h"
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
#include <sstream>
#include <thread>

namespace fs = std::filesystem;

namespace
{
std::mutex s_mutex;
std::thread s_thread;
std::atomic<bool> s_running{ false }, s_stop{ false };
std::vector<LibraryImage> s_result;   // the last finished scan (s_mutex)
bool s_changed = false;               // ... not handed out by Library_Poll yet

fs::path ListFile() { return Platform_UserDir() / "library.txt"; }
fs::path CacheFile() { return Platform_UserDir() / "library_cache.txt"; }
// The file being read right now for its game ID: written before a file is opened and removed
// after. Still there at the next start means reading that file took the whole program down
// (a crash the program can't catch, such as a library aborting on a damaged image), and a
// scan at every start would then crash at every start: the file is skipped from then on.
fs::path ProbeFile() { return Platform_UserDir() / "library_reading.txt"; }
// the cache's mark for such a file (its "game ID" column)
constexpr const char* kCrashed = "!crashed";
std::vector<fs::path> s_crashed;   // files skipped for that, for the hub to tell the player (s_mutex)

std::vector<fs::path> s_unknown;   // files that aren't a game we know (s_mutex)
std::vector<fs::path> s_locked;    // files that couldn't be opened (s_mutex)

// paths are kept as UTF-8 in the text files
std::string ToUtf8(const fs::path& p) { return PathToUtf8(p); }
// (the folder list may have been edited by hand and saved in another encoding)
fs::path FromUtf8(const std::string& s) { return PathFromForeign(s); }
// A file's name in the cache: the path with the system's own separators, so that a folder written
// "C:/Games" in the list and "C:\Games" later (Windows takes both) gives the same name. Otherwise a file
// marked as crashing would be opened again.
std::string CacheKey(fs::path p) { return ToUtf8(p.make_preferred()); }

// The files the installer takes (install.cpp kInstallImageFilter): disc images, and an Xbox
// game's executable in its folder
// (UTF-8, not path::string(): on Windows that converts to the system's code page and throws
// for a name it can't hold, such as Japanese or an emoji on an English system, which ended
// the whole program from the scan's thread)
bool IsGameFile(const fs::path& p)
{
    std::string ext = ToUtf8(p.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    static const char* const kExts[] = { ".iso", ".rvz", ".wia", ".wbfs", ".ciso", ".gcz", ".nfs", ".xiso", ".gcm" };
    for (const char* e : kExts)
        if (ext == e) return true;
    if (Rom_IsFile(p) || LockedGame_Is(p)) return true;   // (a small console's game, readable or encrypted)
    std::string name = ToUtf8(p.filename());
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    if (name == "default.xex" || name == "default.xbe") return true;
    // a commercial PlayStation 3 game's program or package: listed, so that the player reads why it can't be played (Rom_Instead)
    return (name == "eboot.bin" || ext == ".pkg") && !Rom_Instead(p).empty();
}

// What a file was found to be, by path, with the size and time it had then
struct CacheEntry { uint64_t size; int64_t time; std::string id, title; };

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
        if (col.size() < 4 || col[3].empty()) continue;
        cache[CacheKey(FromUtf8(col[0]))] = { std::strtoull(col[1].c_str(), nullptr, 10), std::strtoll(col[2].c_str(), nullptr, 10), col[3],
                          col.size() > 4 ? col[4] : "" };
    }
    return cache;
}

void SaveCache(const std::map<std::string, CacheEntry>& cache)
{
    std::ostringstream text;
    for (auto& [path, e] : cache) text << path << '\t' << e.size << '\t' << e.time << '\t' << e.id << '\t' << e.title << '\n';
    // (whole or not at all: a line cut in the middle would give its game half an ID at the next start. When
    // it can't be written, the files are only opened again)
    const std::string s = std::move(text).str();
    std::string error;
    if (!SaveFile_Replace(CacheFile(), s.data(), s.size(), &error, { .wait_ms = 100 })) LOG_DEBUG("library: what the scan learnt is not kept: {}", error);
}

// A file the last run crashed on while reading it (ProbeFile): marked in the cache so it is
// never opened again while it stays the same file, logged, and a crash report made, which
// the hub offers to send like any other (the crash itself left none)
void RecordCrashedProbe(std::map<std::string, CacheEntry>& cache)
{
    std::error_code ec;
    std::string key;
    {
        std::ifstream f(ProbeFile(), std::ios::binary);
        if (!f) return;
        std::getline(f, key);
    }
    fs::remove(ProbeFile(), ec);
    if (key.empty()) return;
    fs::path file = FromUtf8(key);
    key = CacheKey(file);
    uint64_t size = fs::file_size(file, ec);
    if (ec) size = 0;
    int64_t time = (int64_t)fs::last_write_time(file, ec).time_since_epoch().count();
    cache[key] = { size, time, kCrashed, "" };
    SaveCache(cache);
    LOG_WARN("library: {} crashed the program while it was being read; it is skipped from now on", key);
    // (the file's name only: the folders it is in can name the player)
    CrashReport_Write("crash", "reading a disc image in the game folders crashed the program (" +
                                   ToUtf8(file.filename()) + ", " + std::to_string(size) + " bytes)");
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
    void Set(const std::string& key)
    {
        if (!f_.is_open()) f_.open(ProbeFile(), std::ios::binary | std::ios::trunc);
        f_.seekp(0);
        f_ << key << '\n' << std::flush;   // (only the first line counts: what is left of a longer name stays behind it)
    }
private:
    std::ofstream f_;
};

void Scan(std::vector<fs::path> folders, bool subfolders)
{
    std::map<std::string, CacheEntry> cache = LoadCache(), seen;
    RecordCrashedProbe(cache);
    std::vector<LibraryImage> found;
    std::vector<fs::path> crashed, unknown, locked;
    auto saved = std::chrono::steady_clock::now();
    std::error_code ec;
    Probe probe;
    auto visit = [&](const fs::directory_entry& de) {
        if (!de.is_regular_file(ec)) return;
        // Asking whether it is a game already reads it: a file that crashed the program isn't asked, and the others are noted first
        std::string key = CacheKey(de.path());
        auto it = cache.find(key);
        if (it != cache.end() && it->second.id == kCrashed && it->second.size == de.file_size(ec) &&
            it->second.time == (int64_t)de.last_write_time(ec).time_since_epoch().count())
        {
            seen[key] = it->second;
            crashed.push_back(de.path());
            return;
        }
        probe.Set(key);
        if (!IsGameFile(de.path()))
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
        const bool again = it != cache.end() && (it->second.id.empty() || ending == ".cue" || ending == ".gdi");
        if (it != cache.end() && !again && it->second.size == size && it->second.time == time)
            e = it->second;
        else
        {
            // not seen before (or changed): open it for its game ID and header name
            e = { size, time, Install_GameId(de.path(), nullptr, &s_stop), "" };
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
