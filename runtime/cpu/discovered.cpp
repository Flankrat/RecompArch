// SPDX-License-Identifier: GPL-3.0-or-later
// Records code that ran in the interpreter (see discovered.h) and makes the player's notice.
#include "discovered.h"
#include "cpu.h"
#include "../log.h"
#include "../region.h"
#include "../ios/disc.h"
#include "../platform/platform.h"

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <unordered_set>
#include <utility>
#include <vector>

namespace
{
namespace fs = std::filesystem;

std::mutex s_lock;
bool s_loaded = false;                       // the file and main.dol's sections were read
fs::path s_file;                             // recomp_discovered.txt
std::unordered_set<uint32_t> s_known;        // in the file (earlier sessions or this one)
std::unordered_set<uint32_t> s_session;      // noted this session
std::unordered_set<std::string> s_patches;   // patched code noted ("<address>" / "<module> <address>")
std::unordered_set<std::string> s_entries;   // module entries noted ("<module> <stand-in address>")
std::vector<std::pair<uint32_t, uint32_t>> s_text;   // main.dol's code sections [start, end)
std::string s_notice;                        // waiting for the UI
std::atomic<uint32_t> s_addrs{ 0 };

// Where the file goes: the installed game data (tools/build_generated.py reads it there),
// or next to the program when the game runs from a disc image.
fs::path FilePath()
{
    const std::string& data = Disc_DataDir();
    if (!data.empty()) return fs::path(data) / "recomp_discovered.txt";
    return Platform_UserDir() / ("recomp_discovered_" + std::string(Region_Current().gameId) + ".txt");
}

// main.dol's code sections, from its header (7 text offsets, then addresses and sizes)
void ReadText()
{
    const std::string& data = Disc_DataDir();
    if (data.empty()) return;
    std::ifstream f(fs::path(data) / "sys" / "main.dol", std::ios::binary);
    std::vector<uint8_t> h(0x100);
    if (!f.read((char*)h.data(), h.size())) return;
    auto be = [&](size_t o) { return (uint32_t)h[o] << 24 | h[o + 1] << 16 | h[o + 2] << 8 | h[o + 3]; };
    for (int i = 0; i < 7; i++)
        if (uint32_t size = be(0x90 + 4 * i)) s_text.push_back({ be(0x48 + 4 * i), be(0x48 + 4 * i) + size });
}

void Load()
{
    s_loaded = true;
    s_file = FilePath();
    ReadText();
    // "<address> <kind> lr=<address>" lines; # comments
    // and "<address> patch word=<word> [module=<name>]" (Discovered_NotePatch)
    std::ifstream f(s_file);
    std::string line;
    while (std::getline(f, line))
    {
        if (line.empty() || line[0] == '#') continue;
        uint32_t a = (uint32_t)strtoul(line.c_str(), nullptr, 16);
        size_t m = line.find("module=");
        // the module's name: up to the next space
        std::string mod = m == std::string::npos ? "" : line.substr(m + 7, line.find(' ', m) - (m + 7));
        if (line.find(" entry ") != std::string::npos)
            s_entries.insert(std::format("{} {:08x}", mod, a));
        else if (line.find(" patch ") != std::string::npos)
            s_patches.insert(mod.empty() ? std::format("{:08x}", a) : std::format("{} {:08x}", mod, a));
        else
            s_known.insert(a);
    }
}

bool InMainText(uint32_t a)
{
    for (auto& [s, e] : s_text)
        if (a >= s && a < e) return true;
    return false;
}
}   // namespace

bool Discovered_InMainCode(uint32_t addr)
{
    std::lock_guard<std::mutex> g(s_lock);
    if (!s_loaded) Load();   // (main.dol's text sections are read with the file)
    return InMainText(addr);
}

void Discovered_Note(uint32_t addr, uint32_t lr, DiscoveredKind kind)
{
    // another program in main.dol's place (cpu.cpp): its code isn't main.dol's, and its
    // addresses would be function starts in the wrong program for the next build
    if (Cpu_MainReplaced()) return;
    std::lock_guard<std::mutex> g(s_lock);
    if (!s_loaded) Load();
    if (!s_session.insert(addr).second) return;   // seen this session
    s_addrs.fetch_add(1, std::memory_order_relaxed);
    if (kind == DiscoveredKind::Loaded && InMainText(addr)) kind = DiscoveredKind::Main;
    // a place a call returns to (right after a bl), reached by a longjmp-like jump that
    // restored a saved lr (Star Wars: The Clone Wars' context switch lands on 800064D0, in
    // the middle of the function that saved it): not a function start. Recompiled as one,
    // its blr would return to the jump instead of to the saved lr, so it stays interpreted
    // and isn't noted for the build (tools/build_generated.py also leaves such out). Code
    // called through a pointer is a function start even right after a bl (Digimon Rumble
    // Arena 2's constructors, from a table)
    //
    // Noted as such ("<address> return lr=<lr>"): the build doesn't make it a function start
    // (tools/build_generated.py return_point), but compiles a continuation for it, the rest
    // of the function it is in, which the program runs instead of the interpreter
    // (cpu.cpp Cpu_RunFromReturnPoint, tools/recomp.py continuations)
    if (kind == DiscoveredKind::Main && Cpu_IsReturnPoint(addr, lr))
    {
        if (s_known.insert(addr).second)
            if (FILE* f = fopen(s_file.string().c_str(), "a"))
            {
                fprintf(f, "%08x return lr=%08x\n", addr, lr);
                fclose(f);
            }
        LOG_INFO("interpreter: main code at {:08x} (lr={:08x}) is a return point (a longjmp-like jump), noted for a "
                 "continuation", addr, lr);
        return;
    }
    // the middle of a module that runs recompiled (a plugin calls the rest of a function it
    // hooked): an entry the next build adds to that module (tools/rel_modules.py), noted
    // by the module's name and stand-in address
    const char* mod = nullptr;
    uint32_t standIn = 0;
    if (kind != DiscoveredKind::Main && Cpu_ModuleStandIn(addr, &mod, &standIn))
    {
        std::string key = std::format("{} {:08x}", mod, standIn);
        if (FILE* f = s_entries.insert(key).second ? fopen(s_file.string().c_str(), "a") : nullptr)
        {
            fprintf(f, "%08x entry module=%s lr=%08x\n", standIn, mod, lr);
            fclose(f);
        }
        s_notice = std::format("Code in the middle of {} ({:08X}) ran in the slower interpreter.\n"
                               "It was noted for the build: close the game and rebuild to recompile it.", mod, addr);
        LOG_WARN("interpreter: {} code at {:08x} (stand-in {:08x}, lr={:08x}), noted in {}", mod, addr, standIn, lr, s_file.string());
        return;
    }
    bool isNew = s_known.insert(addr).second;
    const char* name = kind == DiscoveredKind::Main ? "main" : kind == DiscoveredKind::Module ? "module" : "loaded";
    if (isNew)
    {
        if (FILE* f = fopen(s_file.string().c_str(), "a"))
        {
            fseek(f, 0, SEEK_END);   // "a" doesn't move there before the first write
            if (ftell(f) == 0)
                fprintf(f, "# Code this game ran in the interpreter (not recompiled). tools/build_generated.py\n"
                           "# recompiles the \"main\" addresses (main.dol's code) on the next build.\n");
            fprintf(f, "%08x %s lr=%08x\n", addr, name, lr);
            fclose(f);
        }
    }
    // the notice: main.dol code each session until a rebuild has it; the rest only when new
    // (a rebuild can't recompile code loaded while playing: telling every time would nag)
    if (kind == DiscoveredKind::Main)
        s_notice = std::format("Code at {:08X} isn't recompiled and ran in the slower interpreter.\n"
                               "It was noted for the build: close the game and rebuild to recompile it.", addr);
    else if (isNew && kind == DiscoveredKind::Module)
        s_notice = std::format("A code module at {:08X} differs from the recompiled one and runs in the slower "
                               "interpreter.\nIf the game's files changed (a mod), close the game and rebuild.", addr);
    else if (isNew)
        s_notice = std::format("Code the game loaded while playing ({:08X}) runs in the slower interpreter.\n"
                               "A rebuild can't recompile it; this is only shown the first time.", addr);
    else
        return;
    LOG_WARN("interpreter: {} code at {:08x} (lr={:08x}){}", name, addr, lr,
             isNew ? std::format(", noted in {}", s_file.string()) : std::string());
}

void Discovered_NotePatch(uint32_t addr, uint32_t word, const char* module)
{
    std::lock_guard<std::mutex> g(s_lock);
    if (!s_loaded) Load();
    std::string where = module ? std::format("{} {:08x}", module, addr) : std::format("{:08x}", addr);
    // written once; the notice each session until a build checks it (the caller knows which,
    // from PPCRegionCode::patchSites, and calls once per session)
    if (FILE* f = s_patches.insert(where).second ? fopen(s_file.string().c_str(), "a") : nullptr)
    {
        fseek(f, 0, SEEK_END);
        if (ftell(f) == 0)
            fprintf(f, "# Code this game ran in the interpreter (not recompiled). tools/build_generated.py\n"
                       "# recompiles the \"main\" addresses (main.dol's code) on the next build.\n");
        // "patch": an instruction the game changed while playing (tools/patch_sites.py)
        if (module)
            fprintf(f, "%08x patch word=%08x module=%s\n", addr, word, module);
        else
            fprintf(f, "%08x patch word=%08x\n", addr, word);
        fclose(f);
    }
    s_notice = std::format("The game patched {} code at {:08X} while playing (a plugin's hook).\n"
                           "It was noted for the build: close the game and rebuild so the recompiled code follows it.",
                           module ? module : "main.dol", addr);
    LOG_WARN("patched code: {} {:08x} (now {:08x}), noted in {}", module ? module : "main.dol", addr, word, s_file.string());
}

bool Discovered_TakeNotice(std::string& text)
{
    std::lock_guard<std::mutex> g(s_lock);
    if (s_notice.empty()) return false;
    text = std::move(s_notice);
    s_notice.clear();
    return true;
}

uint32_t Discovered_Count() { return s_addrs.load(std::memory_order_relaxed); }
