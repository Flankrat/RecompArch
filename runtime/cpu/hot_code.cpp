// SPDX-License-Identifier: GPL-2.0-only
// Pieces of the game's code compiled while it plays (hot_code.h).
#include "hot_code.h"
#include "game_build.h"
#include "game_dll.h"
#include "cpu.h"
#include "discovered.h"
#include "../game.h"
#include "../log.h"
#include "../platform/platform.h"
#include "../region.h"

#include <condition_variable>
#include <deque>
#include <filesystem>
#include <format>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

namespace fs = std::filesystem;

namespace
{
enum class State { Building, Built, Failed };
struct Entry
{
    State state = State::Building;
    fs::path path;          // the piece's file
    PPCFunc fn = nullptr;   // loaded
    bool loadTried = false;
};
struct Job
{
    std::string key;
    const GameInfo* game;
    std::string release;
    uint32_t addr;        // (in a module: where it is in the module as recompiled, Cpu_ModuleAt)
    std::string module;   // "" for main.dol's code
    fs::path piece;
};

std::mutex s_lock;                                 // (the CPU thread and the compile thread)
std::condition_variable s_changed;                 // a job was added, or one ended
std::unordered_map<std::string, Entry> s_entries;  // by Key()
std::deque<Job> s_jobs;
std::string Key(uint32_t addr, const std::string& module);   // (below)
bool s_worker = false;

#ifdef _WIN32
constexpr const char* kExt = ".dll";
#else
constexpr const char* kExt = ".so";
#endif

// The pieces of the library in use now: hot/<its stamp's hash>/ (a rebuilt library has its own,
// and the pieces of the one before don't fit it: they call its functions by address, which a
// new build keeps, but share its variables' layout and the runtime's version)
fs::path PieceDir(const GameInfo& game)
{
    uint64_t h = 1469598103934665603ull;   // (FNV-1a 64 of the stamp)
    for (unsigned char c : GameDll_CurrentStamp()) h = (h ^ c) * 1099511628211ull;
    return GameBuild_HotDir(game) / std::format("{:016x}", h);
}

// Compiles the pieces asked for, one at a time, with the build kit (tools/hot_entry.py)
void Worker()
{
    for (;;)
    {
        Job job;
        {
            std::unique_lock lk(s_lock);
            s_changed.wait(lk, [] { return !s_jobs.empty(); });
            job = s_jobs.front();
            s_jobs.pop_front();
        }
        bool ok = false;
        fs::path python, root;
        std::vector<std::string> args;
        std::error_code ec;
        fs::create_directories(job.piece.parent_path(), ec);
        const uint64_t t0 = Platform_PerfCounter();
        if (GameBuild_HotCommand(*job.game, job.release, job.addr, job.module, job.piece, python, args, root))
        {
            std::string error;
            fs::path log = job.piece;
            log += ".log";
            if (PlatformChild* child = Platform_StartChild(python, args, root, log, error))
            {
                int code = -1;
                while (!Platform_ChildDone(child, code)) Platform_SleepMs(20);
                ok = code == 0 && fs::exists(job.piece, ec);
            }
            else
                LOG_WARN("game code: compiling {:08x} didn't start: {}", job.addr, error);
        }
        const double ms = (double)(Platform_PerfCounter() - t0) * 1000.0 / (double)Platform_PerfFrequency();
        if (ok)
            LOG_INFO("game code: {:08x} compiled while playing in {:.0f} ms ({})", job.addr, ms, job.piece.string());
        else
            LOG_WARN("game code: {:08x} couldn't be compiled while playing (see {}.log): it stays interpreted until "
                     "the game's code is built again", job.addr, job.piece.string());
        {
            std::lock_guard lk(s_lock);
            s_entries[job.key].state = ok ? State::Built : State::Failed;
        }
        s_changed.notify_all();
    }
}
}   // namespace

PPCFunc HotCode_Escape(uint32_t addr)
{
    // (the interpreter's thread only: what it learned about each address, without the lock once
    // final; a hash lookup per loop iteration it interprets)
    struct Seen { PPCFunc fn = nullptr; bool final = false; };
    static std::unordered_map<uint64_t, Seen> seen;
    const uint64_t key = (uint64_t)g_ppcRelease << 32 | addr;
    auto [it, first] = seen.try_emplace(key);
    Seen& s = it->second;
    if (s.final) return s.fn;
    if (first)
    {
        // main.dol's own code (not another program put in its place), not a function start
        // (those the interpreter calls recompiled already), and pieces can be made here
        if (!HotCode_Available() || Cpu_MainReplaced() || !Discovered_InMainCode(addr) || ppc_lookup(addr))
        {
            s.final = true;
            return nullptr;
        }
    }
    s.fn = HotCode_Find(addr, false);   // (asks for it the first time)
    if (s.fn) s.final = true;
    else
    {
        std::lock_guard lk(s_lock);
        auto e = s_entries.find(Key(addr, ""));
        s.final = e != s_entries.end() && e->second.state == State::Failed;
    }
    return s.fn;
}

bool HotCode_Available()
{
    static const bool available = [] {
        std::string why;
        return GameBuild_Available(why);
    }();
    return available;
}

namespace
{
// A piece's name: the release, the module (several take turns at one place, so the module is
// part of it: Thousand-Year Door's areas), the address
std::string Key(uint32_t addr, const std::string& module)
{
    return module.empty() ? std::format("{}_{:08X}", Region_Current().gameId, addr)
                          : std::format("{}_{}_{:08X}", Region_Current().gameId, module, addr);
}

PPCFunc Find(uint32_t addr, const std::string& module, bool wait)
{
    const GameInfo* game = Game_Current();
    if (!game) return nullptr;
    const std::string key = Key(addr, module);
    std::unique_lock lk(s_lock);
    if (!s_entries.count(key))
    {
        Entry e;
        // (a module's name as a file name: the characters a folder name can't have replaced)
        std::string file = key;
        for (char& c : file)
            if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') c = '_';
        e.path = PieceDir(*game) / (file + kExt);
        std::error_code ec;
        if (fs::exists(e.path, ec))
            e.state = State::Built;   // (compiled in an earlier session for this library)
        else if (!HotCode_Available())
            e.state = State::Failed;
        else
        {
            s_jobs.push_back({ key, game, Region_Current().gameId, addr, module, e.path });
            if (!s_worker)
            {
                s_worker = true;
                std::thread(Worker).detach();
            }
            LOG_INFO("game code: {}{:08x} has no way in yet: compiling it while {}", module.empty() ? "" : module + " ", addr,
                     wait ? "the game waits (fully native)" : "the interpreter runs it");
        }
        s_entries.emplace(key, e);
        s_changed.notify_all();
    }
    if (wait) s_changed.wait(lk, [&] { return s_entries[key].state != State::Building; });
    Entry& e = s_entries[key];
    if (e.state == State::Built && !e.loadTried)
    {
        e.loadTried = true;
        std::string error;
        e.fn = GameDll_LoadPiece(e.path, error);
        if (e.fn)
            LOG_INFO("game code: {:08x} runs recompiled from now on ({})", addr, e.path.filename().string());
        else
            LOG_WARN("game code: the piece for {:08x} ({}) {}: it stays interpreted", addr, e.path.string(), error);
    }
    return e.fn;
}
}   // namespace

PPCFunc HotCode_Find(uint32_t addr, bool wait)
{
    return Find(addr, "", wait);
}

PPCFunc HotCode_FindModule(const char* module, uint32_t at, bool wait)
{
    return Find(at, module, wait);
}
