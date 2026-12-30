// SPDX-License-Identifier: GPL-3.0-or-later
// Pieces of the game's code compiled while it plays (hot_code.h).
#include "hot_code.h"
#include "game_build.h"
#include "game_dll.h"
#include "cpu.h"
#include "discovered.h"
#include "../game.h"
#include "../game_addrs.h"
#include "../log.h"
#include "../platform/platform.h"
#include "../region.h"
#include "../kernel/memory.h"

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>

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
    const uint32_t* code = nullptr;   // a loaded-code piece's {start, end, hash lo, hi} (GameDll_LoadPiece)
};
struct Job
{
    std::string key;
    const GameInfo* game;
    std::string release;
    uint32_t addr;        // (in a module: where it is in the module as recompiled, Cpu_ModuleAt)
    std::string module;   // "" for main.dol's code
    fs::path piece;
    fs::path image;       // code the game loaded its own way: its bytes as they were (from imageBase)
    uint32_t imageBase = 0;
};

std::mutex s_lock;                                 // (the CPU thread and the compile thread)
std::condition_variable s_changed;                 // a job was added, or one ended
std::unordered_map<std::string, Entry> s_entries;  // by Key()
std::deque<Job> s_jobs;
std::string Key(uint32_t addr, const std::string& module);   // (below)
int s_workers = 0;   // compile threads started
int s_idle = 0;      // of them, waiting for a job

#ifdef _WIN32
constexpr const char* kExt = ".dll";
#elif defined(__APPLE__)
constexpr const char* kExt = ".dylib";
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

// Compiles the pieces asked for with the build kit (tools/hot_entry.py), one at a time per
// thread (up to three threads, Find)
void Worker()
{
    for (;;)
    {
        Job job;
        {
            std::unique_lock lk(s_lock);
            s_idle++;
            s_changed.wait(lk, [] { return !s_jobs.empty(); });
            s_idle--;
            job = s_jobs.front();
            s_jobs.pop_front();
        }
        bool ok = false;
        fs::path python, root;
        std::vector<std::string> args;
        std::error_code ec;
        fs::create_directories(job.piece.parent_path(), ec);
        const uint64_t t0 = Platform_PerfCounter();
        if (GameBuild_HotCommand(*job.game, job.release, job.addr, job.module, job.piece, python, args, root, job.image,
                                 job.imageBase))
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

// What HotCode_Escape learned about an address (the interpreter's thread only)
struct Seen
{
    PPCFunc fn = nullptr;
    bool final = false;    // fn is the answer for good (main.dol's code)
    bool module = false;   // not main.dol's code: a module's may be linked there (EscapeModule)
    uint32_t none = 0;     // (a module's) Cpu_ModuleGeneration() + 1 when there was nothing to escape into
    const char* mod = nullptr;   // (a module's) the module and place fn is the piece of
    uint32_t at = 0;
};

// HotCode_Escape for an address outside main.dol's code: the code of a recompiled module linked
// there now (cpu.h Cpu_ModuleAt), entered at that place by a piece compiled while playing
// (HotCode_FindModule), as for main.dol's. Looked up each time it is used (another module may
// be linked at that place later, and a piece is one module's), except where there was nothing
// to escape into (no recompiled module's code, a function start, or a piece that can't be made:
// most addresses the interpreter runs outside main.dol are code a game loaded its own way),
// which holds until the modules in memory change (Cpu_ModuleGeneration).
PPCFunc EscapeModule(uint32_t addr, Seen& s)
{
    if (Cpu_MainReplaced() || s.none == Cpu_ModuleGeneration() + 1) return nullptr;
    // (ppc_lookup first: it brings what is known about the modules in memory up to date, and a
    // function start is one the interpreter calls recompiled already)
    const bool start = ppc_lookup(addr) != nullptr;
    const char* mod = nullptr;
    uint32_t at = 0;
    if (start || !Cpu_ModuleAt(addr, &mod, &at))
    {
        s.none = Cpu_ModuleGeneration() + 1;
        return nullptr;
    }
    if (s.fn && s.at == at && std::strcmp(s.mod, mod) == 0) return s.fn;   // (that module's piece, loaded)
    PPCFunc fn = HotCode_FindModule(mod, at, false);   // (asks for it the first time)
    if (fn)
    {
        s.fn = fn;
        s.mod = mod;
        s.at = at;
        return fn;
    }
    // compiling: asked again next time; it can't be made (or loaded): nothing to do here for now
    std::lock_guard lk(s_lock);
    auto e = s_entries.find(Key(at, mod));
    if (e != s_entries.end() && e->second.state != State::Building) s.none = Cpu_ModuleGeneration() + 1;
    return nullptr;
}
}   // namespace

PPCFunc HotCode_Escape(uint32_t addr)
{
    // (the interpreter's thread only: what it learned about each address, without the lock once
    // final; a hash lookup per loop iteration it interprets)
    static std::unordered_map<uint64_t, Seen> seen;
    const uint64_t key = (uint64_t)g_ppcRelease << 32 | addr;
    auto [it, first] = seen.try_emplace(key);
    Seen& s = it->second;
    if (s.final) return s.fn;
    if (s.module) return EscapeModule(addr, s);
    if (first)
    {
        // main.dol's own code (not another program put in its place), not a function start
        // (those the interpreter calls recompiled already), and pieces can be made here
        if (!HotCode_Available() || Cpu_MainReplaced())
        {
            s.final = true;
            return nullptr;
        }
        // other code: a recompiled module's, if one is linked there (EscapeModule)
        if (!Discovered_InMainCode(addr))
        {
            s.module = true;
            return EscapeModule(addr, s);
        }
        if (ppc_lookup(addr))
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
// The program a piece is made from: the one in main.dol's place now, its analysis and its code
// (out/<ID>/ of the release's main.dol, or of another program of its disc, "GQCE52~prologue":
// cpu.cpp CheckMainReplaced, Region_UseCode). Not the release: Call of Duty 2: Big Red One's
// level programs share main.dol's addresses with other code, and a piece made from main.dol's
// function at 800447A0 crashed the prologue level (Dec 15 2026)
const char* Program()
{
    return Region_Code().gameId;
}

// A piece's name: the program (pieces of different programs never mix, in this session or on
// disk), the module (several take turns at one place, so the module is part of it: Thousand-Year
// Door's areas), the address. (tools/build_game_code.py loaded_piece_key reads it.)
std::string Key(uint32_t addr, const std::string& module)
{
    return module.empty() ? std::format("{}_{:08X}", Program(), addr)
                          : std::format("{}_{}_{:08X}", Program(), module, addr);
}

// (image: for code the game loaded its own way, its bytes now, written next to the piece for
// the compile; Entry::code is then what they must still be when the piece is used)
PPCFunc Find(uint32_t addr, const std::string& module, bool wait, const uint8_t* image = nullptr, uint32_t imageBase = 0,
             uint32_t imageSize = 0, const uint32_t** code = nullptr)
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
            Job job{ key, game, Program(), addr, module, e.path };   // (tools/hot_entry.py --release: the program)
            if (image)
            {
                job.image = e.path;
                job.image += ".img";
                job.imageBase = imageBase;
                std::error_code mk;
                fs::create_directories(job.image.parent_path(), mk);
                std::ofstream f(job.image, std::ios::binary | std::ios::trunc);
                f.write((const char*)image, imageSize);
            }
            s_jobs.push_back(job);
            // (a compile takes a few seconds and a game that loads its code finds dozens of
            // places in its first minute (Rebel Strike 40 and more): several at a time, up to a
            // quarter of the PC's threads, at most 3, so the game itself keeps its share)
            static const int maxWorkers = std::clamp((int)std::thread::hardware_concurrency() / 4, 1, 3);
            if (s_workers < maxWorkers && (int)s_jobs.size() > s_idle)
            {
                s_workers++;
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
        e.fn = GameDll_LoadPiece(e.path, error, &e.code);
        if (e.fn)
            LOG_INFO("game code: {:08x} runs recompiled from now on ({})", addr, e.path.filename().string());
        else
            LOG_WARN("game code: the piece for {:08x} ({}) {}: it stays interpreted", addr, e.path.string(), error);
    }
    if (code) *code = e.code;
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

// ---- code the game loaded its own way (hot_code.h HotCode_FindLoaded)
namespace
{
// The hash a loaded-code piece records of its function's bytes (tools/hot_entry.py loaded_hash):
// FNV-1a style over the 32-bit words as they lie in memory (read little-endian on the host, as
// Python's struct '<I' reads the same bytes)
uint64_t CodeHash(const uint8_t* p, uint32_t n)
{
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint32_t i = 0; i + 4 <= n; i += 4)
    {
        uint32_t w;
        memcpy(&w, p + i, 4);
        h = (h ^ w) * 0x100000001B3ull;
    }
    return h;
}

// RAM an address is in: its start and end (as guest addresses), or false
bool RamOf(uint32_t addr, uint32_t& lo, uint32_t& hi)
{
    if (addr >= 0x80000000u && addr < 0x80000000u + MEM1_SIZE) { lo = 0x80000000u; hi = 0x80000000u + MEM1_SIZE; return true; }
    if (addr >= 0x90000000u && addr < 0x90000000u + MEM2_SIZE) { lo = 0x90000000u; hi = 0x90000000u + MEM2_SIZE; return true; }
    return false;
}

struct LoadedPiece
{
    PPCFunc fn;
    uint32_t start, end;
    uint64_t hash;
};
// (the game's thread only) the pieces known for each address: one per version of the code seen
// there (a game that loads other code at the same place later gets a piece for that too)
struct LoadedPlace
{
    std::vector<LoadedPiece> pieces;
    std::vector<uint64_t> asked;   // the versions a piece was asked for (the hash in its name)
    bool pending = false;          // the last one is still compiling, or not looked at since
};
// (by program too: Call of Duty 2's level programs load other code to the same addresses)
std::unordered_map<uint64_t, LoadedPlace> s_loadedAt;
LoadedPlace& PlaceAt(uint32_t addr) { return s_loadedAt[(uint64_t)(uint32_t)g_programSlot << 32 | addr]; }

// The pieces the build made from the disc itself (tools/build_game_code.py disc_loader_code,
// tools/disc_loader.py): the code a disc runs between its programs, its apploader, the
// apploader's trailer and the stub it copies below the trailer, which the program used to
// interpret the first time it ran (Call of Duty 2: 48 million instructions at its first level
// load) and, for the stub, every time (Metroid Prime Trilogy's fully native mode sat at 0 fps
// on it). Named "disc_L<the disc picture's id>_<address>": known by the address alone, and
// used only while the bytes of the functions a piece compiled, in memory now, are the ones it
// was compiled from (the range and hash it records, as any loaded-code piece). Not by the hash
// of the 256 bytes at the address as a piece made while playing: those run past the stub into
// memory the disc doesn't decide. (the game's thread only)
//
// The pieces of loaded code made while playing in earlier sessions are listed with them, under the
// program they were made for: found by their address and checked by their functions' bytes too.
// The hash in their name is of the 256 bytes at the address, and past a short function those can be
// data that changes all the time.
struct DiscPiece
{
    fs::path path;
    std::string program;              // "" for the disc's own
    bool tried = false;               // loaded (or tried to be)
    PPCFunc fn = nullptr;
    const uint32_t* code = nullptr;   // {start, end, hash lo, hi} (GameDll_LoadPiece)
};
std::unordered_map<uint32_t, std::vector<DiscPiece>> s_disc;   // by address, the disc's own first
fs::path s_discDir;                                            // the piece folder s_disc lists

// The disc's piece (or an earlier session's) for the code at addr now, or nullptr; p: where and what it compiled
PPCFunc FindDiscPiece(uint8_t* base, uint32_t addr, uint32_t lo, uint32_t hi, LoadedPiece& p)
{
    const GameInfo* game = Game_Current();
    if (!game) return nullptr;
    // (the folder listed once per library: a rebuilt library has its own pieces)
    const fs::path dir = PieceDir(*game);
    if (dir != s_discDir)
    {
        s_discDir = dir;
        s_disc.clear();
        std::error_code ec;
        size_t ahead = 0;
        for (const auto& f : fs::directory_iterator(dir, ec))
        {
            const std::string n = f.path().filename().string();
            // disc_L<16 hex>_<8 hex>.dll, or <program>_L<16 hex>_<8 hex>.dll: the address is the
            // 8 hex digits before the extension
            const size_t ext = std::strlen(kExt), tail = 2 + 16 + 1 + 8;   // (from "_L" on)
            if (n.size() <= tail + ext || n.compare(n.size() - ext, ext, kExt) != 0) continue;
            const size_t name = n.size() - ext - tail;
            if (n.compare(name, 2, "_L") != 0 || n[name + 18] != '_') continue;
            const std::string hex = n.substr(name + 19, 8);
            if (hex.find_first_not_of("0123456789ABCDEF") != std::string::npos) continue;
            std::string program = n.substr(0, name);
            auto& at = s_disc[(uint32_t)std::stoul(hex, nullptr, 16)];
            if (program != "disc")
            {
                at.push_back(DiscPiece{ f.path(), std::move(program) });
                continue;
            }
            at.insert(at.begin(), DiscPiece{ f.path(), "" });
            ahead++;
        }
        if (ahead) LOG_INFO("game code: {} pieces of the disc's own code (its apploader) built ahead", ahead);
    }
    auto it = s_disc.find(addr);
    if (it == s_disc.end()) return nullptr;
    for (DiscPiece& d : it->second)
    {
        if (!d.program.empty() && d.program != Program()) continue;
        if (!d.tried)
        {
            d.tried = true;
            std::string error;
            std::lock_guard lk(s_lock);   // (as Find loads its pieces)
            d.fn = GameDll_LoadPiece(d.path, error, &d.code);
            if (!d.fn) LOG_WARN("game code: the piece for {:08x} ({}) {}", addr, d.path.string(), error);
        }
        if (!d.fn || !d.code) continue;
        // its functions' bytes, where they are in memory now, the ones it was compiled from
        const LoadedPiece k{ d.fn, d.code[0], d.code[1], (uint64_t)d.code[3] << 32 | d.code[2] };
        if (k.start > addr || k.end <= addr || k.start < lo || k.end > hi) continue;
        if (CodeHash(base + k.start, k.end - k.start) != k.hash) continue;
        static std::unordered_set<uint32_t> told;
        if (told.insert(addr).second)
            LOG_INFO("game code: {:08x} runs recompiled from {} ({})", addr,
                     d.program.empty() ? "the build's piece of the disc's code" : "an earlier session's piece",
                     d.path.filename().string());
        p = k;
        return d.fn;
    }
    return nullptr;
}
}   // namespace

PPCFunc HotCode_FindLoadedReady(uint8_t* base, uint32_t addr)
{
    uint32_t lo, hi;
    if (!RamOf(addr, lo, hi) || (addr & 3)) return nullptr;
    // a piece made for the code that is there now: its function's bytes still the same
    auto& known = PlaceAt(addr).pieces;
    for (const LoadedPiece& k : known)
        if (CodeHash(base + k.start, k.end - k.start) == k.hash) return k.fn;
    // one the build made from the disc (FindDiscPiece: already compiled, so also where the
    // build kit isn't there to compile one now)
    LoadedPiece p;
    if (PPCFunc fn = FindDiscPiece(base, addr, lo, hi, p))
    {
        known.push_back(p);
        return fn;
    }
    return nullptr;
}

PPCFunc HotCode_FindLoaded(uint8_t* base, uint32_t addr, bool wait)
{
    if (PPCFunc fn = HotCode_FindLoadedReady(base, addr)) return fn;
    uint32_t lo, hi;
    if (!HotCode_Available() || !RamOf(addr, lo, hi) || (addr & 3)) return nullptr;
    LoadedPlace& place = PlaceAt(addr);
    // Looks at the piece of the last version asked for: kept if there is one, whatever lies here now;
    // its function if that is what it was compiled from
    const auto look = [&](bool waitFor, const uint8_t* image, uint32_t imageBase, uint32_t imageSize) -> PPCFunc {
        const std::string module = std::format("L{:016x}", place.asked.back());
        const uint32_t* code = nullptr;
        PPCFunc fn = Find(addr, module, waitFor, image, imageBase, imageSize, &code);
        {
            std::lock_guard lk(s_lock);
            const Entry& e = s_entries[Key(addr, module)];
            place.pending = e.state == State::Building || (e.state == State::Built && !e.loadTried);
        }
        if (!fn || !code) return nullptr;
        const LoadedPiece p{ fn, code[0], code[1], (uint64_t)code[3] << 32 | code[2] };
        if (p.start > addr || p.end <= addr || p.end > hi || p.start < lo) return nullptr;
        place.pieces.push_back(p);
        return CodeHash(base + p.start, p.end - p.start) == p.hash ? fn : nullptr;
    };
    // A piece asked for before: its function can be the one here although the bytes further on aren't
    // the ones it is named after (Call of Duty 2's levels load functions of a few words with data that
    // changes right behind them: each call looked like another version, and after four the place was
    // given up, though the first one's piece fitted all along). While it compiles, no other is asked for.
    if (place.pending)
        if (PPCFunc fn = look(false, nullptr, 0, 0)) return fn;
    if (place.pending) return nullptr;
    // else the piece for this code: named by the address and a hash of the code's first bytes
    // (another version of the code there gets another piece), compiled from what is in memory
    const uint32_t head = std::min<uint32_t>(256, hi - addr);
    const uint64_t id = CodeHash(base + addr, head);
    if (std::find(place.asked.begin(), place.asked.end(), id) != place.asked.end()) return nullptr;
    // (code rewritten again and again at one place, say a buffer the game fills with generated
    // code: after a few versions the rest stay with the interpreter rather than compiling forever)
    if (place.asked.size() >= 4)
    {
        if (place.asked.size() == 4)
        {
            place.asked.push_back(0);   // (told once)
            LOG_INFO("game code: the loaded code at {:08x} keeps changing: it stays interpreted from now on", addr);
        }
        return nullptr;
    }
    place.asked.push_back(id);
    const uint32_t from = std::max(lo, addr >= 0x8000 ? addr - 0x8000 : lo), to = std::min<uint64_t>(hi, (uint64_t)addr + 0x40000);
    return look(wait, base + from, from, to - from);
}
