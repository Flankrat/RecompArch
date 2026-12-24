// SPDX-License-Identifier: GPL-3.0-or-later
// Saves of the Xbox and the Xbox 360, never left half written (save_guard.h).
#include "save_guard.h"
#include "log.h"
#include "platform/save_file.h"
#include "save_backup.h"
#include "tas/tas.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <restartmanager.h>
#pragma comment(lib, "rstrtmgr")
#endif

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

namespace
{
constexpr int kLookMs = 100;
constexpr int kRestMs = 1000;          // a save is whole after this long without a change, while the game runs
constexpr int kStopRestMs = 500;       // the same once the player has asked to stop
constexpr int kStopMs = 1700;          // the game runs on for this long after Stop (the last look and copy fit into the 2 s too)
constexpr int kGoneMs = 3000;          // a save that is gone may be written again for this long
constexpr int kHeldMs = 100;           // another program lets nobody read or replace a save: tried again for this long
constexpr int kAlwaysMs = 10000;       // changed all the time for this long: the game works in these files
constexpr uintmax_t kLargest = 256u << 20;   // more than this isn't copied over and over

struct Tree
{
    std::map<fs::path, fs::path> files;   // its path in a copy -> the file
    std::set<fs::path> folders;
};
using Look = std::map<fs::path, std::pair<uintmax_t, fs::file_time_type>>;   // sizes and times

std::string Utf8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}
fs::path FromUtf8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

bool Read(const std::vector<SavePart>& parts, Tree& t, uintmax_t& bytes)
{
    std::string error;
    return SaveBackup_Read(parts, t.files, t.folders, bytes, error);
}

std::vector<SavePart> Parts(const SaveGuardGame& g)
{
    if (g.family == "xbox") return SaveBackup_XboxParts(g.saves, g.install);
    if (g.family == "x360") return SaveBackup_X360Parts(g.saves, g.old);
    return { { g.saves, {} } };
}

bool LookAt(const SaveGuardGame& g, Look& out, Tree* tree = nullptr)
{
    Tree t;
    uintmax_t bytes = 0;
    if (!Read(Parts(g), t, bytes)) return false;
    out.clear();
    for (const auto& [as, from] : t.files)
    {
        std::error_code e1, e2;
        out[as] = { fs::file_size(from, e1), fs::last_write_time(from, e2) };
        if (e1 || e2) return false;   // (gone in between: look again)
    }
    if (tree) *tree = std::move(t);
    return true;
}

std::string ReadText(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return { std::istreambuf_iterator<char>(f), {} };
}

bool WriteText(const fs::path& p, const std::string& text)
{
    return SaveFile_Replace(p, text.data(), text.size());
}

// A new file with these bytes, on the disk itself
bool WriteNew(const fs::path& p, const std::vector<uint8_t>& bytes)
{
    std::FILE* f = SaveFile_Open(p, "wb");
    if (!f) return false;
    const bool ok = (bytes.empty() || std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size()) && SaveFile_Flush(f);
    return std::fclose(f) == 0 && ok;
}

// (SaveFile_Read alone waits a second for a file that is held)
bool ReadSoon(const fs::path& p, std::vector<uint8_t>& bytes)
{
    for (int waited = 0;; waited += 20)
    {
        if (std::FILE* f = SaveFile_Open(p, "rb"))
        {
            std::fclose(f);
            return SaveFile_Read(p, bytes);
        }
        if (waited >= kHeldMs) return false;
        std::this_thread::sleep_for(milliseconds(20));
    }
}

// Copies the tree into `to` (emptied first), flushed and read back. (The game's files are only held for the reading, and
// so that the game can still write, rename and remove them: SaveFile_Open.) blocked: a file couldn't be read, because the
// game holds it for itself alone
bool Copy(const Tree& t, const fs::path& to, bool& blocked)
{
    std::error_code ec;
    fs::remove_all(to, ec);
    fs::create_directories(to, ec);
    for (const fs::path& f : t.folders)
        if (!ec) fs::create_directories(to / f, ec);
    if (ec) return false;
    std::vector<uint8_t> bytes, back;
    for (const auto& [as, from] : t.files)
    {
        if (!ReadSoon(from, bytes))
        {
            blocked = true;
            return false;
        }
        if (g_saveGuardFailCopy && g_saveGuardFailCopy()) return false;
        fs::create_directories((to / as).parent_path(), ec);
        if (!WriteNew(to / as, bytes) || !SaveFile_Read(to / as, back) || back != bytes) return false;
    }
    return true;
}

bool Same(const Tree& a, const Tree& b)
{
    if (a.files.size() != b.files.size() || a.folders != b.folders) return false;
    std::vector<uint8_t> x, y;
    for (const auto& [as, from] : a.files)
    {
        const auto it = b.files.find(as);
        if (it == b.files.end() || !ReadSoon(from, x) || !ReadSoon(it->second, y) || x != y) return false;
    }
    return true;
}

// ---- the session ----

struct Guard
{
    fs::path dir;               // <game folder>/save_backups/guard
    SaveGuardGame game;
    std::thread watcher;
    std::atomic<bool> end{ false };
    // the watcher's, and Stop's once it has ended
    Look last;
    bool inWork = false, warned = false;
    bool noCopy = false;        // Stop: at rest, but not in a copy
    std::set<fs::path> anew;    // begun anew in this save (seen shorter than before, or back again)
    int rested = 0;             // ms of the game running since the last change
    int ran = 0;                // the same since this save began
    Clock::time_point looked;   // when the last look was
};
Guard* s_guard = nullptr;
std::mutex s_lock;

bool Skipped()   // (as save_backup.cpp: a TAS run has saves of its own)
{
    const char* test = std::getenv("RECOMP_TEST_SAVE_BACKUP");
    return Tas_Active() && !(test && *test == '1');
}

bool WriteSession(const fs::path& dir, const SaveGuardGame& g, const char* state)
{
    return WriteText(dir / "session", std::string(state) + "\n" + g.family + "\n" + Utf8(g.saves) + "\n" + Utf8(g.install) + "\n" +
                                          Utf8(g.old) + "\n");
}

void EndSession(const fs::path& dir)
{
    std::error_code ec;
    fs::remove(dir / "session", ec);
    if (ec) LOG_WARN("saves: could not end the session in {}: {}", Utf8(dir), ec.message());
}

enum class Copied { Yes, Changed, Blocked, Failed };

// The saves as they are into the copy that isn't in use, which then is the one in use. Changed: they changed meanwhile
Copied TakeCopy(Guard& g)
{
    if (g_saveGuardBeforeCopy) g_saveGuardBeforeCopy();
    Look before, after;
    Tree t;
    if (!LookAt(g.game, before, &t)) return Copied::Changed;
    // (what was found whole, not a save that has begun since: that one may stand still right now)
    if (before != g.last && g.ran < kAlwaysMs) return Copied::Changed;
    const std::string use = ReadText(g.dir / "current").substr(0, 1) == "a" ? "b" : "a";
    bool blocked = false;
    if (!Copy(t, g.dir / use, blocked)) return blocked ? Copied::Blocked : Copied::Failed;
    if (!LookAt(g.game, after) || after != before) return Copied::Changed;
    return WriteText(g.dir / "current", use + "\n") ? Copied::Yes : Copied::Failed;
}

#ifdef _WIN32
// Is this program among those that have the file open? (True as well when it can't be told.) Takes about a second
bool AskOpenHere(const fs::path& p)
{
    DWORD session = 0, reason = 0;
    WCHAR key[CCH_RM_SESSION_KEY + 1] = {};
    if (RmStartSession(&session, 0, key)) return true;
    const std::wstring name = fs::absolute(p).wstring();
    LPCWSTR files[] = { name.c_str() };
    std::vector<RM_PROCESS_INFO> who(16);
    UINT needed = 0, n = (UINT)who.size();
    DWORD error = RmRegisterResources(session, 1, files, 0, nullptr, 0, nullptr);
    if (!error) error = RmGetList(session, &needed, &n, who.data(), &reason);
    RmEndSession(session);
    if (error) return true;
    return std::any_of(who.begin(), who.begin() + n, [](const RM_PROCESS_INFO& i) { return i.Process.dwProcessId == GetCurrentProcessId(); });
}

// The same without waiting: asked beside, and true until the answer is there. It counts for 5 s
struct Asked
{
    std::atomic<int> here{ -1 };
    Clock::time_point when;
};
std::map<fs::path, std::shared_ptr<Asked>> s_asked;   // (the watcher's, and Stop's once it has ended)
bool OpenHere(const fs::path& p)
{
    std::shared_ptr<Asked>& a = s_asked[p];
    if (!a || (a->here >= 0 && Clock::now() - a->when > std::chrono::seconds(5)))
    {
        a = std::make_shared<Asked>();
        std::thread([a = a, p] {
            const bool here = AskOpenHere(p);
            a->when = Clock::now();
            a->here = here;
        }).detach();
    }
    return a->here != 0;
}
#endif

// This program (the game's library runs in it) has the file open to write
bool OpenToWrite(const fs::path& p)
{
#ifdef _WIN32
    // (refused while somebody may write it; ours is closed again at once)
    const HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_SHARING_VIOLATION && OpenHere(p);
    CloseHandle(h);
    s_asked.erase(p);
    return false;
#else
    std::error_code ec;
    for (fs::directory_iterator it("/proc/self/fd", ec), none; !ec && it != none; it.increment(ec))
    {
        std::error_code e;
        if (!fs::equivalent(it->path(), p, e) || e) continue;
        std::ifstream info("/proc/self/fdinfo/" + it->path().filename().string());
        for (std::string word; info >> word;)
            if (word == "flags:" && info >> word && (std::strtol(word.c_str(), nullptr, 8) & 3) != 0) return true;
    }
    return false;
#endif
}

// What says that a save isn't whole though nothing changes. Open: a file begun anew over an older one was never closed (the
// game may hang). Shorter: the same, and it is shorter than the old one. Gone: one of the last copy isn't there
enum class Missing { Nothing, Open, Shorter, Gone };
Missing Unfinished(Guard& g)
{
    Look now;
    Tree t;
    if (!LookAt(g.game, now, &t)) return Missing::Open;   // (it changes)
    std::error_code ec;
    const fs::path copy = g.dir / ReadText(g.dir / "current").substr(0, 1);
    for (const auto& [as, what] : now)
    {
        const uintmax_t before = fs::file_size(copy / as, ec);
        if (ec || (what.first >= before && !g.anew.contains(as))) continue;
        if (OpenToWrite(t.files[as])) return what.first < before ? Missing::Shorter : Missing::Open;
        g.anew.erase(as);
    }
    Tree old;
    uintmax_t bytes = 0;
    if (Read({ { copy, {} } }, old, bytes))
        for (const auto& [as, from] : old.files)
            if (!now.contains(as)) return Missing::Gone;
    return Missing::Nothing;
}

// One look at the saves: is a save in work, and for how long has it rested?
void Step(Guard& g)
{
    const auto now = Clock::now();
    // (a PC that slept, or gave this thread no time, says nothing about the game; nor does a pause)
    const int passed = g.game.paused && g.game.paused()
                           ? 0 : std::min((int)std::chrono::duration_cast<milliseconds>(now - g.looked).count(), 2 * kLookMs);
    g.looked = now;
    g.ran += passed;
    Look look;
    const bool seen = LookAt(g.game, look);
    if (seen && look == g.last)
    {
        g.rested += passed;
        return;
    }
    if (!g.inWork) g.ran = 0;
    g.inWork = true;
    g.rested = 0;
    if (!seen) return;
    for (const auto& [as, what] : look)
    {
        const auto before = g.last.find(as);
        if (before == g.last.end() || what.first < before->second.first) g.anew.insert(as);
    }
    g.last = std::move(look);
}

bool Always(const Guard& g) { return g.ran >= kAlwaysMs; }

void Watch(Guard* g)
{
    int wait = 0;   // (after a copy that failed: not at once again)
    while (!g->end)
    {
        std::this_thread::sleep_for(milliseconds(kLookMs));
        Step(*g);
        if ((wait -= kLookMs) > 0 || !g->inWork || (g->rested < kRestMs && !Always(*g))) continue;
        const Missing m = Unfinished(*g);
        if (m == Missing::Shorter || (m == Missing::Open && g->rested < g_saveGuardAnewMs) || (m == Missing::Gone && g->rested < kGoneMs && !Always(*g)))
        {
            wait = 3 * kLookMs;
            continue;
        }
        switch (TakeCopy(*g))
        {
        case Copied::Yes:
            g->inWork = false;
            g->anew.clear();
            break;
        case Copied::Changed: break;
        case Copied::Blocked: wait = kRestMs; break;
        case Copied::Failed:
            wait = 5 * kRestMs;
            if (!g->warned) LOG_WARN("saves: no copy could be made in {} (is the disk full?); trying again", Utf8(g->dir));
            g->warned = true;
            break;
        }
    }
}

// A file of the cut-off session goes to cut_off, without needing room on the disk (its only copy may be a save that is
// whole). moved: its name is free now; else a copy was made (another drive)
bool PutAside(const fs::path& from, const fs::path& to, bool& moved)
{
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    moved = SaveFile_Rename(from, to, nullptr, kHeldMs);
    std::vector<uint8_t> bytes, back;
    return moved || (ReadSoon(from, bytes) && WriteNew(to, bytes) && SaveFile_Read(to, back) && back == bytes);
}

// The last whole copy over saves that a session left half done. again: an earlier try was cut off itself
bool PutBack(const fs::path& dir, const SaveGuardGame& game, bool again)
{
    const std::string use = ReadText(dir / "current").substr(0, 1);
    Tree good, now;
    uintmax_t bytes = 0;
    std::error_code ec;
    if ((use != "a" && use != "b") || !fs::is_directory(dir / use, ec) || !Read({ { dir / use, {} } }, good, bytes))
    {
        LOG_WARN("saves: the last session was cut off, and there is no whole copy of its saves in {}", Utf8(dir));
        EndSession(dir);
        return false;
    }
    if (Read(Parts(game), now, bytes) && Same(good, now))
    {
        EndSession(dir);
        return false;
    }
    // (when something fails from here on, the session stays open and the next start tries again)
    const fs::path cutOff = dir / "cut_off";
    if (!again)
    {
        fs::remove_all(cutOff, ec);
        fs::create_directories(cutOff, ec);
        if (!WriteSession(dir, game, "putting back"))
        {
            LOG_ERROR("saves: the last session was cut off, and nothing can be written in {} (is the disk full?)", Utf8(dir));
            return false;
        }
    }
    // where a file lies now (an older version's place, save_backup.h), else in the saves folder
    const auto place = [&](const fs::path& as) {
        const auto it = now.files.find(as);
        return it != now.files.end() ? it->second : game.saves / as;
    };
    for (const fs::path& f : good.folders) fs::create_directories(game.saves / f, ec);
    std::vector<uint8_t> data, there;
    for (const auto& [as, from] : good.files)
    {
        const fs::path to = place(as);
        std::string error = "the copy can't be read";
        bool moved = false, ok = ReadSoon(from, data);
        const bool isThere = now.files.contains(as);
        if (ok && isThere && ReadSoon(to, there) && there == data) continue;
        if (ok && isThere && !PutAside(to, cutOff / as, moved)) ok = false, error = "another program has it open, or the disk is full";
        fs::create_directories(to.parent_path(), ec);
        if (ok && SaveFile_Replace(to, data, &error, { .wait_ms = kHeldMs })) continue;
        if (moved) SaveFile_Rename(cutOff / as, to);
        LOG_ERROR("saves: {} could not be put back: {}", Utf8(to), error);
        return false;
    }
    // what the whole copy doesn't have was begun in the save that was cut off
    for (const auto& [as, from] : now.files)
    {
        bool moved = false;
        if (!good.files.contains(as) && PutAside(from, cutOff / as, moved) && !moved) fs::remove(from, ec);
    }
    for (auto it = now.folders.rbegin(); it != now.folders.rend(); ++it)   // (the inner ones first)
        if (!good.folders.contains(*it)) fs::remove(game.saves / *it, ec);   // (only an empty one goes)
    LOG_WARN("saves: the last session ended in the middle of a save. The save before it is back; what was there is in {}", Utf8(cutOff));
    EndSession(dir);
    return true;
}
}   // namespace

bool SaveGuard_Settle(const fs::path& gameFolder, int exitCode)
{
    const fs::path dir = gameFolder / "save_backups" / "guard";
    std::error_code ec;
    if (!fs::exists(dir / "session", ec)) return false;
    std::istringstream in(ReadText(dir / "session"));
    std::string state, family, saves, install, old;
    std::getline(in, state), std::getline(in, family), std::getline(in, saves), std::getline(in, install), std::getline(in, old);
    if (saves.empty())
    {
        EndSession(dir);
        return false;
    }
    if (exitCode == 0 && state == "playing")   // (the game ended by itself)
    {
        EndSession(dir);
        return false;
    }
    SaveGuardGame g;
    g.family = family, g.saves = FromUtf8(saves), g.install = FromUtf8(install), g.old = FromUtf8(old);
    return PutBack(dir, g, state == "putting back");
}

bool SaveGuard_Start(const fs::path& gameFolder, const SaveGuardGame& game)
{
    std::lock_guard lk(s_lock);
    if (s_guard || Skipped()) return false;
    const bool back = SaveGuard_Settle(gameFolder, -1);
    auto* g = new Guard;   // (kept: the program ends while its thread runs)
    g->dir = gameFolder / "save_backups" / "guard";
    g->game = game;
    std::error_code ec;
    fs::create_directories(g->dir, ec);
    Tree t;
    uintmax_t bytes = 0;
    if (Read(Parts(game), t, bytes) && bytes > kLargest)
    {
        LOG_WARN("saves: {} MB of them are too many to copy after each save; a save cut off halfway stays as it is", bytes >> 20);
        return back;
    }
    // (a session is only open once there is a whole copy of what was there before it)
    if (fs::exists(g->dir / "session", ec) || !LookAt(game, g->last) || TakeCopy(*g) != Copied::Yes || !WriteSession(g->dir, game, "playing"))
    {
        LOG_WARN("saves: no copy of them could be made in {}; a save cut off halfway stays as it is", Utf8(g->dir));
        return back;
    }
    g->looked = Clock::now();
    s_guard = g;
    g->watcher = std::thread(Watch, g);
    return back;
}

bool SaveGuard_Stop()
{
    std::lock_guard lk(s_lock);
    Guard* g = s_guard;
    if (!g) return true;
    s_guard = nullptr;
    const auto asked = Clock::now();
    const auto until = asked + milliseconds(kStopMs);
    WriteSession(g->dir, g->game, "stopping");
    g->end = true;
    g->watcher.join();
    // two looks at least: a save may have begun since the last one
    for (int looks = 0;; looks++)
    {
        Step(*g);
        if (g->inWork && looks == 0 && g->game.paused && g->game.paused() && g->game.resume) g->game.resume();
        if (!g->inWork && looks >= 1) break;
        const bool late = Clock::now() >= until;
        if (g->inWork && (g->rested >= kStopRestMs || (late && Always(*g))) && Unfinished(*g) == Missing::Nothing)
        {
            const Copied c = TakeCopy(*g);
            // (at rest, but held by the game for itself alone, or no room for a copy: the saves are whole all the same)
            if (c == Copied::Yes || c == Copied::Blocked || c == Copied::Failed) g->inWork = false;
            g->noCopy = c != Copied::Yes;
            if (!g->inWork) break;
        }
        if (late) break;
        std::this_thread::sleep_for(milliseconds(kLookMs / 2));
    }
    const int ms = (int)std::chrono::duration_cast<milliseconds>(Clock::now() - asked).count();
    if (g->inWork)
    {
        LOG_WARN("saves: the game was still saving {} ms after Stop; that save is thrown away", ms);
        return false;
    }
    if (ms > 2 * kLookMs) LOG_INFO("saves: the game's save was ended first ({} ms)", ms);
    // The game still runs for a moment. With the hub the session is left for SaveGuard_Settle: it finds the saves as
    // they are in the copy, or a save that began in that moment, which goes
    if (!g->game.hub || g->noCopy) EndSession(g->dir);
    return true;
}
