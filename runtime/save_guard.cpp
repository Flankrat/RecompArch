// SPDX-License-Identifier: GPL-3.0-or-later
// Saves of the Xbox and the Xbox 360: Stop waits for them, and the last whole one is copied (save_guard.h).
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
#include <deque>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

namespace
{
constexpr int kLookMs = 100;
constexpr int kRestMs = 1000;          // a save is through after this long without a change, while the game runs
constexpr int kGoneMs = 3000;          // the same for a save that was removed: it may be written again
constexpr int kQuietMs = 300;          // a session that ends after this long without a change wasn't cut off in a save
constexpr int kWaitMs = 1700;          // Stop and Reset wait for this long (2 s with everything around it)
constexpr int kAlwaysMs = 10000;       // changed all the time for this long: no save
constexpr size_t kOften = 5;           // changed this many times ...
constexpr int kOftenMs = 30000;        // ... within this time: a log, or something like it
constexpr uintmax_t kLargest = 256u << 20;   // more than this isn't copied over and over

struct Tree
{
    std::map<fs::path, fs::path> files;   // its path in a copy -> the file
    std::set<fs::path> folders;
    uintmax_t bytes = 0;
};
using Look = std::map<fs::path, std::pair<uintmax_t, fs::file_time_type>>;   // sizes and times

bool Read(const std::vector<SavePart>& parts, Tree& t)
{
    std::string error;
    return SaveBackup_Read(parts, t.files, t.folders, t.bytes, error);
}

bool LookAt(const SaveGuardGame& g, Look& out, Tree& t)
{
    if (!Read(g.family == "xbox"   ? SaveBackup_XboxParts(g.saves, g.install)
              : g.family == "x360" ? SaveBackup_X360Parts(g.saves, g.old)
                                   : std::vector<SavePart>{ { g.saves, {} } }, t))
        return false;
    out.clear();
    for (const auto& [as, from] : t.files)
    {
        std::error_code e1, e2;
        out[as] = { fs::file_size(from, e1), fs::last_write_time(from, e2) };
        if (e1 || e2) return false;   // (gone in between: look again)
    }
    return true;
}

// (opened so that the game can still write, rename and remove the file; SaveFile_Read alone waits a second for one it holds)
bool ReadNow(const fs::path& p, std::vector<uint8_t>& bytes)
{
    std::FILE* f = SaveFile_Open(p, "rb");
    if (!f) return false;
    std::fclose(f);
    return SaveFile_Read(p, bytes);
}

bool Same(const Tree& a, const Tree& b)
{
    if (a.files.size() != b.files.size()) return false;
    std::vector<uint8_t> x, y;
    for (const auto& [as, from] : a.files)
    {
        const auto it = b.files.find(as);
        if (it == b.files.end() || !ReadNow(from, x) || !ReadNow(it->second, y) || x != y) return false;
    }
    return true;
}

// One start at a time has the copies: a second one of the same game must not write over them. The lock goes with the program
struct Lock
{
#ifdef _WIN32
    HANDLE h = INVALID_HANDLE_VALUE;
    bool Take(const fs::path& p) { h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, nullptr); return h != INVALID_HANDLE_VALUE; }
    ~Lock() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
#else
    int h = -1;
    bool Take(const fs::path& p) { h = open(p.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644); return h >= 0 && flock(h, LOCK_EX | LOCK_NB) == 0; }
    ~Lock() { if (h >= 0) close(h); }
#endif
};

// What a save file did, in ms of the game running
struct Seen
{
    int changed = -1000000;      // its last change
    int since = 0;               // when it began to change without a rest
    bool gone = false;           // a save that was removed
    std::deque<int> times;       // when it last began to change (kOften of them)
};

struct Guard
{
    fs::path dir;                // <game folder>/save_backups/last_whole_save
    SaveGuardGame game;
    Lock lock;
    bool cut = false;            // the last wait ended before the save did
    bool copies = false;         // false: only the waiting (a second start, or too much to copy)
    std::thread watcher;
    std::atomic<bool> end{ false }, busy{ false };
    std::atomic<int> looks{ 0 };
    // the watcher's
    Look last;
    std::map<fs::path, Seen> files;
    std::set<fs::path> copied;   // the names in the newest copy
    bool dirty = false, saving = false, warned = false;
    int time = 0;                // ms of the game running
    Clock::time_point looked, nextCopy;
};
Guard* s_guard = nullptr;
std::atomic<bool> s_busy{ false };   // SaveGuard_Busy
std::mutex s_lock;

// `session` says whether a save is in work. (Not flushed: it is for a program that ends, and is only a hint after a power cut)
void Mark(const Guard& g, bool saving)
{
    if (g.copies) std::ofstream(g.dir / "session", std::ios::binary | std::ios::trunc) << (saving ? "saving\n" : "playing\n");
}

// Changes all the time: no save
bool Constant(const Guard& g, const Seen& f) { return g.time - f.changed < kRestMs && g.time - f.since >= kAlwaysMs; }
bool Often(const Guard& g, const Seen& f) { return f.times.size() == kOften && g.time - f.times.front() < kOftenMs; }

// One look at the saves
void Step(Guard& g)
{
    const auto now = Clock::now();
    // (a PC that slept, or gave this thread no time, says nothing about the game; nor does a pause)
    if (!g.game.paused || !g.game.paused())
        g.time += std::min((int)std::chrono::duration_cast<milliseconds>(now - g.looked).count(), 2 * kLookMs);
    g.looked = now;
    Look look;
    Tree t;
    if (!LookAt(g.game, look, t)) return;   // (a file went away just now: the next look sees it)
    const auto change = [&](const fs::path& as, bool gone) {
        Seen& f = g.files[as];
        if (g.time - f.changed >= kRestMs) f.since = g.time;
        if (g.time - f.changed >= kQuietMs) f.times.push_back(g.time);
        if (f.times.size() > kOften) f.times.pop_front();
        f.changed = g.time;
        f.gone = gone && g.copied.contains(as);   // (not a file that was only there for a moment)
        g.dirty |= !Constant(g, f);
    };
    for (const auto& [as, what] : look)
        if (const auto it = g.last.find(as); it == g.last.end() || it->second != what) change(as, false);
    for (const auto& [as, what] : g.last)
        if (!look.contains(as)) change(as, true);
    g.last = std::move(look);

    bool busy = false, saving = false;
    for (const auto& [as, f] : g.files)
    {
        const int rest = g.time - f.changed;
        if (Constant(g, f)) continue;
        busy |= rest < (f.gone ? kGoneMs : kRestMs);
        saving |= rest < (f.gone ? kGoneMs : kQuietMs) && !Often(g, f);
    }
    g.busy = s_busy = busy;
    if (saving != std::exchange(g.saving, saving)) Mark(g, saving);
}

// A copy of everything, flushed and read back, then in the place of the newest. False: not now
bool Copy(Guard& g)
{
    const fs::path to = g.dir / "copying";
    std::error_code ec;
    fs::remove_all(to, ec);
    Look before, after;
    Tree t, again;
    if (!LookAt(g.game, before, t) || before != g.last) return false;   // (a save has begun since)
    fs::create_directories(to, ec);
    for (const fs::path& f : t.folders) fs::create_directories(to / f, ec);
    std::vector<uint8_t> bytes, back;
    for (const auto& [as, from] : t.files)
    {
        if (!ReadNow(from, bytes) || (g_saveGuardFailCopy && g_saveGuardFailCopy())) return false;
        fs::create_directories((to / as).parent_path(), ec);
        std::FILE* f = SaveFile_Open(to / as, "wb");
        if (!f) return false;
        const bool ok = (bytes.empty() || std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size()) && SaveFile_Flush(f);
        if (std::fclose(f) != 0 || !ok || !SaveFile_Read(to / as, back) || back != bytes) return false;
    }
    // (they changed meanwhile: a mixture. What changes all the time doesn't count)
    if (!LookAt(g.game, after, again)) return false;
    for (const auto& [as, what] : after)
        if (const auto it = before.find(as); (it == before.end() || it->second != what) && !Constant(g, g.files[as])) return false;
    for (const auto& [as, what] : before)
        if (!after.contains(as)) return false;
    if (fs::exists(g.dir / "newest", ec))
    {
        fs::remove_all(g.dir / "older", ec);
        fs::rename(g.dir / "newest", g.dir / "older", ec);
        if (ec) return false;
    }
    fs::rename(to, g.dir / "newest", ec);
    if (ec) return false;
    g.copied.clear();
    for (const auto& [as, what] : before) g.copied.insert(as);
    return true;
}

void CopyWhenDue(Guard& g)
{
    if (!g.copies || !g.dirty || g.busy || Clock::now() < g.nextCopy) return;
    const auto began = Clock::now();
    if (Copy(g)) g.dirty = false;
    else if (!std::exchange(g.warned, true)) LOG_INFO("saves: no copy could be made just now; trying again");
    // (a tenth of the time at most goes into copies)
    g.nextCopy = Clock::now() + std::max<Clock::duration>(10 * (Clock::now() - began), milliseconds(g.dirty ? 1000 : 0));
}

void Watch(Guard* g)
{
    while (!g->end)
    {
        std::this_thread::sleep_for(milliseconds(kLookMs));
        Step(*g);
        g->looks++;
        CopyWhenDue(*g);
    }
}

bool Skipped()   // (as save_backup.cpp: a TAS run has saves of its own)
{
    const char* test = std::getenv("RECOMP_TEST_SAVE_BACKUP");
    return Tas_Active() && !(test && *test == '1');
}
}   // namespace

fs::path SaveGuard_Start(const fs::path& gameFolder, const SaveGuardGame& game)
{
    std::lock_guard lk(s_lock);
    if (s_guard || Skipped()) return {};
    auto g = std::make_unique<Guard>();
    g->dir = gameFolder / "save_backups" / "last_whole_save";
    g->game = game;
    std::error_code ec;
    fs::path tell;
    fs::create_directories(g->dir, ec);
    Tree now, copy, cutOff;
    const bool seen = LookAt(game, g->last, now);
    g->copies = g->lock.Take(g->dir / "lock") && seen && now.bytes <= kLargest;
    if (!g->copies) LOG_INFO("saves: no copies of the last whole save are made (the game runs already, or its saves are too large or can't be read)");
    else
    {
        std::string state;
        std::ifstream(g->dir / "session", std::ios::binary) >> state;
        const fs::path newest = g->dir / "newest", older = g->dir / "older", kept = g->dir / "before_cut_off";
        if (!fs::exists(newest, ec)) fs::rename(older, newest, ec);   // (ended between two renames)
        if (state == "saving" && fs::exists(newest, ec))
        {
            fs::remove_all(kept, ec);
            fs::copy(newest, kept, fs::copy_options::recursive, ec);
            tell = ec ? newest : kept;
            LOG_WARN("saves: the last session ended in the middle of a save. The saves are as it left them; the last whole copy is in {}", tell.string());
        }
        // (nothing was saved since the cut-off, `newest` is still the copy the player was told of: the half save doesn't take its place)
        else if (!Read({ { newest, {} } }, copy) || !Read({ { kept, {} } }, cutOff) ||
                 (!Same(now, copy) && (copy.files.empty() || !Same(copy, cutOff))))
            Copy(*g);
        for (const auto& [as, what] : g->last) g->copied.insert(as);
        Mark(*g, false);
    }
    g->looked = Clock::now();
    s_guard = g.release();   // (the program may end while its thread runs)
    s_guard->watcher = std::thread(Watch, s_guard);
    return tell;
}

bool SaveGuard_Wait()
{
    std::lock_guard lk(s_lock);
    Guard* g = s_guard;
    if (!g) return true;
    const auto asked = Clock::now();
    const int from = g->looks;
    bool resumed = false, whole = false;
    // (two looks at least: a save may have begun since the last one)
    for (; !whole && Clock::now() - asked < milliseconds(kWaitMs); std::this_thread::sleep_for(milliseconds(10)))
    {
        if (g->looks - from < 2) continue;
        whole = !g->busy;
        if (!whole && !std::exchange(resumed, true) && g->game.paused && g->game.paused() && g->game.resume) g->game.resume();
    }
    const int ms = (int)std::chrono::duration_cast<milliseconds>(Clock::now() - asked).count();
    g->cut = !whole;
    if (!whole) LOG_WARN("saves: the game was still saving after {} ms", ms);
    else if (ms > 3 * kLookMs) LOG_INFO("saves: the game's save was ended first ({} ms)", ms);
    return whole;
}

bool SaveGuard_Busy() { return s_busy; }

void SaveGuard_Ended()
{
    std::lock_guard lk(s_lock);
    const std::unique_ptr<Guard> g(std::exchange(s_guard, nullptr));
    if (!g) return;
    g->end = true;
    g->watcher.join();
    s_busy = false;
    if (!g->cut) Mark(*g, false);
}
